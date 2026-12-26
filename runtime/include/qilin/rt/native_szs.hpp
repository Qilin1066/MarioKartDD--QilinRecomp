// JSystem's Yaz0 readers, natively: decompSZS_subroutine of JKRDvdRipper.cpp and of JKRAram.cpp,
// which unpack an archive while its file is still being read, a bufferful at a time. Every course,
// kart and menu goes through them. The lifted originals move one byte at a time and count each in
// memory; here a run of literals and a repeated stretch are moved whole.
//
// The refill between two bufferfuls (nextSrcData, which waits for the disc or the ARAM) is the
// game's own function, called where and as the original calls it, with the registers, the count and
// the stack frame as they would be then: other threads run meanwhile.
//
// Not taken here: a read that skips the start of the file (it goes through a ring buffer), and
// arguments that aren't a Yaz0 file unpacked to main memory.
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>

#include "qilin/rt/cpu.hpp"
#include "qilin/rt/native_memory.hpp"

namespace qilin::rt {

// Where a build has one reader's variables (off r13), and the return address of its refill call.
struct SzsPlaces {
    uint32_t skip, most, limit, left, count, result;
    uint32_t refill_return;
};
inline constexpr SzsPlaces kSzsDvdGm4e01{0u - 26612u, 0u - 26604u, 0u - 26620u, 0u - 26624u, 0u - 26608u, 0u - 26596u, 0x800122B4u};
inline constexpr SzsPlaces kSzsAramGm4e01{0u - 26776u, 0u - 26768u, 0u - 26784u, 0u - 26788u, 0u - 26772u, 0u - 26760u, 0x8000AFA8u};

namespace native {

template <size_t N>
QILIN_INLINE void move(uint8_t* to, const uint8_t* from) {
    uint8_t v[N];
    std::memcpy(v, from, N);
    std::memcpy(to, v, N);
}
// n bytes at `to` as from `back` bytes before it, each written before a later one reads it: what a
// loop over the bytes gives, and nothing past the n.
inline void repeat(uint8_t* to, uint32_t back, uint32_t n) {
    if (back == 1) {
        std::memset(to, to[-1], n);
        return;
    }
    if (back < 8) {
        // Eight bytes one by one; from there the pattern also repeats at a multiple of `back`.
        const uint32_t first = std::min(n, 8u);
        for (uint32_t i = 0; i < first; ++i) to[i] = to[static_cast<ptrdiff_t>(i) - static_cast<ptrdiff_t>(back)];
        if (n <= 8) return;
        to += first, n -= first;
        back *= (7 + back) / back;  // (the least that is 8 or more: as far back as the pattern reaches)
    }
    const uint8_t* const from = to - back;
    uint32_t i = 0;
    if (back >= 16) {
        for (; i + 16 <= n; i += 16) move<16>(to + i, from + i);
        if (i == n) return;
        if (n >= 16) return move<16>(to + n - 16, from + n - 16);
    }
    for (; i + 8 <= n; i += 8) move<8>(to + i, from + i);
    if (i == n) return;
    if (n >= 8) return move<8>(to + n - 8, from + n - 8);
    for (; i < n; ++i) to[i] = from[i];
}

}  // namespace native

// (source, destination); the rest in the reader's variables. 0, or -1 if a refill failed.
inline bool try_native_szs(Cpu& c, const SzsPlaces& at, void (*refill)(Cpu&)) {
    const Mem m{c.mem, c};
    uint32_t src = c.r[3], to = c.r[4];
    const uint32_t sp = c.r[1], base = c.r[13], back = c.lr;
    const auto cached = native_memory_detail::cached_ram;
    if (!cached(src, 64) || !cached(base - 32768u, 65536) || !cached(sp - 32, 64)) return false;
    if (get32(m, src) != 0x59617A30u || get32(m, base + at.skip) != 0) return false;  // "Yaz0"
    const uint32_t size = get32(m, src + 4), most = to + get32(m, base + at.most), end = std::min(to + size, most);
    if (end - to - 1u >= 0x01000000u || !cached(to - 0x1000, end - to + 0x1000)) return false;
    const auto apart = [&](uint32_t a, uint32_t bytes) { return a - to >= end - to && to - a >= bytes; };
    if (!apart(base - 32768u, 65536) || !apart(sp - 32, 40)) return false;
    const uint32_t saved[3] = {c.r[29], c.r[30], c.r[31]};
    put32(m, sp - 32, sp), put32(m, sp + 4, back);
    for (uint32_t k = 0; k < 3; ++k) put32(m, sp - 12 + 4 * k, saved[k]);
    c.r[1] = sp - 32;
    // The registers the original's last piece leaves, kept as the Cpu's own between pieces.
    c.r[5] = most, c.r[6] = size, c.r[7] = 0;
    const auto leave = [&](uint32_t result) {
        c.r[0] = back, c.r[1] = sp, c.r[3] = result, c.lr = back;
        c.r[29] = saved[0], c.r[30] = saved[1], c.r[31] = saved[2];
        c.cr = (c.cr & 0x0FFFFFFFu) | (2u | (c.xer_so & 1u)) << 28;
    };
    src += 16;
    uint32_t limit = get32(m, base + at.limit), more = get32(m, base + at.left), count = get32(m, base + at.count);
    uint32_t written = 0, bits = 0, pieces = 0;
    for (;;) {
        if (pieces == 0) {
            if (src > limit && more != 0) {
                put32(m, base + at.count, count);
                c.r[0] = more, c.r[3] = src, c.r[4] = 0, c.r[29] = to, c.r[30] = written, c.r[31] = end;
                c.cr = (c.cr & 0x0FFFFFFFu) | (4u | (c.xer_so & 1u)) << 28;
                c.lr = at.refill_return;
                refill(c);
                src = c.r[3];
                if (src == 0) {
                    leave(0xFFFFFFFFu);
                    return true;
                }
                limit = get32(m, base + at.limit), more = get32(m, base + at.left), count = get32(m, base + at.count);
            }
            bits = read8(m, src++), pieces = 8;
        }
        // The bytes as they are, up to the next 0 bit
        if (bits & 0x80u) {
            const uint32_t n = std::min({static_cast<uint32_t>(std::countl_one(bits << 24)), pieces, end - to});
            uint8_t* const d = m.base + to;
            if (n == 8 && to - src >= 8 && cached(src, 8)) native::move<8>(d, m.base + src);
            else
                for (uint32_t k = 0; k < n; ++k) d[k] = static_cast<uint8_t>(read8(m, src + k));
            src += n, to += n, written += n, count += n;
            bits <<= n, pieces -= n;
            c.r[5] = count, c.r[6] = 0;
            if (to == end) {
                c.r[5] = d[n - 1], --count;
                break;
            }
            continue;
        }
        const uint32_t b0 = read8(m, src), distance = ((b0 & 15u) << 8 | read8(m, src + 1)) + 1;
        src += 2;
        const uint32_t length = b0 >> 4 ? (b0 >> 4) + 2 : read8(m, src++) + 18u;
        const uint32_t n = std::min(length, end - to), from = to - distance;
        native::repeat(m.base + to, distance, n);
        to += n, written += n, count += n;
        bits <<= 1, --pieces;
        c.xer_ca = 0;
        c.r[5] = 0, c.r[6] = count, c.r[7] = b0, c.r[8] = 0, c.r[9] = from + n;
        if (to == end) {
            // (the last byte isn't counted, nor stepped past)
            c.r[5] = length - (n - 1), c.r[6] = m.base[to - 1], c.r[9] = from + n - 1;
            --count;
            break;
        }
    }
    put32(m, base + at.count, count);
    const uint32_t result = get32(m, base + at.result);
    put32(m, result, written);
    c.r[4] = result;
    leave(0);
    return true;
}

}  // namespace qilin::rt
