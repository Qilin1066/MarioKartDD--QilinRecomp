// Calls through a register that nearly always go to one place, by a count of calls in races and by the virtual
// tables: the call, and the function. The lifted code compares and calls that one directly, or inline where
// it is small (lift.hpp's LiftInput::steady_call); any other goes the usual way. So a line here that is wrong
// costs a comparison and nothing else.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>

namespace qilin {

struct SteadyCall {
    uint32_t call, target;  // the bctrl, and the function
};

inline constexpr SteadyCall kSteadyGm4e01[] = {
    // J3DTexGenBlock's getTexCoord and getTexMtx, called for a material's: the same two functions in the virtual
    // tables of all its classes that have any. They were 30 % of all calls through a register in a four-player race.
    {0x800534B8, 0x800740D4}, {0x800534D4, 0x800740D4}, {0x800534F0, 0x800740D4}, {0x8005350C, 0x800740D4}, {0x80053528, 0x800740D4},
    {0x80053544, 0x800740D4}, {0x80053560, 0x800740D4}, {0x8005357C, 0x800740D4}, {0x800535D8, 0x800740D4}, {0x800535F8, 0x800740D4},
    {0x80053618, 0x800740D4}, {0x80053638, 0x800740D4}, {0x80053658, 0x800740D4}, {0x80053678, 0x800740D4}, {0x80053698, 0x800740D4},
    {0x800536B8, 0x800740D4}, {0x8005AED0, 0x800740F8}, {0x80072360, 0x800740D4}, {0x8007247C, 0x800740D4}, {0x80075508, 0x800740F8},
    {0x80075600, 0x800740D4}, {0x80075620, 0x800740D4}, {0x80075648, 0x800740F8}, {0x80076F10, 0x800740D4}, {0x80076F3C, 0x800740F8},
    {0x800771D0, 0x800740D4}, {0x800771FC, 0x800740F8}, {0x8017BF44, 0x800740F8}, {0x8017C044, 0x800740F8}, {0x801834B4, 0x800740F8},
    {0x80183640, 0x800740F8}, {0x80183DA4, 0x800740F8}, {0x8019E1D4, 0x800740D4}, {0x8019E1F8, 0x800740F8},
};

inline std::span<const SteadyCall> steady_calls(std::string_view disc_id) {
    if (disc_id == "GM4E01") return kSteadyGm4e01;
    return {};
}
static_assert(std::ranges::is_sorted(kSteadyGm4e01, {}, &SteadyCall::call));  // (looked up by halves)

// The function a call of this build's goes to, or 0.
inline uint32_t steady_call(std::string_view disc_id, uint32_t call) {
    const std::span<const SteadyCall> all = steady_calls(disc_id);
    const auto it = std::ranges::lower_bound(all, call, {}, &SteadyCall::call);
    return it != all.end() && it->call == call ? it->target : 0;
}

}  // namespace qilin
