// The last fraction of a millisecond before a deadline, which the system's timers can't meet: a loop of pauses
// and looks at the clock keeps a processor core at full power for it (and one that yields loses it to other
// programs for milliseconds: pause.hpp). Where the processor has an
// instruction to wait for a time or a write to memory (MWAITX: AMD since 2015, the Steam Deck; UMWAIT: Intel
// since 2020), the core rests between two looks, its other thread has it to itself, and what is waited for is
// seen as it is written. Elsewhere it is pauses. The core is never offered to anybody.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

#include "qilin/rt/pause.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#define MKDD_CPU_REST 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define MKDD_REST_TARGET(x)
#else
#include <cpuid.h>
#include <x86intrin.h>
#define MKDD_REST_TARGET(x) __attribute__((target(x)))
#endif
#endif

namespace mkdd {

enum class CpuRest { pause, mwaitx, umwait };

#if defined(MKDD_CPU_REST)
inline CpuRest find_cpu_rest() {
    unsigned r[4] = {};
    const auto ask = [&r](unsigned leaf) {
#if defined(_MSC_VER) && !defined(__clang__)
        int v[4] = {};
        __cpuid(v, static_cast<int>(leaf & 0x80000000u));
        if (static_cast<unsigned>(v[0]) < leaf) return false;
        __cpuidex(v, static_cast<int>(leaf), 0);
        for (int i = 0; i < 4; ++i) r[i] = static_cast<unsigned>(v[i]);
        return true;
#else
        return __get_cpuid_count(leaf, 0, &r[0], &r[1], &r[2], &r[3]) != 0;
#endif
    };
    if (ask(0x80000001u) && (r[2] >> 29 & 1)) return CpuRest::mwaitx;
    if (ask(7) && (r[2] >> 5 & 1)) return CpuRest::umwait;
    return CpuRest::pause;
}
namespace rest_detail {
// `cycles` of the time stamp counter at most, or until `flag`'s line is written. (Both leave the shallowest of the
// rests they have: awake again within a microsecond.)
MKDD_REST_TARGET("mwaitx") inline void mwaitx(const std::atomic<bool>& flag, uint32_t cycles) {
    _mm_monitorx(const_cast<void*>(static_cast<const void*>(&flag)), 0, 0);
    if (!flag.load(std::memory_order_acquire)) _mm_mwaitx(2, 0, cycles);  // (2: with the time limit)
}
MKDD_REST_TARGET("waitpkg") inline void umwait(const std::atomic<bool>& flag, uint32_t cycles) {
    _umonitor(const_cast<void*>(static_cast<const void*>(&flag)));
    if (!flag.load(std::memory_order_acquire)) (void)_umwait(1, __rdtsc() + cycles);
}
}  // namespace rest_detail
#else
inline CpuRest find_cpu_rest() { return CpuRest::pause; }
#endif

inline CpuRest cpu_rest() {
    static const CpuRest kind = find_cpu_rest();
    return kind;
}

// Until `end` or until `flag` is set, whichever comes first; true: the flag.
inline bool rest_until(const std::atomic<bool>& flag, std::chrono::steady_clock::time_point end, CpuRest kind = cpu_rest()) {
    for (;;) {
        if (flag.load(std::memory_order_acquire)) return true;
        const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) return false;
#if defined(MKDD_CPU_REST)
        // (A cycle of the counter is less than a nanosecond: `left` of them end before the time does. The last two
        // microseconds, a rest's own way in and out, are looked at the clock.)
        if (kind != CpuRest::pause && left > 2000) {
            const auto cycles = static_cast<uint32_t>(std::min<int64_t>(left - 1000, 50'000));
            if (kind == CpuRest::mwaitx) rest_detail::mwaitx(flag, cycles);
            else rest_detail::umwait(flag, cycles);
            continue;
        }
#else
        (void)kind;
#endif
        qilin::rt::cpu_pause();
    }
}

}  // namespace mkdd
