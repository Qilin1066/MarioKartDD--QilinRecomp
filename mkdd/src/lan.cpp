// The wire under the emulated Broadband Adapter (lan.hpp).
#include "lan.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#ifndef SIO_UDP_CONNRESET  // (not in every SDK's headers: its value is fixed)
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace mkdd::lan {

namespace {

constexpr uint8_t kMagic[4] = {'Q', 'B', 'A', '1'};
constexpr uint8_t kHelloMagic[4] = {'Q', 'B', 'H', '1'};
constexpr size_t kHelloSize = sizeof kHelloMagic + 6 + 6 + 8;  // (a later version may add to its end)

#if defined(_WIN32)
using Socket = SOCKET;
// The last send failed for want of a network to send on.
bool unreachable() {
    const int e = WSAGetLastError();
    return e == WSAENETUNREACH || e == WSAEHOSTUNREACH || e == WSAEADDRNOTAVAIL || e == WSAENETDOWN;
}
constexpr Socket kNoSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
std::string socket_error() {
    char text[64];
    std::snprintf(text, sizeof text, "socket error %d", WSAGetLastError());
    return text;
}
// Winsock is started once for the process and left running: the program ends with _Exit.
bool start_sockets(std::string& why) {
    static const int started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    if (started != 0) {
        char text[64];
        std::snprintf(text, sizeof text, "the network can't be started (error %d)", started);
        why = text;
        return false;
    }
    return true;
}
#else
using Socket = int;
bool unreachable() { return errno == ENETUNREACH || errno == EHOSTUNREACH || errno == EADDRNOTAVAIL || errno == ENETDOWN; }
constexpr Socket kNoSocket = -1;
void close_socket(Socket s) { ::close(s); }
std::string socket_error() { return std::strerror(errno); }
bool start_sockets(std::string&) { return true; }
#endif

// "host", "host:port" or "[v6]:port" is refused: the adapter's wire is IPv4, as its group is.
bool split_peer(const std::string& peer, std::string& host, uint16_t& port, std::string& error) {
    host = peer;
    port = 0;
    const size_t colon = peer.rfind(':');
    if (colon != std::string::npos) {
        host = peer.substr(0, colon);
        const std::string digits = peer.substr(colon + 1);
        unsigned value = 0;
        bool ok = !digits.empty() && digits.size() <= 5;
        for (char ch : digits) ok = ok && ch >= '0' && ch <= '9', value = value * 10 + unsigned(ch - '0');
        if (!ok || value == 0 || value > 65535) {
            error = "the peer " + peer + " has no port from 1 to 65535 after its colon";
            return false;
        }
        port = uint16_t(value);
    }
    if (host.empty()) {
        error = "a peer needs a name or an address before its port";
        return false;
    }
    if (host.find(':') != std::string::npos || host.find('[') != std::string::npos) {
        error = "the peer " + peer + " is an IPv6 address: the adapter's network is IPv4";
        return false;
    }
    return true;
}

}  // namespace

bool parse_peers(const std::string& text, std::vector<std::string>& out, std::string& error) {
    std::vector<std::string> peers;
    std::string one;
    const auto take = [&]() -> bool {
        if (one.empty()) return true;
        std::string host;
        uint16_t port = 0;
        if (!split_peer(one, host, port, error)) return false;
        if (std::find(peers.begin(), peers.end(), one) == peers.end()) peers.push_back(one);
        one.clear();
        return true;
    };
    for (const char ch : text) {
        if (ch == ',' || ch == ' ' || ch == '\t' || ch == ';') {
            if (!take()) return false;
        } else {
            one += ch;
        }
    }
    if (!take()) return false;
    if (peers.size() > 16) {
        error = "at most 16 peers (the game's LAN has eight consoles)";
        return false;
    }
    out = std::move(peers);
    return true;
}

std::vector<std::string> own_addresses() {
    std::vector<std::string> out;
    const auto add = [&](const in_addr& at) {
        char text[INET_ADDRSTRLEN] = {};
        const uint32_t v = ntohl(at.s_addr);
        // (Not the loopback interface's, nor one a network card gives itself when nobody gives it one.)
        if ((v >> 24) == 127 || (v >> 16) == 0xA9FE || v == 0 || !inet_ntop(AF_INET, &at, text, sizeof text)) return;
        if (std::find(out.begin(), out.end(), text) == out.end()) out.push_back(text);
    };
#if defined(_WIN32)
    std::string why;
    char host[256] = {};
    if (!start_sockets(why) || gethostname(host, sizeof host - 1) != 0) return out;
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET, hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, nullptr, &hints, &found) != 0) return out;
    for (const addrinfo* a = found; a; a = a->ai_next)
        if (a->ai_family == AF_INET && a->ai_addr) {
            sockaddr_in at{};
            std::memcpy(&at, a->ai_addr, sizeof at);
            add(at.sin_addr);
        }
    freeaddrinfo(found);
#else
    ifaddrs* found = nullptr;
    if (getifaddrs(&found) != 0) return out;
    for (const ifaddrs* a = found; a; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && (a->ifa_flags & IFF_UP)) {
            sockaddr_in at{};
            std::memcpy(&at, a->ifa_addr, sizeof at);
            add(at.sin_addr);
        }
    freeifaddrs(found);
#endif
    return out;
}

struct Link::Impl {
    Socket s = kNoSocket;
    sockaddr_in group{};
    sockaddr_in from{};  // the last datagram's
    uint16_t port = 0;
    std::atomic<bool> multicast{false};
    bool group_missing = false;        // asked for, not joined (look_again's own)
    std::vector<std::string> missing;  // the peers nobody knew (likewise)
    std::atomic<bool> incomplete{false};
    mutable std::mutex lock;           // peers, description: look_again adds to them while the game sends
    std::vector<sockaddr_in> peers;
    std::string description;
    std::vector<uint8_t> datagram = std::vector<uint8_t>(sizeof kMagic + kMaxFrame + 64);
    std::optional<Hello> hello;  // the last datagram's (take_hello)
    GroupRoute route;  // (lock) the interface the group is sent on
    ~Impl() {
        if (s != kNoSocket) close_socket(s);
    }
    bool join_group(std::string& why);
    bool add_peer(const std::string& peer, std::string& why);
};

// The local network's group joined: false, with why, where there is none to join.
bool Link::Impl::join_group(std::string& why) {
    group.sin_family = AF_INET;
    group.sin_port = htons(port);
    inet_pton(AF_INET, kGroup, &group.sin_addr);
    ip_mreq join{};
    join.imr_multiaddr = group.sin_addr;
    join.imr_interface.s_addr = htonl(INADDR_ANY);
    const unsigned char ttl = 1, loop = 1;  // this network only; and the copies on this computer
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&join), sizeof join) != 0) {
        why = "the local network's group can't be joined (" + socket_error() + "): only the peers are reached";
        return false;
    }
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop), sizeof loop);
    // Also on the loopback interface, where the group is sent once there is no network to
    // send it on (send): copies on a computer with no network still find each other.
    ip_mreq local = join;
    local.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&local), sizeof local);  // (may be the same one)
    {
        const std::lock_guard l(lock);
        description += std::string(", the local network's group ") + kGroup;
    }
    multicast.store(true, std::memory_order_release);
    return true;
}

// A peer's address looked up and added: false, with why, for a name nobody knows.
bool Link::Impl::add_peer(const std::string& peer, std::string& why) {
    std::string host;
    uint16_t own = 0;
    if (!split_peer(peer, host, own, why)) return false;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    if (const auto resolve = g_resolve_for_test.load()) {
        uint32_t address = 0;
        if (!resolve(host, address)) {
            why = "the peer " + peer + " can't be found";
            return false;
        }
        to.sin_addr.s_addr = address;
    } else {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* found = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) {
            why = "the peer " + peer + " can't be found";
            return false;
        }
        std::memcpy(&to, found->ai_addr, std::min<size_t>(sizeof to, size_t(found->ai_addrlen)));
        freeaddrinfo(found);
    }
    to.sin_port = htons(own ? own : port);
    char address[INET_ADDRSTRLEN] = {}, text[400];
    inet_ntop(AF_INET, &to.sin_addr, address, sizeof address);
    std::snprintf(text, sizeof text, ", peer %s (%s:%u)", peer.c_str(), address, unsigned(ntohs(to.sin_port)));
    const std::lock_guard l(lock);
    peers.push_back(to);
    description += text;
    return true;
}

bool Link::incomplete() const { return impl_ && impl_->incomplete.load(std::memory_order_acquire); }
std::string Link::description() const {
    const std::lock_guard l(impl_->lock);
    return impl_->description;
}
bool Link::look_again(std::string& found) {
    found.clear();
    if (!incomplete()) return false;
    Impl& d = *impl_;
    std::string why;
    if (d.group_missing && d.join_group(why)) d.group_missing = false, found = "the local network's group";
    std::erase_if(d.missing, [&](const std::string& peer) {
        if (!d.add_peer(peer, why)) return false;
        found += (found.empty() ? "" : ", ") + peer;
        return true;
    });
    d.incomplete.store(d.group_missing || !d.missing.empty(), std::memory_order_release);
    return !found.empty();
}

size_t Link::peer_count() const {
    const std::lock_guard l(impl_->lock);
    return impl_->peers.size();
}

std::unique_ptr<Link> Link::open(const Options& options, std::string& why) {
    why.clear();
    if (!start_sockets(why)) return nullptr;
    std::unique_ptr<Link> link(new Link);
    link->impl_ = std::make_unique<Impl>();
    Impl& d = *link->impl_;
    d.s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (d.s == kNoSocket) {
        why = "no UDP socket: " + socket_error();
        return nullptr;
    }
#if defined(_WIN32)
    // A peer not (yet) running answers a datagram with "port unreachable", which Winsock would
    // report as an error on the next receive: the wire is a hub's, and takes no notice.
    BOOL report = FALSE;
    DWORD returned = 0;
    WSAIoctl(d.s, SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &returned, nullptr, nullptr);
#endif
    // The console's input, sixty times a second, in small frames: marked as such (DSCP EF), a Wi-Fi
    // network sends them in its voice queue, ahead of downloads. (Windows takes no notice of it.)
    const int low_delay = 0xB8;
    setsockopt(d.s, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&low_delay), sizeof low_delay);
    // Several copies of the game on one computer share the port: each gets the group's datagrams.
    const int yes = 1;
    setsockopt(d.s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
#if defined(SO_REUSEPORT) && !defined(_WIN32)
    setsockopt(d.s, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&yes), sizeof yes);
#endif
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_port = htons(options.port);
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(d.s, reinterpret_cast<const sockaddr*>(&any), sizeof any) != 0) {
        why = "UDP port " + std::to_string(options.port) + " can't be used: " + socket_error();
        return nullptr;
    }
    d.port = options.port;
    d.description = "UDP port " + std::to_string(options.port);
    if (options.multicast) d.group_missing = !d.join_group(why);
    for (const std::string& peer : options.peers) {
        std::string error;
        if (d.add_peer(peer, error)) continue;
        why += (why.empty() ? "" : "; ") + error;
        d.missing.push_back(peer);
    }
    d.incomplete.store(d.group_missing || !d.missing.empty(), std::memory_order_release);
    if (!d.multicast && d.peers.empty()) {
        if (why.empty()) why = "neither the local network's group nor a peer: no other console can be reached";
        return nullptr;
    }
    return link;
}

Link::~Link() = default;

bool Link::send(const uint8_t* frame, size_t size) {
    if (!impl_ || size < kMinFrame || size > kMaxFrame) return false;
    uint8_t out[sizeof kMagic + kMaxFrame];
    std::memcpy(out, kMagic, sizeof kMagic);
    std::memcpy(out + sizeof kMagic, frame, size);
    return put(out, sizeof kMagic + size);
}

bool Link::send_hello(const Hello& hello) {
    if (!impl_) return false;
    uint8_t out[kHelloSize];
    std::memcpy(out, kHelloMagic, 4);
    std::memcpy(out + 4, hello.mac.data(), 6);
    std::memcpy(out + 10, hello.disc.data(), 6);
    for (unsigned i = 0; i < 8; ++i) out[16 + i] = uint8_t(hello.files >> (56 - 8 * i));
    return put(out, sizeof out);
}

std::optional<Hello> Link::take_hello() { return impl_ ? std::exchange(impl_->hello, std::nullopt) : std::nullopt; }

// One datagram to the group and every peer. (The game's thread sends its frames, the receiver's the hellos.)
bool Link::put(const uint8_t* out, size_t size) {
    Impl& d = *impl_;
    const std::lock_guard l(d.lock);
    const int n = int(size);
    bool any = false;
    const auto to = [&](const sockaddr_in& a) {
        any = ::sendto(d.s, reinterpret_cast<const char*>(out), n, 0, reinterpret_cast<const sockaddr*>(&a), sizeof a) == n || any;
    };
    if (d.multicast) {
        const bool was_loopback = d.route.loopback();
        const auto use = [&](bool loopback) {
            in_addr at{};
            at.s_addr = htonl(loopback ? INADDR_LOOPBACK : INADDR_ANY);  // (any: the system's own choice again)
            return setsockopt(d.s, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&at), sizeof at) == 0;
        };
        const auto group = [&] {
            return ::sendto(d.s, reinterpret_cast<const char*>(out), n, 0, reinterpret_cast<const sockaddr*>(&d.group), sizeof d.group) == n;
        };
        any = d.route.send(std::chrono::steady_clock::now(), use, group, [] { return unreachable(); });
        if (was_loopback && !d.route.loopback()) {
            // The network is back: its group joined there too (refused where this socket is in it already).
            ip_mreq join{};
            join.imr_multiaddr = d.group.sin_addr;
            join.imr_interface.s_addr = htonl(INADDR_ANY);
            setsockopt(d.s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&join), sizeof join);
        }
    }
    for (const sockaddr_in& peer : d.peers) to(peer);
    return any;
}

std::string Link::sender() const {
    char text[INET_ADDRSTRLEN] = {};
    return impl_ && inet_ntop(AF_INET, &impl_->from.sin_addr, text, sizeof text) ? text : "";
}

bool Link::receive(std::vector<uint8_t>& frame, int timeout_ms) {
    if (!impl_) return false;
    Impl& d = *impl_;
    // A socket in error (the network adapter switched off, the interface gone) answers at once,
    // every time: without a pause the receiver thread would spin a core until it came back.
    const auto failed = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(timeout_ms, 1, 200)));
        return false;
    };
#if defined(_WIN32)
    WSAPOLLFD p{};
    p.fd = d.s;
    p.events = POLLRDNORM;
    const int ready = WSAPoll(&p, 1, timeout_ms);
#else
    pollfd p{};
    p.fd = d.s;
    p.events = POLLIN;
    const int ready = ::poll(&p, 1, timeout_ms);
#endif
    if (ready == 0) return false;
    if (ready < 0) return failed();
    socklen_t from_size = sizeof d.from;
    const auto got = ::recvfrom(d.s, reinterpret_cast<char*>(d.datagram.data()), int(d.datagram.size()), 0, reinterpret_cast<sockaddr*>(&d.from), &from_size);
    if (got < 0) {
#if defined(_WIN32)
        if (WSAGetLastError() == WSAEMSGSIZE) return false;  // a datagram too large for a frame: skipped
#else
        if (errno == EINTR) return false;
#endif
        return failed();
    }
    const size_t n = size_t(got);
    if (n >= kHelloSize && std::memcmp(d.datagram.data(), kHelloMagic, sizeof kHelloMagic) == 0) {
        Hello& h = d.hello.emplace();
        std::memcpy(h.mac.data(), d.datagram.data() + 4, 6);
        std::memcpy(h.disc.data(), d.datagram.data() + 10, 6);
        for (unsigned i = 0; i < 8; ++i) h.files = h.files << 8 | d.datagram[16 + i];
        return false;
    }
    if (n < sizeof kMagic + kMinFrame || n > sizeof kMagic + kMaxFrame || std::memcmp(d.datagram.data(), kMagic, sizeof kMagic) != 0)
        return false;
    frame.assign(d.datagram.begin() + sizeof kMagic, d.datagram.begin() + long(n));
    return true;
}

}  // namespace mkdd::lan
