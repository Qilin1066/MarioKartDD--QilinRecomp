// The loads and stores a race's frame waits at: those that come first to memory it hasn't touched since the last
// frame, by address, from a trace of every access in the drawing half of races with one and with four players.
// (Nothing of the game is here but where they are.) qilin lift has them tell the runtime's trail their address
// (qilin/rt/ahead.hpp), which asks for what comes some steps on. Only time depends on this list.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace qilin {

inline constexpr uint32_t kColdGm4e01[] = {
    0x80023840, 0x8004FABC, 0x80055E6C, 0x8007C338, 0x8007DEC8, 0x8007F02C, 0x80081B0C, 0x80081C84, 0x80081C8C, 0x8012CBC0,
    0x8012CC7C, 0x8012CD18, 0x8012CDD4, 0x80145FB8, 0x80146034, 0x8014620C, 0x8014651C, 0x80146B04, 0x80146BE4, 0x80148960,
    0x80148C8C, 0x80148F78, 0x801490B0, 0x80149124, 0x80149284, 0x8017890C, 0x80183D90, 0x80183D94, 0x80183DB0, 0x8018FBF4,
    0x8018FC24, 0x801908D4, 0x801909D0, 0x8019140C, 0x80191438, 0x801DA7E4, 0x801DA7E8, 0x801F5210, 0x801F523C, 0x801F5254,
    0x801FF710, 0x801FF78C, 0x802A06D0, 0x802A07BC, 0x802A0830, 0x802A08D0, 0x802A08D4,
};

inline std::span<const uint32_t> cold_loads(std::string_view disc_id) {
    if (disc_id == "GM4E01") return kColdGm4e01;
    return {};
}

}  // namespace qilin
