// Native versions of RVL SDK memory and string routines for cached guest RAM.
// The lifter selects these by the original function's instruction fingerprint.
#pragma once

#include "qilin/rt/cpu.hpp"

namespace qilin::rt {

namespace native_memory_detail {

// Keep a native operation short so the lifted loop can deliver interrupts
// during larger transfers. Uncached aliases and devices use the lifted path.
constexpr uint32_t kMaxBytes = 256 * 1024;

inline bool cached_ram(uint32_t address, uint32_t size) {
    return address - 0x80000000u <= 0x01800000u - size;
}

inline bool can_access_pair(uint32_t a, uint32_t b, uint32_t size) {
    return size <= kMaxBytes && cached_ram(a, size) && cached_ram(b, size) && !poll_due();
}

}  // namespace native_memory_detail

inline bool try_native_memcpy_2007(Cpu& c) {
    const uint32_t dst = c.r[3], src = c.r[4], size = c.r[5];
    if (size < 16 || !native_memory_detail::can_access_pair(dst, src, size)) return false;

    // The original copies backwards whenever the source is below the destination.
    const uint32_t last = src < dst ? 0 : size - 1;
    c.r[0] = c.mem[src + last];
    c.r[4] = src + last;
    c.r[5] = 0;
    c.r[6] = dst + last;
    c.cr = (c.cr & 0x0FFFFFFFu) | (record(0, c.xer_so) << 28);
    c.xer_ca = 1;
    std::memmove(c.mem + dst, c.mem + src, size);
    return true;
}

inline bool try_native_fill_mem(Cpu& c) {
    const uint32_t dst = c.r[3], size = c.r[5];
    if (size < 32 || size > native_memory_detail::kMaxBytes ||
        !native_memory_detail::cached_ram(dst, size) || poll_due()) return false;

    const uint32_t value = c.r[4] & 0xFFu;
    const uint32_t end = dst + size;
    // The SDK's memset wrapper keeps its own return value. Reproduce the
    // fill helper's cursor, packed fill word, and condition state on exit.
    c.r[0] = value ? value * 0x01010100u : 0u - dst;
    c.r[3] = 0;
    c.r[4] = (end & ~3u) - 4;
    c.r[5] = 0;
    c.r[6] = end - 1;
    c.r[7] = value * 0x01010101u;
    c.cr = (c.cr & 0x0FFFFFFFu) | (record(0, c.xer_so) << 28);
    c.xer_ca = 1;
    std::memset(c.mem + dst, static_cast<int>(value), size);
    return true;
}

}  // namespace qilin::rt
