// The DSP core and the microcode lifter, without game data.
//
// 1. dsp_core.hpp's arithmetic on values worked out by hand from the DSP's
//    documented rules: flags, the 40-bit modes, the multiplier, the address
//    registers' wrapping, the raw port.
// 2. The native routines (dsp_fast.cpp) against plain ones.
// 3. A program written for this test (dsp_synth.txt), lifted by qilin-dsp at
//    build time and run here with this file as the CPU: mails with and
//    without the interrupt, DMA both ways, block and single loops, a filter
//    by MADD with extended loads, saturating stores, a ring, the accelerator,
//    a computed jump, an interrupt handler, the idle detection and HALT. What
//    it must leave in memory is computed here in plain C++.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "dsp_compare.hpp"
#include "dsp_core.hpp"
#include "dsp_simd_ops.hpp"

namespace {

using mkdd::dsp::Core;

int g_failed = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failed;                                                          \
        }                                                                        \
    } while (0)
#define CHECK_EQ(a, b)                                                                                         \
    do {                                                                                                       \
        const long long a_ = static_cast<long long>(a), b_ = static_cast<long long>(b);                        \
        if (a_ != b_) {                                                                                        \
            std::printf("FAILED %s:%d: %s = %llX, expected %llX\n", __FILE__, __LINE__, #a, a_, b_);           \
            ++g_failed;                                                                                        \
        }                                                                                                      \
    } while (0)

void arithmetic() {
    using namespace mkdd::dsp;
    uint16_t sr = 0;
    const int64_t max40 = (int64_t(1) << 39) - 1, min40 = -(int64_t(1) << 39);
    // Add: carry when the unsigned 40-bit sum wraps, overflow when the signed one does.
    CHECK_EQ(add(sr, 1, 2), 3);
    CHECK_EQ(sr & 0x3F, kTB);
    CHECK_EQ(add(sr, -1, 1), 0);
    CHECK_EQ(sr & 0x3F, kC | kZ | kTB);
    CHECK_EQ(add(sr, max40, 1), min40);
    CHECK_EQ(sr & 0xBF, kO | kOS | kS | kAS | kTB);
    add(sr, 1, 1);
    CHECK_EQ(sr & 0xBF, kOS | kTB);  // the sticky overflow stays
    CHECK_EQ(add(max40, 1), min40);  // the forms without flags give the same values
    sr = 0;
    // Subtract and compare: carry is "no borrow".
    CHECK_EQ(sub(sr, 5, 5), 0);
    CHECK_EQ(sr & 0x3F, kC | kZ | kTB);
    CHECK_EQ(sub(sr, 3, 5), -2);
    CHECK_EQ(sr & 0x3F, kS | kTB);
    CHECK_EQ(sub(sr, min40, 1), max40);
    CHECK_EQ(sr & 0x3F, kC | kO | kAS | kTB);
    CHECK_EQ(sub(min40, 1), max40);
    sr = 0;
    CHECK_EQ(neg(sr, 0), 0);
    CHECK_EQ(sr & 0x3F, kC | kZ | kTB);
    CHECK_EQ(neg(sr, min40), min40);
    CHECK(sr & kO);
    sr = 0;
    // "Top two bits equal" and "above 32 bits" of a result.
    flags64(sr, 0x40000000);
    CHECK_EQ(sr & 0x3F, 0);
    flags64(sr, 0x100000000ll);
    CHECK_EQ(sr & 0x3F, kAS | kTB);
    flags16(sr, 0x4000, false);
    CHECK_EQ(sr & 0x3F, 0);
    flags16(sr, 0xC000, true);
    CHECK_EQ(sr & 0x3F, kS | kAS | kTB);
    // Shifts on the 40 bits.
    CHECK_EQ(lsr(sr, -1, 4), 0x0FFFFFFFFFll);
    CHECK_EQ(lsr(-1, 4), 0x0FFFFFFFFFll);
    CHECK_EQ(asr(sr, -256, 4), -16);
    CHECK_EQ(lsl(sr, max40, 1), -2);
    CHECK_EQ(lsl(max40, 1), -2);
    CHECK_EQ(lsrn(sr, 0x100, 0x7C), 0x10);  // bit 6: right by 64 - 60
    CHECK_EQ(lsrn(sr, 0x100, 0x04), 0x1000);
    CHECK_EQ(asrn(sr, -0x100, 0x7C), -0x10);
    CHECK_EQ(asrn(-0x100, 0x7C), -0x10);
    CHECK_EQ(lsrn(sr, 0x100, 0x40), 0x100);
    // LSRN and ASRN (ac0 by ac1.m) have the opposite sense: a plain count is a right shift.
    CHECK_EQ(lsrn_ac(sr, 0x100, 0x04), 0x10);
    CHECK_EQ(lsrn_ac(0x100, 0x7C), 0x1000);
    CHECK_EQ(lsrn_ac(-1, 0x01), 0x7FFFFFFFFFll);
    CHECK_EQ(asrn_ac(sr, -0x100, 0x04), -0x10);
    CHECK_EQ(asrn_ac(-0x100, 0x7C), -0x1000);
    CHECK_EQ(lsrn_ac(0x100, 0x00), 0x100);

    // Accumulator parts and the two modes.
    int64_t a = set_ach(0, 0x12FF);
    CHECK_EQ(a, -(int64_t(1) << 32));
    CHECK_EQ(ach(a), 0xFFFF);
    a = set_acm(0, a, 0x8000);  // 16-bit mode: only the middle
    CHECK_EQ(acm(a), 0x8000);
    CHECK_EQ(ach(a), 0xFFFF);
    a = set_acl(a, 0x1234);
    CHECK_EQ(acl(a), 0x1234);
    a = set_acm(kSXM, a, 0x7000);  // 40-bit mode: the whole accumulator
    CHECK_EQ(a, 0x70000000);
    CHECK_EQ(set_acm(kSXM, a, 0x8000), -0x80000000ll);
    CHECK_EQ(acm_sat(kSXM, 0x180000000ll), 0x7FFF);
    CHECK_EQ(acm_sat(kSXM, -0x180000000ll), 0x8000);
    CHECK_EQ(acm_sat(0, 0x180001234ll), 0x8000);  // (16-bit mode: the plain middle word)
    CHECK_EQ(acm_sat(kSXM, 0x1ABCD1234ll), 0x7FFF);
    CHECK_EQ(acm_sat(0, 0x1ABCD1234ll), 0xABCD);
    CHECK_EQ(acm_sat(kSXM, 0x12341234ll), 0x1234);
    sr = 0;
    a = logic(sr, 0x1ABCD1234ll, 0);
    CHECK_EQ(a, 0x100001234ll);
    CHECK_EQ(sr & 0x3F, kZ | kAS | kTB);  // zero is the middle word's; "above" the whole's
    CHECK_EQ(ax(0xFFFF, 0x0001), -0xFFFF);

    // The multiplier: doubled unless AM; unsigned operands only with SU and the mode that allows them.
    CHECK_EQ(mul(0, 0x4000, 0x4000), 0x20000000);
    CHECK_EQ(mul(kAM, 0x4000, 0x4000), 0x10000000);
    CHECK_EQ(mul(kAM, 0xFFFF, 2), -2);
    CHECK_EQ(mul(kAM, 0xFFFF, 0xFFFF, 1), 1);
    CHECK_EQ(mul(kAM | kSU, 0xFFFF, 0xFFFF, 1), 0xFFFE0001ll);
    CHECK_EQ(mul(kAM | kSU, 0xFFFF, 2, 2), 0x1FFFE);
    CHECK_EQ(mul(kAM | kSU, 0xFFFF, 0xFFFF, 2), -0xFFFF);
    CHECK_EQ(mul(kAM | kSU, 0xFFFF, 2, 0), -2);
    CHECK_EQ(sx40((int64_t(1) << 39) + 5), min40 + 5);
    // Rounding the low word away, to even.
    CHECK_EQ(round_low(0x00018000), 0x00020000);
    CHECK_EQ(round_low(0x00028000), 0x00020000);
    CHECK_EQ(round_low(0x00028001), 0x00030000);

    // Address registers. With wr = 2^k - 1 the low k bits wrap in place.
    for (unsigned k = 1; k <= 8; ++k) {
        const uint16_t w = static_cast<uint16_t>((1u << k) - 1);
        for (uint16_t base : {uint16_t(0x0400), uint16_t(0x0F00)}) {
            for (unsigned low = 0; low <= w; ++low) {
                const uint16_t at = static_cast<uint16_t>(base | low);
                CHECK_EQ(ar_inc(at, w), base | ((low + 1) & w));
                CHECK_EQ(ar_dec(at, w), base | ((low - 1) & w));
                for (int step : {1, 2, 3, -1, -2}) {
                    if (static_cast<unsigned>(step < 0 ? -step : step) > w) continue;
                    CHECK_EQ(ar_add(at, w, static_cast<uint16_t>(step)), base | ((low + static_cast<unsigned>(step)) & w));
                    CHECK_EQ(ar_sub(at, w, static_cast<uint16_t>(step)), base | ((low - static_cast<unsigned>(step)) & w));
                }
            }
        }
    }
    CHECK_EQ(ar_inc(0xFFFF, 0xFFFF), 0);
    CHECK_EQ(ar_add(0xFFFF, 0xFFFF, 0x8000), 0x7FFF);
    CHECK_EQ(ar_dec(0, 0xFFFF), 0xFFFF);

    // Stacks and the block loop's bookkeeping.
    Core c;
    c.loop_begin(0x0123, 0x0130, 2);
    CHECK(c.loop_hit(0x0130) && !c.loop_hit(0x0131));
    CHECK(c.loop_again() && c.loop_start() == 0x0123);
    CHECK(!c.loop_again() && c.sp[0] == 0 && c.sp[2] == 0 && c.sp[3] == 0);

    // The raw port: bytes, words and nibbles of ARAM; the second of two loads on one page.
    std::vector<uint8_t> aram(mkdd::dsp::kAramSize);
    c.aram = aram.data();
    aram[0x10] = 0x12, aram[0x11] = 0x34, aram[0x12] = 0xAB;
    c.acc_end = 0xFFFFFFFFu;
    c.ifx[0xD1] = 0x0A;
    c.acc_current = 0x08;
    CHECK_EQ(c.hw_read(0xFFD3), 0x1234);
    CHECK_EQ(c.acc_current, 9);
    c.ifx[0xD1] = 0x05;
    c.acc_current = 0x12;
    CHECK_EQ(c.hw_read(0xFFD3), 0xAB);
    c.ifx[0xD1] = 0x00;
    c.acc_current = 0x25;
    CHECK_EQ(c.hw_read(0xFFD3), 0xB);
    c.ifx[0xD1] = 0x0A;
    c.hw_write(0xFFD8, 0), c.hw_write(0xFFD9, 0x0040);
    c.hw_write(0xFFD3, 0xABCD);
    CHECK(aram[0x80] == 0 && aram[0x81] == 0 && c.acc_current == 0x0040 && c.aram_writes == 0);
    c.hw_write(0xFFD8, 0x8000), c.hw_write(0xFFD9, 0x0040);
    c.hw_write(0xFFD3, 0xBEEF);
    CHECK(aram[0x80] == 0xBE && aram[0x81] == 0xEF);
    c.hw_write(0xFFD1, 0x0005);  // byte reads still allow word writes
    c.hw_write(0xFFD3, 0xCDEF);
    CHECK(aram[0x82] == 0xCD && aram[0x83] == 0xEF && c.acc_current == 0x80000042u);
    c.hw_write(0xFFD1, 0x000A);
    aram[aram.size() - 2] = 0x89, aram.back() = 0xAB;
    c.acc_current = uint32_t(aram.size() / 2 - 1);
    CHECK_EQ(c.hw_read(0xFFD3), 0x89AB);  // the last word in ARAM
    c.acc_current |= 0x80000000u;       // enable writes through the raw port
    c.hw_write(0xFFD3, 0xCDEF);          // the mirrored address at the start
    CHECK(aram[0] == 0xCD && aram[1] == 0xEF);
    c.acc_end = 0x00001000u;  // an end as the microcode sets one: the write-enable bit isn't past it
    c.acc_current = 0x80000100u;
    c.hw_write(0xFFD3, 0x5A5A);
    CHECK(aram[0x200] == 0x5A && aram[0x201] == 0x5A && c.acc_current == 0x80000101u);

    c.dram[0x0100] = 1, c.dram[0x0120] = 2, c.dram[0x0500] = 3;
    CHECK_EQ(c.rd_second(0x0100, 0x0120), 1);
    CHECK_EQ(c.rd_second(0x0100, 0x0500), 3);
    CHECK_EQ(mkdd::dsp::ector_hash(reinterpret_cast<const uint8_t*>("\x01\x02"), 2), 0x50);
}

// round_low at the half way points: to the even multiple, below zero too.
void rounding() {
    using mkdd::dsp::round_low;
    constexpr int64_t k = 0x10000;
    for (int64_t whole = -6; whole <= 6; ++whole) {
        const int64_t even = whole % 2 == 0 ? whole : whole + 1;  // of whole and whole + 1
        CHECK_EQ(round_low(whole * k), whole * k);
        CHECK_EQ(round_low(whole * k + 0x7FFF), whole * k);
        CHECK_EQ(round_low(whole * k + 0x8000), even * k);
        CHECK_EQ(round_low(whole * k + 0x8001), (whole + 1) * k);
    }
    CHECK_EQ(round_low((int64_t{1} << 39) - 1), int64_t{1} << 39);  // (40 bits are kept elsewhere)
}

// The address registers against their rule: a ring of w + 1 words that ends just under a multiple of the
// smallest power of two not under w + 1.
void address_rings() {
    using namespace mkdd::dsp;
    std::vector<uint32_t> wraps = {2, 4, 5, 6, 0x27, 0x9F, 0x140, 0x1234, 0x7FFE, 0x8000, 0xFFFE};
    for (uint32_t size = 1; size <= 0x10000; size *= 2) wraps.push_back(size - 1);
    const auto u16 = [](int64_t v) { return static_cast<uint16_t>(v); };
    for (const uint32_t w : wraps) {
        const int failed_before = g_failed;
        const uint32_t size = w + 1;
        uint32_t block = 1;
        while (block < size) block *= 2;

        // Every index, from a few places: one word at a time round the ring, both ways.
        const uint32_t under = block - size;  // the words of the block before the ring
        const uint32_t last_block = 0x10000 - block, middle_block = 0x8000 / block * block;
        for (const uint32_t start : {under, middle_block + under + w / 2, last_block + under + w}) {
            const uint32_t first = start / block * block + under, last = first + w;
            uint32_t ahead = start, behind = start;
            for (int32_t n = 0; n <= 0x8000 && g_failed == failed_before; ++n) {
                if (n < 0x8000) {
                    CHECK_EQ(ar_add(start, w, u16(n)), ahead);
                    CHECK_EQ(ar_sub(start, w, u16(n)), behind);
                }
                CHECK_EQ(ar_add(start, w, u16(-n)), behind);
                CHECK_EQ(ar_sub(start, w, u16(-n)), ahead);
                ahead = ahead == last ? first : ahead + 1;
                behind = behind == first ? last : behind - 1;
            }
        }

        // Addresses throughout, by the remainder.
        for (uint32_t at = 0; at <= 0xFFFF && g_failed == failed_before; at += 17) {
            const int64_t offset = int64_t{at % block} - under, first = at - offset;
            const auto moved = [&](int64_t step) { return first + ((offset + step) % size + size) % size; };
            // Under the ring the rule says nothing: the result stays in the block.
            const bool inside = offset >= 0;
            if (inside) {
                CHECK_EQ(ar_inc(at, w), moved(1));
                CHECK_EQ(ar_dec(at, w), moved(-1));
            } else {
                CHECK_EQ(ar_inc(at, w) / block, at / block);
                CHECK_EQ(ar_dec(at, w) / block, at / block);
            }
            for (const int step : {0, 1, -1, 2, -3, 0x7F, -0x140, 0x7FFF, -0x7FFF, -0x8000}) {
                if (inside) {
                    CHECK_EQ(ar_add(at, w, u16(step)), moved(step));
                    CHECK_EQ(ar_sub(at, w, u16(step)), moved(-int64_t{step}));
                } else {
                    CHECK_EQ(ar_add(at, w, u16(step)) / block, at / block);
                    CHECK_EQ(ar_sub(at, w, u16(step)) / block, at / block);
                }
            }
        }
        if (g_failed != failed_before) {
            std::printf("address_rings: failed with w = %X\n", static_cast<unsigned>(w));
            return;
        }
    }

    // By hand. 128 words at 0x1F80, one word, all of memory.
    CHECK_EQ(ar_inc(0x1FFF, 0x7F), 0x1F80);
    CHECK_EQ(ar_dec(0x1F80, 0x7F), 0x1FFF);
    CHECK_EQ(ar_add(0x1FFF, 0x7F, 2), 0x1F81);
    CHECK_EQ(ar_sub(0x1F81, 0x7F, 2), 0x1FFF);
    CHECK_EQ(ar_inc(0x1234, 0), 0x1234);
    CHECK_EQ(ar_sub(0x1234, 0xFFFF, 0x8000), 0x9234);
    // The Wii's sound microcode: five words at 0x0D03 (the one step known is the first line's).
    CHECK_EQ(ar_inc(0x0D07, 4), 0x0D03);
    for (uint16_t at = 0x0D03; at < 0x0D07; ++at) {
        CHECK_EQ(ar_inc(at, 4), at + 1);
        CHECK_EQ(ar_dec(at + 1u, 4), at);
    }
    CHECK_EQ(ar_dec(0x0D03, 4), 0x0D07);
    CHECK_EQ(ar_add(0x0D06, 4, 3), 0x0D04);
    CHECK_EQ(ar_add(0x0D04, 4, 0xFFFD), 0x0D06);
    CHECK_EQ(ar_sub(0x0D04, 4, 3), 0x0D06);
    CHECK_EQ(ar_sub(0x0D06, 4, 0xFFFD), 0x0D04);
    CHECK_EQ(ar_add(0x0D05, 4, 5), 0x0D05);
    CHECK_EQ(ar_add(0x0D05, 4, 12), 0x0D07);
    // Forty words at 0x0458, where 0x8000 steps are 819 rounds and 8 words.
    CHECK_EQ(ar_add(0x0458, 0x27, 40), 0x0458);
    CHECK_EQ(ar_sub(0x0458, 0x27, 0x8000), 0x0460);
    CHECK_EQ(ar_add(0x0458, 0x27, 0x8000), 0x0478);
    // Forty-eight, up to a multiple of 64. Mario Kart: Double Dash!!'s microcode has its queue of 48 at
    // 0x0280: by this rule it goes through 0x02BF once and then round 0x0290 to 0x02BF, the writer and
    // the reader alike. (Whether the console does so is not known.)
    CHECK_EQ(ar_inc(0x02BF, 0x2F), 0x0290);
    CHECK_EQ(ar_dec(0x0290, 0x2F), 0x02BF);
    uint16_t at = 0x0280;
    for (unsigned i = 0; i < 64; ++i, at = ar_inc(at, 0x2F)) CHECK_EQ(at, 0x0280 + i);
    CHECK_EQ(at, 0x0290);
    for (unsigned i = 0; i < 48; ++i) at = ar_inc(at, 0x2F);
    CHECK_EQ(at, 0x0290);
}

void dma_registers() {
    Core c;
    uint8_t mem[] = {0x12, 0x34, 0xAB, 0xCD};
    c.user = mem;
    c.memory = [](void* user, uint32_t address, uint32_t) {
        return static_cast<uint8_t*>(user) + address;
    };
    c.hw_write(0xFFCD, 0x0200);
    c.hw_write(0xFFEF, 1);
    c.hw_write(0xFFCB, sizeof mem);
    CHECK(c.dram[0x200] == 0 && c.dram[0x201] == 0 && c.dma_bytes == 0);
    CHECK_EQ(c.hw_read(0xFFCB), 0);
    c.hw_write(0xFFEF, 0);
    CHECK(c.dram[0x200] == 0 && c.dma_bytes == 0);
    c.hw_write(0xFFCB, sizeof mem);
    CHECK(c.dram[0x200] == 0x1234 && c.dram[0x201] == 0xABCD && c.dma_bytes == sizeof mem);
    CHECK_EQ(c.hw_read(0xFFCB), 0);
    CHECK_EQ(c.hw_read(0xFFC9) & 4, 0);
}

// ---- the native routines ----
//
// Each against the same sum written plainly, one sample at a time with the core's own arithmetic, on
// random memory with the extremes sprinkled in. (mkdd_dsp_check --compare holds them against the
// game's lifted microcode; this needs no game and so runs on every machine's vector unit.)

struct Random {
    uint32_t state;
    uint32_t next() { return state = state * 1664525u + 1013904223u, state >> 8; }
    uint16_t word() {
        static constexpr uint16_t extremes[] = {0x8000, 0x7FFF, 0, 1, 0xFFFF, 0x8001, 0x4000, 0xC000};
        const uint32_t r = next();
        return (r & 7) == 0 ? extremes[(r >> 3) & 7] : static_cast<uint16_t>(r >> 3);
    }
};

void natives() {
    using namespace mkdd::dsp;
    const auto s16 = [](uint16_t v) { return int32_t{static_cast<int16_t>(v)}; };
    const auto sat = [](int64_t v) { return static_cast<uint16_t>(v > 0x7FFF ? 0x7FFF : v < -0x8000 ? -0x8000 : v); };
    // Twice a product or a sum of them, rounded: the middle word, and the whole above it.
    const auto rounded = [](int64_t sum) { return round_low(2 * sum) >> 16; };
    static Core a, b;
    Random random{12345};
    std::vector<uint8_t> aram(kAramSize);
    for (uint8_t& v : aram) v = static_cast<uint8_t>(random.next());
    a.aram = b.aram = aram.data();
    a.acc_end = b.acc_end = 0x0FFFFFFF;
    const auto same = [&](const char* what, unsigned round) {
        for (unsigned i = 0; i < 0x1000; ++i)
            if (a.dram[i] != b.dram[i]) {
                std::printf("FAILED natives: %s, round %u: %04X is %04X, expected %04X\n", what, round, i, a.dram[i], b.dram[i]);
                ++g_failed;
                return;
            }
    };
    for (unsigned round = 0; round < 200; ++round) {
        for (unsigned i = 0; i < 0x1000; ++i) a.dram[i] = b.dram[i] = random.word();
        uint16_t* const d = b.dram;

        const uint16_t from = static_cast<uint16_t>(0x500 + random.next() % 32), bus = static_cast<uint16_t>(0xC00 + random.next() % 256);
        int64_t volume = int64_t{s16(random.word())} * 65536;
        const int64_t step = int64_t{s16(random.word())} * 2048, start = volume;
        CHECK(fast::mix_ramp(a, from, bus, volume, step));
        for (unsigned i = 0; i < 80; ++i) {
            const int64_t v = start + step * (i > 64 ? 32 : i ? (i - 1) / 2 : 0);
            d[bus + i] = sat(s16(d[bus + i]) + ((int64_t{s16(d[from + i])} * s16(static_cast<uint16_t>(v >> 16))) >> 16));
        }
        CHECK_EQ(volume, sx40(start + 32 * step));
        same("mix_ramp", round);

        const uint16_t gain = round % 8 == 0 ? uint16_t{0x8000} : round % 8 == 1 ? uint16_t{0x7FFF} : random.word();
        if (round % 4 == 0)
            for (unsigned i = 0; i < 16; ++i) a.dram[0x700 + 5 * i] = d[0x700 + 5 * i] = i % 2 ? 0x8000 : 0x4000;  // (halves among them)
        CHECK(fast::mix_gain(a, 0x700, bus, gain, 80));
        for (unsigned i = 0; i < 80; ++i) d[bus + i] = static_cast<uint16_t>(d[bus + i] + rounded(int64_t{s16(d[0x700 + i])} * s16(gain)));
        same("mix_gain", round);
        CHECK(fast::copy_gain(a, 0x700, bus, gain, 80));
        for (unsigned i = 0; i < 80; ++i) d[bus + i] = static_cast<uint16_t>(rounded(int64_t{s16(d[0x700 + i])} * s16(gain)));
        same("copy_gain", round);

        const uint16_t level = round % 4 == 0 ? uint16_t{0x1000} : random.word();
        CHECK(fast::master_level(a, 0xE00, level));
        for (unsigned i = 0; i < 80; ++i) d[0xE00 + i] = sat((int64_t{s16(d[0xE00 + i])} * level) >> 12);
        same("master_level", round);

        // (Taps as an effect line's are: no eight of them add up to more than 32 bits.)
        for (unsigned k = 0; k < 8; ++k) a.dram[0x398 + k] = d[0x398 + k] = static_cast<uint16_t>(s16(d[0x398 + k]) / 8);
        CHECK(fast::filter8(a, 0x398, 0xDC0));
        for (unsigned k = 0; k < 8; ++k) d[0x3E8 + k] = d[0x398 + k];
        for (unsigned i = 0; i < 80; ++i) {
            int64_t sum = 0;
            for (unsigned k = 0; k < 8; ++k) sum += int64_t{s16(d[0xDC0 + i + k])} * s16(d[0x398 + k]);
            d[0xDC0 + i] = static_cast<uint16_t>(rounded(sum));
        }
        same("filter8", round);

        uint16_t ring = static_cast<uint16_t>(0xA60 + random.next() % 160), fraction = random.word();
        const uint32_t rate = 0xFE00 + random.next() % 0x400;
        uint32_t place = (uint32_t{ring} << 16) | fraction;
        CHECK(fast::waver(a, ring, 0xA00, rate, fraction));
        for (unsigned i = 0; i < 80; ++i) {
            d[0xA00 + i] = d[place >> 16];
            place += rate;
            if (place >= 0xB000000u) place -= 160u << 16;
        }
        CHECK_EQ((uint32_t{ring} << 16) | fraction, place);
        same("waver", round);

        // The resampler: the filter's taps add up to about 1, a few phases anything.
        for (unsigned i = 0; i < 0x100; ++i) a.dram[i] = d[i] = static_cast<uint16_t>(s16(d[i]) / (round % 2 ? 1 : 4));
        const uint32_t pitch = round % 8 == 0 ? 0x4000 + random.next() % 0x4000 : random.next() % 0x4000;
        a.dram[0x402] = d[0x402] = static_cast<uint16_t>(pitch);
        a.dram[0x430] = d[0x430] = static_cast<uint16_t>(random.next() & 0xFFF);
        fast::resample(a);
        for (unsigned k = 0; k < 4; ++k) d[0x57C + k] = d[0x43C + k];
        uint32_t position = d[0x430];
        for (unsigned i = 0; i < 80; ++i, position += pitch) {
            const uint16_t* const in = d + 0x57C + (position >> 12);
            if (pitch < 0x4000) {
                const uint16_t* const taps = d + 4 * ((position >> 6) & 63);
                int64_t sum = 0;
                for (unsigned k = 0; k < 4; ++k) sum += int64_t{s16(in[k])} * s16(taps[k]);
                d[0x520 + i] = sat(rounded(sum)), d[0x433] = static_cast<uint16_t>(rounded(sum));
            } else {
                d[0x520 + i] = d[0x433] = in[0];
            }
        }
        d[0x430] = static_cast<uint16_t>(position & 0xFFF);
        for (unsigned k = 0; k < 4; ++k) d[0x43C + k] = d[0x57C + (position >> 12) + k];
        same("resample", round);

        // ADPCM: the predictor's sum in 40 bits, its middle word and its saturated value kept apart.
        const unsigned bytes = round % 2 ? 9 : 5, frames = 1 + random.next() % 6;
        uint32_t address = random.next() % (kAramSize - 100);
        for (unsigned i = 0; i < 32; ++i)
            if (round % 3) a.dram[0x300 + i] = d[0x300 + i] = static_cast<uint16_t>(s16(d[0x300 + i]) / 4);
        a.dram[0x480] = d[0x480] = static_cast<uint16_t>(bytes);
        a.dram[0x438] = d[0x438] = static_cast<uint16_t>(address >> 16), a.dram[0x439] = d[0x439] = static_cast<uint16_t>(address);
        CHECK(fast::adpcm(a, 0x580, static_cast<uint16_t>(frames)));
        int32_t second = s16(d[0x466]), last = s16(d[0x467]);
        for (unsigned f = 0; f < frames; ++f, address += bytes) {
            const uint8_t* const in = aram.data() + address;
            const unsigned set = in[0] & 15, shift = in[0] >> 4;
            int32_t middle = last;  // (a frame starts from the history as it was stored, saturated)
            for (unsigned i = 0; i < 16; ++i) {
                const unsigned code = bytes == 9 ? (in[1 + i / 2] >> (i % 2 ? 0 : 4)) & 15 : ((in[1 + i / 4] >> (6 - 2 * (i % 4))) & 3) << 2;
                const int32_t value = static_cast<int32_t>(code ^ 8) - 8;
                const int64_t sum = value * (int64_t{1} << (11 + shift)) + int64_t{s16(d[0x300 + 2 * set])} * middle + int64_t{s16(d[0x301 + 2 * set])} * second;
                second = last, middle = s16(static_cast<uint16_t>(sum >> 11));
                d[0x580 + 16 * f + i] = sat(sum >> 11), last = s16(d[0x580 + 16 * f + i]);
            }
        }
        d[0x466] = static_cast<uint16_t>(second), d[0x467] = static_cast<uint16_t>(last);
        d[0x438] = static_cast<uint16_t>(address >> 16), d[0x439] = static_cast<uint16_t>(address);
        CHECK_EQ(a.acc_current, address);
        same("adpcm", round);
        if (g_failed) return;
    }
    // What they leave to the lifted code: places that overlap or reach past data memory; nothing is touched.
    int64_t volume = 0x10000;
    CHECK(!fast::mix_ramp(a, 0x520, 0xFF0, volume, 0) && volume == 0x10000);
    CHECK(!fast::mix_gain(a, 0xC00, 0xC20, 1, 80));
    CHECK(!fast::copy_words(a, 0x500, 0x510, 32));
    same("refusals", 0);
}

// ---- the lifted program ----

std::vector<uint8_t> g_mem(0x1000), g_aram(mkdd::dsp::kAramSize);
int g_irqs = 0;

void program() {
    CHECK_EQ(mkdd::dsp::g_program_count, 1);
    Core c;
    c.aram = g_aram.data();
    c.memory = [](void*, uint32_t address, uint32_t bytes) -> uint8_t* {
        const uint32_t a = address & 0x0FFFFFFFu;
        if (a + bytes > g_mem.size()) std::printf("FAILED: a DMA outside the test's memory (%08X)\n", address), std::exit(1);
        return g_mem.data() + a;
    };
    c.irq = [](void*) { ++g_irqs; };
    c.boot(mkdd::dsp::g_programs, 0);
    c.halted = false;

    constexpr unsigned n = 20;
    int16_t x[n];
    for (unsigned i = 0; i < n; ++i) x[i] = static_cast<int16_t>(i * 3301 - 31000 + (i % 3) * 700);
    constexpr uint32_t at = 0x100;
    for (unsigned i = 0; i < n; ++i) g_mem[at + 2 * i] = static_cast<uint8_t>(x[i] >> 8), g_mem[at + 2 * i + 1] = static_cast<uint8_t>(x[i]);

    auto take_mail = [&] {
        const uint32_t m = c.dsp_mail;
        c.dsp_mail &= 0x7FFFFFFFu;
        c.run();
        return m;
    };
    auto send = [&](uint32_t m) {
        c.cpu_mail = m | 0x80000000u;
        c.run();
    };

    c.run();
    CHECK(c.waiting && !c.halted);
    CHECK_EQ(g_irqs, 1);
    CHECK_EQ(c.dsp_mail, 0x88880001u);
    c.run();  // nothing has changed: it must still be waiting, at once
    CHECK(c.waiting);
    CHECK_EQ(take_mail(), 0x88880001u);
    send(n);
    CHECK_EQ(c.cpu_mail, n);  // taken
    send(0x80000000u | at);
    // It has done all its sums and waits for its second mail to be read.
    CHECK_EQ(g_irqs, 2);
    CHECK_EQ(take_mail(), 0x88880002u);
    CHECK(c.waiting);

    int16_t out[n] = {};
    for (unsigned i = 0; i + 2 < n; ++i) {
        const int64_t p = int64_t(0x4000) * x[i] + int64_t(0x2000) * x[i + 1] - int64_t(0x2000) * x[i + 2];
        out[i] = static_cast<int16_t>(p >> 16);
        CHECK_EQ(c.dram[0x200 + i], static_cast<uint16_t>(out[i]));
    }
    for (unsigned i = 0; i < 8; ++i) {
        const int64_t v = mkdd::dsp::sx40((int64_t(x[i]) * 0x7FFF) << 3);
        const uint16_t expect = v != static_cast<int32_t>(v) ? (v > 0 ? 0x7FFF : 0x8000) : static_cast<uint16_t>(v >> 16);
        CHECK_EQ(c.dram[0x280 + i], expect);
    }
    for (unsigned i = 0; i < 4; ++i) CHECK_EQ(c.dram[0x40 + i], 0x0A08 + i);
    CHECK_EQ(c.dram[0x44], 0);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK_EQ((g_aram[0x200 + 2 * i] << 8) | g_aram[0x201 + 2 * i], static_cast<uint16_t>(out[i]));
        CHECK_EQ((g_mem[at + 0x40 + 2 * i] << 8) | g_mem[at + 0x41 + 2 * i], static_cast<uint16_t>(out[i]));
    }
    for (unsigned i = 0; i < 4; ++i) CHECK_EQ(c.dram[0x300 + i], static_cast<uint16_t>(out[2 + i]));
    CHECK_EQ(c.dram[0x310], static_cast<uint16_t>(out[0] >= out[1] ? out[0] : out[1]));
    CHECK_EQ(c.dram[0x311], 0xF842);
    CHECK_EQ(c.dram[0x312], 0x1124);
    CHECK_EQ(c.dram[0x313], 0xFFF8);
    CHECK_EQ(c.dram[0x314], 0x4211);
    CHECK_EQ(c.dram[0x315], 0x0FFF);

    // An interrupt with an even mail: answered, and it waits again. Then an odd one: answered, halt.
    c.cpu_mail = 0x80000004u;
    c.ext_int = true;
    c.run();
    CHECK_EQ(g_irqs, 3);
    CHECK_EQ(take_mail(), 0x88880E0Eu);
    CHECK(c.waiting && !c.halted && !c.ext_int);
    c.cpu_mail = 0x80000007u;
    c.ext_int = true;
    c.run();
    CHECK_EQ(take_mail(), 0x88880D0Du);
    CHECK(c.halted);
    CHECK_EQ(c.sp[0], 0);
    CHECK_EQ(c.sp[1], 0);
}

// ---- this processor's instructions against plain C++ ----

}  // namespace
// (dsp_fast_plain.cpp)
std::vector<uint16_t> plain_simd_results();
namespace mkdd::dsp::fast_plain {
fast::Voices voices(Core& s);
bool begin_subframe(Core& s);
bool end_subframe(Core& s);
bool waver(Core& s, uint16_t& ring, uint16_t to, uint32_t step, uint16_t& fraction);
bool copy_words(Core& s, uint16_t from, uint16_t to, uint32_t words);
bool filter8(Core& s, uint16_t taps, uint16_t at);
}  // namespace mkdd::dsp::fast_plain
namespace {

// Each operation, then whole sub-frames of random channels: every voice's source, resampler and mixer,
// the effect lines and the way out, over the same memory twice.
void plain() {
    using namespace mkdd::dsp;
    CHECK(simd_results() == plain_simd_results());

    struct Side {
        Core core;
        std::vector<uint8_t> main = std::vector<uint8_t>(0x90000);  // (an address's low 19 bits, and a block over)
    };
    static Side sides[2];
    Random random{777};
    std::vector<uint8_t> aram(kAramSize);
    for (uint8_t& v : aram) v = static_cast<uint8_t>(random.next());
    for (uint8_t& v : sides[0].main) v = static_cast<uint8_t>(random.next());
    for (Side& s : sides) {
        s.core.aram = aram.data();
        s.core.acc_end = 0x0FFFFFFF;
        s.core.user = &s;
        s.core.memory = [](void* self, uint32_t address, uint32_t) { return static_cast<Side*>(self)->main.data() + (address & 0x7FFFF); };
        s.core.irq = [](void*) {};
    }
    const auto same = [&](const char* what, unsigned round) {
        CHECK_EQ(sides[0].core.pc, sides[1].core.pc);
        for (unsigned i = 0; i < 0x1000; ++i)
            if (sides[0].core.dram[i] != sides[1].core.dram[i]) {
                std::printf("FAILED plain: %s, round %u: %04X is %04X, %04X in plain C++\n", what, round, i, sides[0].core.dram[i], sides[1].core.dram[i]);
                ++g_failed;
                return false;
            }
        if (sides[0].main != sides[1].main) return std::printf("FAILED plain: %s, round %u: main memory\n", what, round), ++g_failed, false;
        return true;
    };
    for (unsigned round = 0; round < 150; ++round) {
        // Loud, then quieter: a random memory saturates everywhere, and hides what doesn't.
        for (unsigned i = 0; i < 0x1000; ++i) sides[0].core.dram[i] = static_cast<uint16_t>(static_cast<int16_t>(random.word()) >> (round % 3 * 3));
        std::copy_n(sides[0].core.dram, 0x1000, sides[1].core.dram);
        sides[1].main = sides[0].main;
        uint16_t ring[2], fraction[2];
        ring[0] = ring[1] = static_cast<uint16_t>(0xA60 + random.next() % 160), fraction[0] = fraction[1] = random.word();
        const uint32_t rate = 0xFE00 + random.next() % 0x400;
        CHECK(fast::waver(sides[0].core, ring[0], 0xA00, rate, fraction[0]) == fast_plain::waver(sides[1].core, ring[1], 0xA00, rate, fraction[1]));
        CHECK(fast::filter8(sides[0].core, 0x398, 0xDC0) == fast_plain::filter8(sides[1].core, 0x398, 0xDC0));
        CHECK(fast::copy_words(sides[0].core, 0x500, 0xB00, 77) == fast_plain::copy_words(sides[1].core, 0x500, 0xB00, 77));
        if (!same("the routines", round)) return;
        // Sixteen channels' blocks, big-endian in main memory (dsp_fast.cpp's own places in data memory).
        const auto word = [&](uint32_t at, uint32_t v) {
            for (Side& side : sides) side.main[at] = static_cast<uint8_t>(v >> 8), side.main[at + 1] = static_cast<uint8_t>(v);
        };
        const auto below = [&](uint32_t n) { return random.next() % n; };
        constexpr uint32_t kBlocks = 0x1000;
        constexpr uint16_t buses[] = {0, 0xD00, 0xD60, 0xDC0, 0xE80, 0xCA0, 0xF40, 0x9A0};
        constexpr uint16_t formats[] = {9, 9, 5, 8, 16};
        for (unsigned v = 0; v < 16; ++v) {
            const uint32_t at = kBlocks + v * 0x180;
            const auto put = [&](uint32_t offset, uint32_t value) { word(at + offset, value); };
            const auto put_pair = [&](uint32_t offset, uint32_t value) { put(offset, value >> 16), put(offset + 2, value); };
            for (unsigned i = 0; i < 0x180; i += 2) put(i, 0);
            const uint16_t format = formats[below(5)];
            const uint32_t length = 1500 + below(4000), delay = below(8);
            put(0x00, 1), put(0x08, 1), put(0x04, below(4) ? below(0x4000) : 0x4000 + below(0x4000)), put(0x0C, below(12) == 0), put(0x0E, delay);
            for (unsigned m = 0; m < 6; ++m)
                put(0x10 + 8 * m, buses[below(8)]), put(0x12 + 8 * m, random.word()), put(0x14 + 8 * m, random.word()), put(0x16 + 8 * m, delay);
            if (v & 1) put(0x50, (below(128) << 8) | below(128)), put(0x52, below(0x8000)), put(0x54, below(0x8000)), put(0x56, below(0x8000)), put(0x58, 1);
            put(0x60, below(0x1000)), put(0x100, format), put(0x102, below(2)), put(0x104, random.word()), put(0x106, random.word());
            put(0x10A, below(10) == 0), put_pair(0x110, below(length - 1300)), put_pair(0x114, length), put_pair(0x118, below(0x400000));
        }
        for (Side& side : sides) {
            uint16_t* const d = side.core.dram;
            d[0x354] = 0, d[0x34E] = 16, d[0x4FC] = 0xFFFF, d[0x380] = 0, d[0x381] = kBlocks;
            d[0x3F0] = round & 1 ? 80 : 0, d[0x3F1] = static_cast<uint16_t>(round), d[0x3F5] = static_cast<uint16_t>(0x7F00 + round), d[0x3F7] = 0x80;
            for (unsigned i = 0; i < 4; ++i) {
                uint16_t* const line = d + 0x3A8 + 16 * i;
                line[0] = static_cast<uint16_t>((round >> i) & 3), line[1] = 9, line[4] = 0xD60, line[6] = round & 1 ? 0x9A0 : 0xD00, d[0x3A4 + i] = 3;
            }
            side.core.sp[0] = side.core.sp[2] = side.core.sp[3] = 1;
            side.core.stack[3][0] = 16;
        }
        const bool begun = fast::begin_subframe(sides[0].core);
        CHECK(begun && fast_plain::begin_subframe(sides[1].core));
        if (!same("begin_subframe", round)) return;
        const fast::Voices played = fast::voices(sides[0].core);
        CHECK(played == fast::Voices::done && played == fast_plain::voices(sides[1].core));
        if (!same("the voices", round)) return;
        CHECK(fast::end_subframe(sides[0].core) && fast_plain::end_subframe(sides[1].core));
        if (!same("end_subframe", round)) return;
    }
}

// ---- the comparison and the recording ----

// The test program run through both: its DMAs, mails and halt recorded and read back, a difference
// made on purpose found, and a recording cut short or damaged read up to there.
void comparison() {
    using namespace mkdd::dsp;
    std::fill(g_mem.begin(), g_mem.end(), uint8_t{0x21});
    static Core c;
    c.aram = g_aram.data();
    c.memory = [](void*, uint32_t address, uint32_t) { return g_mem.data() + (address & 0xFFF); };
    c.irq = [](void*) { ++g_irqs; };
    c.boot(g_programs, 0);
    c.halted = false;
    Recorder recorder;
    Comparison both;
    std::FILE* const file = std::tmpfile();
    if (!file) return std::printf("no temporary file here: the recording isn't tested\n"), void();
    // (Its own handle is closed with the recorder's; the bytes are read before.)
    CHECK(recorder.start(file, 1u << 20));
    both.recorder = &recorder;
    const uint8_t sound[] = {1, 2, 3, 4};
    recorder.aram(0x40, sound, sizeof sound);
    const auto step = [&] { return both.run(c); };
    CHECK_EQ(step().size(), 0);
    c.dsp_mail &= 0x7FFFFFFFu;
    CHECK_EQ(step().size(), 0);
    c.cpu_mail = 0x80000014u;
    CHECK_EQ(step().size(), 0);
    c.cpu_mail = 0x80000100u;
    CHECK_EQ(step().size(), 0);
    CHECK_EQ(both.runs(), 4);
    CHECK(recorder.on());

    std::rewind(file);
    CHECK(read_recording_header(file));
    RecordedEvent e;
    std::string tags;
    long last_run = 0;
    while (read_event(file, e) && e.tag) {
        tags += e.tag;
        if (e.tag == 'B') CHECK_EQ(e.field[0], g_programs[0].hash);
        if (e.tag == 'A') CHECK(e.field[0] == 0x40 && e.data == std::vector<uint8_t>(sound, sound + 4));
        if (e.tag == 'M') CHECK(e.field[0] == 0x100 && e.data == std::vector<uint8_t>(e.data.size(), 0x21));
        if (e.tag == 'R') last_run = std::ftell(file);
    }
    CHECK(tags == "ABRRRMR");
    CHECK(last_run > 0);
    // From inside an event's fields on: said to be damaged, not read as something else.
    std::fseek(file, last_run - 5, SEEK_SET);
    CHECK(!read_event(file, e));

    // An event that says it is longer than what it is for, one that lies outside, one there is none of.
    for (const std::vector<uint8_t>& bad : {std::vector<uint8_t>{'A', 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF}, {'M', 0, 0, 0x80, 1, 4, 0, 0, 0, 1, 2, 3, 4}, {'X', 0, 0}}) {
        std::FILE* const damaged = std::tmpfile();
        if (!damaged) break;
        std::fwrite(bad.data(), 1, bad.size(), damaged);
        std::rewind(damaged);
        CHECK(!read_event(damaged, e));
        std::fclose(damaged);
    }

    // What the native side does otherwise is found and named.
    c.dram[0x200] ^= 1;
    c.dsp_mail &= 0x7FFFFFFFu;
    const std::string what = step();
    CHECK(what.starts_with("data memory at 0200"));
    // Taken over again after a change from outside.
    both.resync();
    CHECK_EQ(step().size(), 0);

    // The limit ends the file between two events.
    CHECK(recorder.start(std::tmpfile(), 30));
    recorder.run(1, 2, false);
    CHECK(recorder.on());
    recorder.run(1, 2, false);
    CHECK(!recorder.on());
    CHECK(!recorder.start(nullptr, 100));
}

}  // namespace

int main() {
    dma_registers();
    arithmetic();
    rounding();
    address_rings();
    natives();
    plain();
    program();
    comparison();
    if (g_failed) {
        std::printf("%d checks failed\n", g_failed);
        return 1;
    }
    std::printf("the DSP core and the lifted test program: all passed\n");
    return 0;
}
