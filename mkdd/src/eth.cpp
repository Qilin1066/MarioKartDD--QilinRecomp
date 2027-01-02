// The Broadband Adapter's driver (dolphin/eth), replaced: LAN play.
//
// The game's network code is the SDK's whole TCP/IP stack (IP*.c: ARP, DHCP
// and its link-local fallback, UDP, TCP, IGMP; lifted) over this driver's
// eight calls, which IPEther.c makes (IFInit 800CD7A0, IFMute 800CD9B0, Go
// 800CD040, LinkCheckHandler 800CD700). What they are, from those callers:
//
//   ETHInit(mode) -> 1 when the adapter is there (IFInit takes anything else
//     as "no adapter", config error 5); the mode is the link's speed and duplex.
//   ETHGetMACAddr(u8 mac[6]).
//   ETHSetProtoType(u16* types, s32 count): the EtherTypes to receive
//     (IPv4, ARP and PPPoE's two: IFInit gives four).
//   ETHSetRecvCallback(header, frame): header(type, length) -> the buffer to
//     receive the frame into, or null to drop it (IPEther's Callback0,
//     800CCFA8); then frame(buffer, length) (Callback1, 800CD004, which gives
//     ETHIn the length less 4: the adapter counts the frame's checksum).
//     Both null: muted (IFMute).
//   ETHSendAsync(frame, length, done): one frame, from its destination address
//     (padded to 60 bytes by Go); done(status) as an interrupt when it is on
//     the wire: status's low four bits count collisions and bit 7 an error
//     (GoCallback counts both); 0 is a clean send.
//   ETHGetLinkStateAsync(BOOL* up) -> TRUE: polled by a periodic alarm; a link
//     that comes up starts DHCP, one that goes down is config error -112.
//   ETHAddMulticastAddress(u8 mac[6]), ETHClearMulticastAddresses(): the
//     groups IGMP joins (the adapter's hash filter).
//
// Here the adapter is a port on lan.hpp's wire: what the game sends goes to the
// other copies of the game; what arrives is filtered as the adapter's receiver
// does (this console's address, broadcast, the groups joined; the EtherTypes
// asked for) and delivered as the adapter's interrupt, the two callbacks in
// turn. The adapter's own address is the BBA's maker's prefix, 00:09:BF, and
// three random bytes for each run, so copies on one computer differ.
//
// With no DHCP server on the wire, the stack falls back to a link-local
// address (BBAMgr::processAutoIP) after its DHCP tries, as consoles on a
// switch without a router did.
#include "eth.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "build.hpp"
#include "lan.hpp"
#include "later.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "qilin/rt/thread.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr size_t kInboxMost = 256;  // frames waiting for the game; older ones go first when it falls behind
constexpr uint32_t kRam = 0x01800000u;

using Mac = std::array<uint8_t, 6>;
constexpr Mac kBroadcast{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct Adapter {
    LanSettings settings;
    bool fitted = false, initialised = false;
    std::atomic<bool> ready{false};  // ETHInit has set the address and the link (lan_status reads them, the main thread)
    Mac mac{};
    uint32_t on_header = 0, on_frame = 0;  // ETHSetRecvCallback's
    std::vector<uint16_t> types;           // ETHSetProtoType's; empty: every type
    std::vector<Mac> groups;               // ETHAddMulticastAddress's
    std::unique_ptr<lan::Link> link;        // the opener's, until `wire` has it; then never replaced
    std::atomic<lan::Link*> wire{nullptr};  // the link once it is there: at the start, or later (keep_looking)
    std::mutex note_lock;
    std::string link_note, problem;         // what it is on; what the player is to be told (take_lan_problem)
    struct Heard {
        std::string address;
        std::chrono::steady_clock::time_point at;
        LanMatch match = LanMatch::unsaid;
        bool told = false;  // (take_lan_mismatch)
    };
    std::map<Mac, Heard> heard;  // (note_lock) the other consoles, by their adapters' addresses
    std::thread opening;  // opens the link while the game starts (set_lan); joined by ETHInit
    std::string open_note;
    // The receiver thread's side.
    std::mutex lock;
    std::deque<std::vector<uint8_t>> inbox;
    std::atomic<bool> waiting{false}, listening{false};
    std::atomic<uint64_t> sent{0}, received{0}, delivered{0}, dropped{0}, refused{0};
    bool posted = false;  // a delivery is queued (the guest's thread)
};
// Never destroyed: the receiver thread runs until the process ends.
Adapter& adapter() {
    static Adapter& a = *new Adapter;
    return a;
}

Mac random_mac() {
    std::random_device device;
    const uint64_t mixed = (uint64_t(device()) << 32) ^ device() ^
                           uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    return {0x00, 0x09, 0xBF, uint8_t(mixed >> 16), uint8_t(mixed >> 8), uint8_t(mixed)};
}

std::string mac_text(const Mac& m) {
    char text[24];
    std::snprintf(text, sizeof text, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    return text;
}

// The link opened: the socket, its group and each peer's address. A peer given by a name is asked of the
// name server, which can take seconds to say it knows none.
void open_link() {
    Adapter& a = adapter();
    lan::Options o;
    o.port = a.settings.port;
    o.multicast = a.settings.multicast;
    o.peers = a.settings.peers;
    a.link = lan::Link::open(o, a.open_note);
}

// The adapter's receive filter: this console's address, broadcast, a group it joined; one of the
// EtherTypes asked for. Its own frames (the group's loopback) never come back to it.
bool accepted(const Adapter& a, const std::vector<uint8_t>& frame) {
    if (frame.size() < lan::kMinFrame) return false;
    Mac to, from;
    std::memcpy(to.data(), frame.data(), 6);
    std::memcpy(from.data(), frame.data() + 6, 6);
    if (from == a.mac) return false;
    const bool ours = to == a.mac || to == kBroadcast || ((to[0] & 1) && std::find(a.groups.begin(), a.groups.end(), to) != a.groups.end());
    if (!ours) return false;
    if (a.types.empty()) return true;
    const uint16_t type = uint16_t(frame[12] << 8 | frame[13]);
    return std::find(a.types.begin(), a.types.end(), type) != a.types.end();
}

// Development (MKDD_LAN_LOG=1): a line for each frame sent and each given to the game, what it
// carries (ARP, or IPv4's protocol with its addresses and ports), so a LAN session that goes
// wrong can be followed; the first 4000 frames.
const bool g_frame_log = [] {
    const char* v = std::getenv("MKDD_LAN_LOG");
    return v && *v && std::strcmp(v, "0") != 0;
}();
std::atomic<uint32_t> g_frames_logged{0};
void log_frame(const char* way, const uint8_t* f, size_t n) {
    if (!g_frame_log || n < 14 || g_frames_logged.fetch_add(1, std::memory_order_relaxed) >= 4000) return;
    const unsigned type = unsigned(f[12] << 8 | f[13]);
    char what[160];
    if (type == 0x0806 && n >= 42) {
        std::snprintf(what, sizeof what, "ARP %s %u.%u.%u.%u -> %u.%u.%u.%u", f[21] == 1 ? "who-has" : f[21] == 2 ? "is-at" : "?",
                      f[28], f[29], f[30], f[31], f[38], f[39], f[40], f[41]);
    } else if (type == 0x0800 && n >= 34) {
        const size_t l4 = 14 + size_t(f[14] & 15) * 4;
        const unsigned proto = f[23];
        unsigned from_port = 0, to_port = 0;
        if ((proto == 6 || proto == 17) && n >= l4 + 4) from_port = unsigned(f[l4] << 8 | f[l4 + 1]), to_port = unsigned(f[l4 + 2] << 8 | f[l4 + 3]);
        std::snprintf(what, sizeof what, "%s %u.%u.%u.%u:%u -> %u.%u.%u.%u:%u", proto == 6 ? "TCP" : proto == 17 ? "UDP" : proto == 1 ? "ICMP" : proto == 2 ? "IGMP" : "IP",
                      f[26], f[27], f[28], f[29], from_port, f[30], f[31], f[32], f[33], to_port);
    } else {
        std::snprintf(what, sizeof what, "type %04X", type);
    }
    rt::log("LAN: %s %s, %zu bytes, to %02X:%02X:%02X:%02X:%02X:%02X", way, what, n, f[0], f[1], f[2], f[3], f[4], f[5]);
}

// The adapter's interrupt: each frame waiting, through the two callbacks.
void deliver(Cpu& c) {
    Adapter& a = adapter();
    a.posted = false;
    std::deque<std::vector<uint8_t>> frames;
    {
        std::lock_guard l(a.lock);
        frames.swap(a.inbox);
        a.waiting.store(false, std::memory_order_relaxed);
    }
    for (const std::vector<uint8_t>& frame : frames) {
        if (!a.on_header || !a.on_frame) {  // muted since
            a.dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (!accepted(a, frame)) continue;
        const uint32_t length = uint32_t(frame.size()) + 4;  // with its checksum, as the adapter counts it
        const uint16_t type = uint16_t(frame[12] << 8 | frame[13]);
        const uint32_t buffer = guest_call(c, a.on_header, type, length);
        if (!buffer) {
            a.dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const uint32_t physical = buffer & 0x1FFFFFFFu;
        if (uint64_t{physical} + length > kRam) {
            rt::log("LAN: the game gave a receive buffer at %08X for %u bytes, outside memory: the frame is dropped", buffer, length);
            a.dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        uint8_t* to = rt::guest_ptr(0x80000000u | physical);
        std::memcpy(to, frame.data(), frame.size());
        std::memset(to + frame.size(), 0, 4);  // (the checksum: the stack doesn't look at it)
        log_frame("in", frame.data(), frame.size());
        guest_callback(c, a.on_frame, buffer, length);
        a.delivered.fetch_add(1, std::memory_order_relaxed);
    }
}

void poll_adapter() {
    Adapter& a = adapter();
    if (a.posted || !a.on_header || !a.waiting.load(std::memory_order_relaxed)) return;
    a.posted = true;
    post_interrupt(deliver);
}
uint64_t adapter_deadline() {
    const Adapter& a = adapter();
    return !a.posted && a.on_header && a.waiting.load(std::memory_order_relaxed) ? 0 : UINT64_MAX;
}

// Who is there, for the menu: each other console's frames say whose they are. Once a second of each is enough.
void note_console(Adapter& a, const std::vector<uint8_t>& frame, const lan::Link* link) {
    Mac from;
    std::copy_n(frame.begin() + 6, from.size(), from.begin());
    if (from == a.mac) return;  // (the group gives back what this one sent)
    const auto now = std::chrono::steady_clock::now();
    static Mac last{};
    static std::chrono::steady_clock::time_point last_at{};
    if (from == last && now - last_at < std::chrono::seconds(1)) return;
    last = from, last_at = now;
    const std::lock_guard l(a.note_lock);
    if (a.heard.size() >= 64 && !a.heard.contains(from)) return;
    Adapter::Heard& heard = a.heard[from];
    heard.address = link->sender(), heard.at = now;
}

lan::Hello own_hello(const Adapter& a) {
    lan::Hello hello;
    hello.mac = a.mac;
    const std::string_view disc = build::current().disc_id;
    std::copy_n(disc.begin(), std::min(disc.size(), hello.disc.size()), hello.disc.begin());
    hello.files = a.settings.files;
    return hello;
}

// What another console says it plays with, against what this one does.
void note_hello(Adapter& a, const lan::Hello& hello, const lan::Link* link) {
    if (hello.mac == a.mac) return;
    const lan::Hello own = own_hello(a);
    const LanMatch match = hello.disc != own.disc ? LanMatch::other_disc : hello.files != own.files ? LanMatch::other_files : LanMatch::same;
    const std::string from = link->sender();
    {
        const std::lock_guard l(a.note_lock);
        if (a.heard.size() >= 64 && !a.heard.contains(hello.mac)) return;
        Adapter::Heard& heard = a.heard[hello.mac];
        heard.address = from, heard.at = std::chrono::steady_clock::now();
        if (heard.match == match) return;
        heard.match = match, heard.told = false;
    }
    rt::log("LAN: %s (%s) plays %s", from.c_str(), mac_text(hello.mac).c_str(),
            match == LanMatch::same ? "what this one does"
            : match == LanMatch::other_disc ? "another release of the game: a race with it drifts apart"
                                            : "with other mods than this one: a race with it drifts apart");
}

void receive_loop(lan::Link* link) {
    run_on_any_core();
    // It only passes frames on, and the race on every console waits for them: ahead of the work that
    // merely has to be done (at normal priority it waited behind the shader compiler's threads).
    set_this_thread_priority(Priority::high);
    Adapter& a = adapter();
    std::vector<uint8_t> frame;
    std::chrono::steady_clock::time_point said{};
    for (;;) {
        if (const auto now = std::chrono::steady_clock::now(); now - said >= std::chrono::milliseconds(g_lan_hello_ms.load(std::memory_order_relaxed))) {
            said = now;
            (void)link->send_hello(own_hello(a));
        }
        if (!link->receive(frame, 200)) {
            if (const auto hello = link->take_hello()) note_hello(a, *hello, link);
            continue;
        }
        a.received.fetch_add(1, std::memory_order_relaxed);
        note_console(a, frame, link);
        if (!a.listening.load(std::memory_order_relaxed)) continue;  // muted: the adapter takes nothing in
        {
            std::lock_guard l(a.lock);
            if (a.inbox.size() >= kInboxMost) {
                a.inbox.pop_front();
                a.dropped.fetch_add(1, std::memory_order_relaxed);
            }
            a.inbox.push_back(std::move(frame));  // (its memory too: receive makes another)
            a.waiting.store(true, std::memory_order_relaxed);
        }
        wake_idle();
    }
}

// The link is there: its receiver started, and the game sees its cable plugged in.
bool take_wire(std::string& why) {
    Adapter& a = adapter();
    {
        const std::lock_guard l(a.note_lock);
        a.link_note = a.link->description();
    }
    try {
        rt::start_thread(receive_loop, a.link.get()).detach();
    } catch (const std::system_error&) {
        why = "the system has no thread for it";
        return false;
    }
    a.wire.store(a.link.get(), std::memory_order_release);
    return true;
}

// What wasn't there at the start, tried again until it is: no network yet (Wi-Fi still connecting, the port held by a
// copy just closed), a peer whose computer was off or whose name nobody knew. It was looked for once, and the game had
// to be started again. On a thread of its own: a name server can take seconds to say no.
void keep_looking() {
    Adapter& a = adapter();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(g_lan_retry_ms.load(std::memory_order_relaxed)));
        if (lan::Link* const link = a.wire.load(std::memory_order_acquire)) {
            if (!link->incomplete()) return;
            if (std::string found; link->look_again(found)) {
                rt::log("LAN: now there: %s", found.c_str());
                const std::lock_guard l(a.note_lock);
                a.link_note = link->description();
            }
            continue;
        }
        open_link();
        if (!a.link) continue;
        if (std::string why; !take_wire(why)) {
            a.link.reset();
            continue;
        }
        const std::lock_guard l(a.note_lock);
        rt::log("LAN: the network is there now: the Broadband Adapter is on %s", a.link_note.c_str());
    }
}

// The time a frame takes on a 100 Mbit/s wire, with its preamble, checksum and gap.
uint64_t wire_ticks(uint32_t length) {
    const uint64_t bits = (uint64_t{length} + 24) * 8;
    return std::max<uint64_t>(1, bits * kTimerHz / 100000000u);
}

// The five-second report's line: the traffic since the last one, so a LAN game that stops
// hearing the other consoles shows in the log, not only on the settings menu's Game page.
void report_traffic() {
    const Adapter& a = adapter();
    static uint64_t sent = 0, received = 0, delivered = 0, dropped = 0;
    const uint64_t s = a.sent.load(), r = a.received.load(), d = a.delivered.load(), x = a.dropped.load();
    rt::log("  LAN: %llu frames sent, %llu received, %llu given to the game, %llu dropped (last 5 s)",
            static_cast<unsigned long long>(s - sent), static_cast<unsigned long long>(r - received),
            static_cast<unsigned long long>(d - delivered), static_cast<unsigned long long>(x - dropped));
    sent = s, received = r, delivered = d, dropped = x;
}

// ---- the driver's calls
void ETHInit(Cpu& c) {  // (mode) -> 1
    Adapter& a = adapter();
    if (!a.initialised) {
        a.initialised = true;
        a.mac = random_mac();
        if (a.opening.joinable()) a.opening.join();  // (long done, but for a name server that doesn't answer)
        else open_link();
        std::string why = std::move(a.open_note);
        if (a.link && !take_wire(why)) a.link.reset();
        if (a.link) {
            rt::log("LAN: the Broadband Adapter is %s, on %s%s%s", mac_text(a.mac).c_str(), a.link_note.c_str(), why.empty() ? "" : "; ",
                    why.c_str());
        } else {
            a.link_note = why;
            rt::log("LAN: the Broadband Adapter has no network (%s): the game sees its cable unplugged until there is one", why.c_str());
        }
        if (!a.link || a.link->incomplete()) {
            {
                const std::lock_guard l(a.note_lock);
                a.problem = why;
            }
            try {
                rt::start_thread(keep_looking).detach();
            } catch (const std::system_error&) {}  // (as it is, then)
        }
        add_timer_source(poll_adapter, adapter_deadline);
        g_device_report.store(report_traffic, std::memory_order_release);
        a.ready.store(true, std::memory_order_release);
    }
    c.r[3] = 1;
}
void ETHGetMACAddr(Cpu& c) {  // (u8 mac[6])
    const Adapter& a = adapter();
    for (unsigned i = 0; i < 6; ++i) rt::write8(c, c.r[3] + i, a.mac[i]);
}
void ETHSetProtoType(Cpu& c) {  // (u16* types, s32 count)
    Adapter& a = adapter();
    a.types.clear();
    const int32_t count = static_cast<int32_t>(c.r[4]);
    for (int32_t i = 0; i < std::min(count, 16); ++i) a.types.push_back(uint16_t(rt::read16(c, c.r[3] + 2 * uint32_t(i))));
}
void ETHSetRecvCallback(Cpu& c) {  // (header, frame)
    Adapter& a = adapter();
    a.on_header = c.r[3];
    a.on_frame = c.r[4];
    const bool listening = a.on_header && a.on_frame;
    a.listening.store(listening, std::memory_order_relaxed);
    if (!listening) {
        std::lock_guard l(a.lock);
        a.inbox.clear();
        a.waiting.store(false, std::memory_order_relaxed);
    }
}
void ETHGetLinkStateAsync(Cpu& c) {  // (BOOL* up) -> TRUE
    rt::write32(c, c.r[3], adapter().wire.load(std::memory_order_acquire) ? 1u : 0u);
    c.r[3] = 1;
}
void ETHSendAsync(Cpu& c) {  // (frame, length, done)
    Adapter& a = adapter();
    const uint32_t frame = c.r[3], length = c.r[4], done = c.r[5];
    uint32_t status = 0;
    if (length < lan::kMinFrame || length > lan::kMaxFrame || uint64_t{frame & 0x1FFFFFFFu} + length > kRam) {
        if (a.refused.fetch_add(1, std::memory_order_relaxed) < 4)
            rt::log("LAN: the game sent a frame of %u bytes at %08X: not one the adapter sends", length, frame);
        status = 0x80;  // (an error, as GoCallback counts them)
    } else if (lan::Link* const link = a.wire.load(std::memory_order_acquire)) {
        const uint8_t* const bytes = rt::guest_ptr(0x80000000u | (frame & 0x1FFFFFFFu));
        log_frame("out", bytes, length);
        if (link->send(bytes, length)) a.sent.fetch_add(1, std::memory_order_relaxed);
    }
    if (done) run_after(wire_ticks(length), [done, status](Cpu& cc) { guest_callback(cc, done, status, 0); });
}
void ETHAddMulticastAddress(Cpu& c) {  // (u8 mac[6])
    Adapter& a = adapter();
    Mac m;
    for (unsigned i = 0; i < 6; ++i) m[i] = uint8_t(rt::read8(c, c.r[3] + i));
    if (std::find(a.groups.begin(), a.groups.end(), m) == a.groups.end() && a.groups.size() < 64) a.groups.push_back(m);
}
void ETHClearMulticastAddresses(Cpu&) { adapter().groups.clear(); }

const build::Native kReplacements[] = {
    {"ETHInit", ETHInit},
    {"ETHSendAsync", ETHSendAsync},
    {"ETHGetMACAddr", ETHGetMACAddr},
    {"ETHSetRecvCallback", ETHSetRecvCallback},
    {"ETHGetLinkStateAsync", ETHGetLinkStateAsync},
    {"ETHSetProtoType", ETHSetProtoType},
    {"ETHAddMulticastAddress", ETHAddMulticastAddress},
    {"ETHClearMulticastAddresses", ETHClearMulticastAddresses},
};

}  // namespace

void set_lan(const LanSettings& lan) {
    Adapter& a = adapter();
    a.settings = lan;
    a.fitted = lan.on && build::current().address("ETHInit") != 0;
    if (lan.on && !a.fitted) rt::log("LAN: this build's description has no Broadband Adapter driver: LAN play is off");
    g_bba_fitted.store(a.fitted, std::memory_order_relaxed);
    if (a.fitted && !a.opening.joinable() && !a.initialised) {
        try {
            a.opening = std::thread(open_link);  // (the game stood still in ETHInit while the peers' names were looked up)
        } catch (const std::system_error&) {}  // (ETHInit opens it)
    }
}

std::string lan_status() {
    Adapter& a = adapter();
    if (!a.fitted) return "off";
    if (!a.ready.load(std::memory_order_acquire)) return "the Broadband Adapter is fitted; the game hasn't started its network yet";
    std::string on;
    {
        const std::lock_guard l(a.note_lock);
        on = a.wire.load(std::memory_order_acquire) ? a.link_note : "no network: " + a.link_note;
    }
    char text[700];
    std::snprintf(text, sizeof text, "%s: %llu frames sent, %llu received, %llu given to the game, %llu dropped. It is on %s",
                  mac_text(a.mac).c_str(),
                  static_cast<unsigned long long>(a.sent.load()), static_cast<unsigned long long>(a.received.load()),
                  static_cast<unsigned long long>(a.delivered.load()), static_cast<unsigned long long>(a.dropped.load()), on.c_str());
    return text;
}

std::vector<LanConsole> lan_consoles() {
    Adapter& a = adapter();
    std::vector<LanConsole> out;
    const auto now = std::chrono::steady_clock::now();
    const std::lock_guard l(a.note_lock);
    for (const auto& [mac, heard] : a.heard)
        if (now - heard.at < std::chrono::seconds(15)) out.push_back({heard.address, heard.match});
    return out;
}

std::vector<std::string> lan_heard() {
    std::vector<std::string> out;
    for (const LanConsole& one : lan_consoles()) out.push_back(one.address);
    return out;
}

bool take_lan_mismatch(LanConsole& which) {
    Adapter& a = adapter();
    const std::lock_guard l(a.note_lock);
    for (auto& [mac, heard] : a.heard) {
        if (heard.told || (heard.match != LanMatch::other_disc && heard.match != LanMatch::other_files)) continue;
        heard.told = true;
        which = {heard.address, heard.match};
        return true;
    }
    return false;
}

std::string take_lan_problem() {
    Adapter& a = adapter();
    if (!a.ready.load(std::memory_order_acquire)) return {};
    const std::lock_guard l(a.note_lock);
    return std::exchange(a.problem, {});
}

std::span<const rt::Provided> eth_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    if (!adapter().fitted) {
        at.clear();  // no adapter: the driver's calls stay the plan's stops (unreached: EXIGetID says there's none)
        return at;
    }
    return build::resolve(kReplacements, at);
}

}  // namespace mkdd
