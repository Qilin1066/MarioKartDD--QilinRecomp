// The wire under the emulated Broadband Adapter (eth.cpp): the Ethernet frames
// the game's network stack sends, carried between running copies of the game in
// UDP datagrams, as a hub would carry them between consoles.
//
// Each datagram is the magic "QBA1" and one frame, from its destination address
// to the end of its payload (no checksum: UDP has its own). They go to an IPv4
// multicast group on the local network (every copy on this computer and on the
// others of its network that joined it), and to each peer named in the
// settings (a computer the group doesn't reach: another network, over a VPN).
// Beside the frames each copy says every few seconds what it plays with (Hello,
// magic "QBH1"): the consoles of a LAN race each compute it for themselves
// from everybody's buttons, so a changed course on one of them lets the races
// drift apart without a word. An older copy takes no notice of it.
// What comes in is every datagram that carries a frame; whether a frame is for
// this console is the adapter's to decide, as a hub delivers every frame to
// every port.
//
// No SDL, no game: lan_test.cpp runs two links over the loopback interface.
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mkdd::lan {

inline constexpr uint16_t kDefaultPort = 26510;
inline constexpr const char* kGroup = "239.255.66.65";  // administratively scoped (RFC 2365): never routed past the site
inline constexpr size_t kMinFrame = 14, kMaxFrame = 1514;  // an Ethernet header, up to a full payload of 1500

struct Options {
    uint16_t port = kDefaultPort;  // the UDP port every copy uses
    bool multicast = true;         // join the group (the local network); off: the peers only
    std::vector<std::string> peers;  // "host" or "host:port", each sent every frame
};

// What a copy of the game plays with.
struct Hello {
    std::array<uint8_t, 6> mac{};   // its adapter's address: whose frames are meant
    std::array<char, 6> disc{};     // "GM4E01"
    uint64_t files = 0;             // the player's own files a race is computed from (boot.hpp's own_files_mark); 0: none
    bool operator==(const Hello&) const = default;
};

// Tests: names looked up here instead of by the system. True with the address (in network order) of one that is known.
inline std::atomic<bool (*)(const std::string& host, uint32_t& address)> g_resolve_for_test{nullptr};

// The settings' peer list: names or addresses, each with an optional :port,
// separated by commas or spaces. False with `error` for one that doesn't read
// (a port out of range, an empty name).
bool parse_peers(const std::string& text, std::vector<std::string>& out, std::string& error);

// Which interface the group is sent on: the network's, or, while the system knows no network to send
// it on, the loopback interface, where copies on this computer still find each other. The network is
// tried again every few seconds: one send refused (Wi-Fi gone for a moment, or not up yet) left the
// group on the loopback interface, and no other computer heard this one, until the program ended.
// The socket's work is the caller's: use(loopback) points the group's sends at an interface,
// send() sends the frame, unreachable() says whether that failed for want of a network.
class GroupRoute {
public:
    static constexpr std::chrono::seconds kTryNetwork{3};
    template <class Use, class Send, class Unreachable>
    bool send(std::chrono::steady_clock::time_point now, const Use& use, const Send& send, const Unreachable& unreachable) {
        if (!loopback_) {
            if (send()) return true;
            if (!unreachable() || !use(true)) return false;
            loopback_ = true, tried_ = now;
            return send();
        }
        if (now - tried_ >= kTryNetwork) {
            tried_ = now;
            if (use(false) && send()) {
                loopback_ = false;
                return true;
            }
            if (!use(true)) {  // (then the network's it stays: the next send is told)
                loopback_ = false;
                return false;
            }
        }
        return send();
    }
    bool loopback() const { return loopback_; }

private:
    bool loopback_ = false;
    std::chrono::steady_clock::time_point tried_{};
};

// This computer's own addresses on its networks (IPv4, none of the loopback interface's): what another player types in.
std::vector<std::string> own_addresses();

class Link {
public:
    // Open the socket, join the group and look up the peers. Null, with why,
    // if the socket can't be had (the port taken by something else, no
    // network at all); a peer that can't be looked up is left out and said
    // in `why` with the link still opened.
    static std::unique_ptr<Link> open(const Options& options, std::string& why);
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // One frame to the group and every peer. False if it went nowhere.
    bool send(const uint8_t* frame, size_t size);
    // Wait up to `timeout_ms` for a datagram that carries a frame: true with
    // the frame in `frame`. Other datagrams on the port are skipped.
    bool receive(std::vector<uint8_t>& frame, int timeout_ms);
    // What the last datagram said of its console, if it was a Hello (receive was false then); the receiver's own thread.
    std::optional<Hello> take_hello();
    bool send_hello(const Hello& hello);  // to everybody, as a frame
    std::string sender() const;  // whose the last received one is (the receiver's own thread): "192.168.1.20"
    // What the log says of it: the port, the group, the peers.
    std::string description() const;
    size_t peer_count() const;
    // Something asked for isn't there yet: a peer whose name nobody knew, the group that couldn't be joined (no network
    // as the game started). look_again tries those once more (a name can take seconds to be refused: not on the
    // receiver's or the game's thread): true, with what was found, if any came.
    bool incomplete() const;
    bool look_again(std::string& found);

private:
    Link() = default;
    bool put(const uint8_t* datagram, size_t size);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mkdd::lan
