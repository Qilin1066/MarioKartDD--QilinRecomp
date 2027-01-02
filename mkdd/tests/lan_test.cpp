// LAN play without the game: lan.cpp's wire between two links over the loopback
// interface, and eth.cpp's Broadband Adapter driver calls over it, with
// another link standing in for a second console. The adapter's receive filter
// (its address, broadcast, the frame types asked for), the two receive
// callbacks, a send reaching the other console and its completion.
// Exits 77 (skipped) where no UDP socket can be had on the loopback interface.
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "builds.hpp"
#include "device_harness.hpp"
#include "eth.hpp"
#include "lan.hpp"

namespace rt = qilin::rt;
using namespace harness;

namespace {
constexpr uint32_t kOnHeader = 0x80200000u, kOnFrame = 0x80200010u, kOnSent = 0x80200020u;
constexpr uint32_t kBuffer = 0x80110000u, kMacAt = 0x80100000u, kTypes = 0x80100020u, kOut = 0x80100100u, kLink = 0x80100040u;
struct HeaderCall {
    uint32_t type, length;
};
std::vector<HeaderCall> headers;
}  // namespace

namespace mkdd {
void wake_idle() {}
// The adapter's first callback: the buffer to receive into (IPEther's Callback0).
uint32_t guest_call(rt::Cpu&, uint32_t fn, uint32_t a0, uint32_t a1) {
    if (fn == kOnHeader) headers.push_back({a0, a1});
    return fn == kOnHeader ? kBuffer : 0;
}
}  // namespace mkdd

namespace {
uint16_t pick_port() {
    std::random_device device;
    return static_cast<uint16_t>(40000 + device() % 20000);
}
std::vector<uint8_t> frame(const uint8_t* to, const uint8_t* from, uint16_t type, size_t payload) {
    std::vector<uint8_t> f(14 + payload);
    std::memcpy(f.data(), to, 6);
    std::memcpy(f.data() + 6, from, 6);
    f[12] = uint8_t(type >> 8), f[13] = uint8_t(type);
    for (size_t i = 0; i < payload; ++i) f[14 + i] = uint8_t(i * 7 + 1);
    return f;
}
}  // namespace

int main() {
    // ---- the settings' peer list
    {
        std::vector<std::string> peers;
        std::string why;
        check(mkdd::lan::parse_peers("192.168.1.20, console-2:26600;10.0.0.5", peers, why) && peers.size() == 3 && peers[1] == "console-2:26600",
              "peers are names or addresses with an optional port, separated by commas, spaces or semicolons");
        check(mkdd::lan::parse_peers("", peers, why) && peers.empty(), "no peers at all");
        check(!mkdd::lan::parse_peers("host:70000", peers, why) && !why.empty(), "a port past 65535 is refused, and said why");
        check(!mkdd::lan::parse_peers(":26510", peers, why), "a port with no name before it is refused");
        check(!mkdd::lan::parse_peers("[::1]:26510", peers, why), "an IPv6 address is refused: the adapter's network is IPv4");
        check(mkdd::lan::parse_peers("a b a", peers, why) && peers.size() == 2, "a peer named twice is sent to once");
    }

    {
        // The group's interface: a moment without a network, then the network again.
        using Clock = std::chrono::steady_clock;
        mkdd::lan::GroupRoute route;
        bool network = true, on_loopback = false;
        unsigned by_network = 0, by_loopback = 0;
        const auto use = [&](bool loopback) { on_loopback = loopback; return true; };
        const auto put = [&] {
            if (on_loopback) return ++by_loopback, true;
            return network ? (++by_network, true) : false;
        };
        const auto unreachable = [] { return true; };
        Clock::time_point t{std::chrono::hours(1)};
        check(route.send(t, use, put, unreachable) && by_network == 1 && !route.loopback(), "the group is sent on the network");
        network = false;
        check(route.send(t, use, put, unreachable) && by_loopback == 1 && route.loopback(), "with no network, on the loopback interface");
        network = true;
        check(route.send(t + std::chrono::seconds(1), use, put, unreachable) && by_loopback == 2, "for a few seconds");
        check(route.send(t + std::chrono::seconds(4), use, put, unreachable) && by_network == 2 && !route.loopback() && !on_loopback,
              "and on the network again once it is back");
        network = false;
        route.send(t + std::chrono::seconds(5), use, put, unreachable);
        check(route.send(t + std::chrono::seconds(9), use, put, unreachable) && route.loopback() && on_loopback, "still none: the loopback interface stays");
        mkdd::lan::GroupRoute other;
        check(!other.send(t, use, [] { return false; }, [] { return false; }) && !other.loopback(), "another failure doesn't move the group");
    }

    // ---- two links over the loopback interface
    uint16_t port_a = 0, port_b = 0;
    std::unique_ptr<mkdd::lan::Link> a, b;
    for (int tries = 0; tries < 8 && (!a || !b); ++tries) {
        port_a = pick_port(), port_b = static_cast<uint16_t>(port_a + 1);
        std::string why;
        mkdd::lan::Options oa, ob;
        oa.port = port_a, ob.port = port_b;
        oa.multicast = ob.multicast = false;
        oa.peers = {"127.0.0.1:" + std::to_string(port_b)};
        ob.peers = {"127.0.0.1:" + std::to_string(port_a)};
        a = mkdd::lan::Link::open(oa, why);
        b = a ? mkdd::lan::Link::open(ob, why) : nullptr;
        if (!b) a.reset();
    }
    if (!a || !b) {
        std::printf("skipped: no UDP sockets on the loopback interface\n");
        return 77;
    }
    {
        mkdd::lan::Options none;
        none.port = pick_port();
        none.multicast = false;
        std::string why;
        check(!mkdd::lan::Link::open(none, why) && !why.empty(), "a link that reaches no one isn't opened, and says why");
    }
    {   // A second peer nobody knows yet: the first is reached meanwhile, the second once it is known.
        static bool known = false;
        mkdd::lan::g_resolve_for_test = +[](const std::string& host, uint32_t& address) {
            const uint8_t loopback[4] = {127, 0, 0, 1};
            std::memcpy(&address, loopback, 4);
            return host != "late" || known;
        };
        mkdd::lan::Options two;
        two.multicast = false, two.peers = {"early:" + std::to_string(port_b), "late:" + std::to_string(port_b)};
        std::unique_ptr<mkdd::lan::Link> link;
        std::string why, found;
        for (int tries = 0; tries < 8 && !link; ++tries) two.port = pick_port(), link = mkdd::lan::Link::open(two, why);
        check(link && link->incomplete() && link->peer_count() == 1 && why.find("late") != std::string::npos, "a peer that can't be found leaves the link open for the others");
        check(link && !link->look_again(found) && link->incomplete(), "still unknown, it stays looked for");
        known = true;
        check(link && link->look_again(found) && found == two.peers[1] && !link->incomplete() && link->peer_count() == 2 && link->description().find("late") != std::string::npos,
              "known at last, it is sent to as well");
        mkdd::lan::g_resolve_for_test = nullptr;
    }
    const uint8_t mac_x[6] = {0x00, 0x09, 0xBF, 1, 2, 3}, mac_y[6] = {0x00, 0x09, 0xBF, 4, 5, 6};
    const auto sent = frame(mac_y, mac_x, 0x0800, 46);
    check(a->send(sent.data(), sent.size()), "a frame goes out to the peer");
    std::vector<uint8_t> got;
    check(b->receive(got, 2000) && got == sent, "and arrives whole at the other link");
    check(!a->send(sent.data(), 13) && !a->send(sent.data(), mkdd::lan::kMaxFrame + 1), "a frame shorter than its header, or past 1514 bytes, isn't sent");
    check(!b->receive(got, 50), "nothing else arrived");
    a.reset();

    // ---- the adapter's driver, with link b as the other console
    qilin::set_running_build(*qilin::build_named("GM4E01"));
    rt::init({{}, {}});
    auto cpu = rt::new_cpu();
    mkdd::LanSettings settings;
    settings.on = true;
    settings.port = port_a;
    settings.multicast = false;
    // The other console's computer isn't on yet as the game starts: its name is known only later.
    static std::atomic<bool> known{false};
    mkdd::lan::g_resolve_for_test = +[](const std::string& host, uint32_t& address) {
        const uint8_t loopback[4] = {127, 0, 0, 1};
        std::memcpy(&address, loopback, 4);
        return host == "console-b" && known.load();
    };
    mkdd::g_lan_retry_ms = 20;
    settings.files = 0xABCDEF0123456789u, mkdd::g_lan_hello_ms = 50;
    settings.peers = {"console-b:" + std::to_string(port_b)};
    check(mkdd::lan_status() == "off", "before it's fitted the adapter is off");
    mkdd::set_lan(settings);
    check(mkdd::g_bba_fitted.load() && mkdd::eth_replacements().size() == 8, "fitted: serial port 1 holds it, and its eight calls are answered");
    const auto call = [&](const char* name, uint32_t r3 = 0, uint32_t r4 = 0, uint32_t r5 = 0) {
        cpu.r[3] = r3, cpu.r[4] = r4, cpu.r[5] = r5;
        for (const auto& r : mkdd::eth_replacements())
            if (std::strcmp(name, r.name) == 0) {
                r.fn(cpu);
                return cpu.r[3];
            }
        std::fprintf(stderr, "unknown replacement: %s\n", name);
        ++failures;
        return 0xDEADBEEFu;
    };
    check(call("ETHInit", 0) == 1, "ETHInit finds the adapter");
    call("ETHGetMACAddr", kMacAt);
    uint8_t mac[6];
    std::memcpy(mac, rt::guest_ptr(kMacAt), 6);
    check(mac[0] == 0x00 && mac[1] == 0x09 && mac[2] == 0xBF, "its address has the adapter maker's prefix");
    check(call("ETHGetLinkStateAsync", kLink) == 1 && rt::peek32(kLink) == 0, "with nobody to reach yet the cable is out");
    check(mkdd::take_lan_problem().find("console-b") != std::string::npos && mkdd::take_lan_problem().empty(), "the player is told whom it can't find, once");
    check(mkdd::lan_status().find("no network") != std::string::npos, "and the status says so");
    known = true;
    for (int i = 0; i < 200 && (call("ETHGetLinkStateAsync", kLink), rt::peek32(kLink) != 1); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    check(rt::peek32(kLink) == 1, "the computer on, the link comes up by itself");
    rt::poke16(kTypes, 0x0800), rt::poke16(kTypes + 2, 0x0806);
    call("ETHSetProtoType", kTypes, 2);
    call("ETHSetRecvCallback", kOnHeader, kOnFrame);
    check(mkdd::lan_status().find("frames sent") != std::string::npos, "the status names the adapter's traffic");

    // Frames from the other console: one for another address, one of a type not asked for, then
    // one for this adapter and a broadcast ARP; only the last two come in.
    const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    const auto elsewhere = frame(mac_x, mac_y, 0x0800, 46), ipv6 = frame(mac, mac_y, 0x86DD, 46);
    const auto ours = frame(mac, mac_y, 0x0800, 100), arp = frame(broadcast, mac_y, 0x0806, 28);
    for (const auto* f : {&elsewhere, &ipv6, &ours, &arp}) b->send(f->data(), f->size());
    callbacks.clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (callbacks.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        deliver(cpu);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    deliver(cpu);
    {   // Who was heard: the other console once, whatever it sent; this one's own frames come back and are nobody's.
        const auto heard = mkdd::lan_heard();
        check(heard.size() == 1 && heard[0] == "127.0.0.1", "the other console is heard, by its computer's address");
        for (const std::string& own : mkdd::lan::own_addresses())
            check(!own.starts_with("127.") && !own.starts_with("169.254.") && std::count(own.begin(), own.end(), '.') == 3, "this computer's own addresses are ones another can reach");
    }
    {   // What the other console plays with: nothing said yet, then other mods, then the same, then another disc.
        const auto match = [&](mkdd::LanMatch wanted) {
            for (int i = 0; i < 100; ++i) {
                const auto all = mkdd::lan_consoles();
                if (all.size() == 1 && all[0].match == wanted) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            return false;
        };
        mkdd::LanConsole which;
        check(match(mkdd::LanMatch::unsaid) && !mkdd::take_lan_mismatch(which), "a copy that says nothing of its mods isn't blamed for them");
        mkdd::lan::Hello hello;
        std::memcpy(hello.mac.data(), mac_y, 6), std::memcpy(hello.disc.data(), "GM4E01", 6);
        hello.files = 0x1234;
        check(b->send_hello(hello) && match(mkdd::LanMatch::other_files), "other mods over there are noticed");
        check(mkdd::take_lan_mismatch(which) && which.address == "127.0.0.1" && which.match == mkdd::LanMatch::other_files && !mkdd::take_lan_mismatch(which),
              "and told, once");
        b->send_hello(hello), std::this_thread::sleep_for(std::chrono::milliseconds(60));
        check(!mkdd::take_lan_mismatch(which), "not again each time it says so");
        hello.files = settings.files;
        check(b->send_hello(hello) && match(mkdd::LanMatch::same) && !mkdd::take_lan_mismatch(which), "the same mods: nothing to tell");
        hello.disc[3] = 'P';
        check(b->send_hello(hello) && match(mkdd::LanMatch::other_disc) && mkdd::take_lan_mismatch(which) && which.match == mkdd::LanMatch::other_disc,
              "another release of the game is told too");
        // And what this one says of itself.
        std::optional<mkdd::lan::Hello> own;
        std::vector<uint8_t> none;
        for (int i = 0; i < 100 && !own; ++i) (void)b->receive(none, 50), own = b->take_hello();
        check(own && std::memcmp(own->mac.data(), mac, 6) == 0 && own->files == settings.files && std::string(own->disc.begin(), own->disc.end()) == "GM4E01",
              "this console says its own disc and mods");
    }
    check(headers.size() == 2 && headers[0].type == 0x0800 && headers[0].length == ours.size() + 4 && headers[1].type == 0x0806,
          "only frames for this adapter, of the types asked for, reach the header callback, with the checksum counted");
    check(callbacks.size() == 2 && callbacks[0].fn == kOnFrame && callbacks[0].a0 == kBuffer && callbacks[0].a1 == ours.size() + 4,
          "then the frame callback, with the buffer it gave");
    check(std::memcmp(rt::guest_ptr(kBuffer), arp.data(), arp.size()) == 0, "the frame is in the buffer from its destination address");

    // A send from the game reaches the other console; its completion comes after the wire's time.
    const auto out = frame(mac_y, mac, 0x0800, 46);
    std::memcpy(rt::guest_ptr(kOut), out.data(), out.size());
    callbacks.clear();
    call("ETHSendAsync", kOut, uint32_t(out.size()), kOnSent);
    check(callbacks.empty(), "a send isn't done at once");
    advance(cpu, ms(1));
    check(callbacks.size() == 1 && callbacks[0].fn == kOnSent && callbacks[0].a0 == 0, "it is done, cleanly, as an interrupt");
    std::vector<uint8_t> heard;
    for (int i = 0; i < 40 && heard != out; ++i) (void)b->receive(heard, 200);  // (hellos between)
    check(heard == out, "and the other console has the frame");
    callbacks.clear();
    call("ETHSendAsync", kOut, 8, kOnSent);
    advance(cpu, ms(1));
    check(callbacks.size() == 1 && callbacks[0].a0 == 0x80, "a frame too short to send is an error");

    // Muted (IFMute): nothing comes in.
    call("ETHSetRecvCallback", 0, 0);
    headers.clear(), callbacks.clear();
    b->send(ours.data(), ours.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    deliver(cpu);
    check(headers.empty() && callbacks.empty(), "muted, the adapter takes nothing in");

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    std::fflush(stdout);
    std::_Exit(failures ? 1 : 0);  // (the adapter's receiver thread runs to the end)
}
