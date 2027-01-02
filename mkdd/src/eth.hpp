// The Broadband Adapter (eth.cpp): LAN play. Off unless the settings' [network]
// lan is on; then serial port 1 answers as the adapter and the driver's calls
// (dolphin/eth) are answered natively over lan.hpp's wire.
#pragma once

#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qilin/rt/system.hpp"

namespace mkdd {

// Whether serial port 1 holds the adapter (exi.cpp's EXIGetID answers it). Set
// by set_lan before the game starts; exi.cpp reads it with no other part of
// the adapter linked (its test).
inline std::atomic<bool> g_bba_fitted{false};
inline constexpr uint32_t kBbaExiId = 0x04020200u;  // EXI_ETHER: what EXIGetID gives for the adapter

struct LanSettings {
    bool on = false;
    uint16_t port = 26510;
    bool multicast = true;
    std::vector<std::string> peers;
    uint64_t files = 0;  // what of the player's own a race is computed from (boot.hpp's own_files_mark), told to the others
};
// Fit the adapter (or not), from main before the game starts: only where the
// running build's description has the driver's places (GM4E01, GM4P01).
void set_lan(const LanSettings& lan);
// For the settings menu and the report: what the adapter is doing ("off", its
// address and the wire, frames sent and received).
std::string lan_status();
std::vector<std::string> lan_heard();  // the other consoles heard from in the last seconds, by their computers' addresses
// Whether a console heard plays what this one does. Each computes the race for itself, so one with another disc or other
// mods shows another race after a while: unsaid is a copy too old to say what it has.
enum class LanMatch : uint8_t { unsaid, same, other_disc, other_files };
struct LanConsole {
    std::string address;
    LanMatch match = LanMatch::unsaid;
};
// What is said of it, in English, {0} its address.
constexpr const char* lan_mismatch_text(LanMatch m) {
    return m == LanMatch::other_disc    ? "LAN play: {0} plays another release of the game than this computer. A race together would drift apart: use the same one everywhere."
           : m == LanMatch::other_files ? "LAN play: {0} uses other mods than this computer. A race together would drift apart: put the same files in the mods folder everywhere, or none."
                                        : "{0} runs an older version of this program, which can't say whether it uses the same mods.";
}
std::vector<LanConsole> lan_consoles();  // as lan_heard
bool take_lan_mismatch(LanConsole& which);  // once for each console that doesn't match: true with it
inline std::atomic<unsigned> g_lan_hello_ms{3000};  // how often this one says what it has (tests: shorter)
// Once: why the adapter has no network, or whom it can't reach, as the game started; "" for nothing. What is missing is
// looked for again every g_lan_retry_ms (tests: shorter).
std::string take_lan_problem();
inline std::atomic<unsigned> g_lan_retry_ms{5000};

std::span<const qilin::rt::Provided> eth_replacements();

}  // namespace mkdd
