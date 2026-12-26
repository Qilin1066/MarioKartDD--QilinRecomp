// The hot loops of the game's sound microcode, native.
//
// The microcode (docs/audio.md) is lifted whole, one statement an instruction,
// and that code stays what decides: each function here does what one of its
// routines does to the DSP's memory and to the registers something reads
// afterwards, bit for bit, eight samples at a time. qilin-dsp puts a call at
// the routine's first instruction (dsplift.cpp, natives()); a function that
// answers false has changed nothing, and the lifted routine runs. They do for
// what the game does (sound buffers inside data memory, apart from each
// other, the modes the microcode sets) and leave the rest.
//
// mkdd_dsp_check --compare runs both on random sounds and compares memory.
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "dsp_core.hpp"
#include "dsp_simd.hpp"

#ifndef MKDD_DSP_FAST  // (mkdd/tests/dsp_fast_plain.cpp has these a second time)
#define MKDD_DSP_FAST fast
#endif

namespace mkdd::dsp::MKDD_DSP_FAST {

namespace {
using namespace mkdd::simd;

constexpr uint32_t kRam = 0x1000;
constexpr unsigned kSamples = 80;  // a sub-frame

bool apart(uint32_t a, uint32_t a_words, uint32_t b, uint32_t b_words) { return a + a_words <= b || b + b_words <= a; }

// Twice the 32-bit products, rounded to a multiple of 65536 as round_low() does (a half to the even
// one), as that multiple.
MKDD_SIMD_INLINE I16 times_gain(I16 samples, I16 gain) {
#if defined(MKDD_SIMD_NEON)
    // One instruction for all but a half, which it takes up: back to the even one. (It would saturate
    // -8000 times itself: multiplied() does that gain without it.)
    const I16 near = {vqrdmulhq_s16(samples.v, gain.v)};
    return and_not(near, bit_and(equal(shl<1>(mul_low(samples, gain)), splat16(0x8000)), splat16(1)));
#else
    const I16 high = mul_high(samples, gain), low = mul_low(samples, gain);
    const I16 doubled = add(shl<1>(high), shr<15>(low)), rest = shl<1>(low);
    const I16 half = shr<15>(equal(rest, splat16(0x8000)));
    return and_not(add(doubled, shr<15>(rest)), half);
#endif
}
// put(i, eight samples from `in` + i times the gain) for each eight. A gain of -1 only turns the sign.
template <class Put> MKDD_SIMD_INLINE void multiplied(const uint16_t* in, uint16_t gain, uint32_t samples, Put put) {
    if (gain == 0x8000) {
        const I16 ones = splat16(0xFFFF), one = splat16(1);
        for (uint32_t i = 0; i < samples; i += 8) put(i, add(and_not(ones, load(in + i)), one));
        return;
    }
    const I16 g = splat16(gain);
    for (uint32_t i = 0; i < samples; i += 8) put(i, times_gain(load(in + i), g));
}
}  // namespace

// 0CA9: a voice added to a bus with a ramped volume: 80 samples, the volume (acc, its middle word
// the volume) stepping after every second one for the first 65. Saturated.
bool mix_ramp(Core& s, uint16_t from, uint16_t bus, int64_t& volume, int64_t step) {
    if (volume == 0 && step == 0) return true;
    // (Two registers' loads from one 1K page share the bus: the source below 0800, the buses above.)
    if (from + kSamples + 2 > 0x800 || bus < 0x800 || bus + kSamples + 2 > kRam) return false;
    const uint16_t* const in = s.dram + from;
    uint16_t* const out = s.dram + bus;
    const auto v = static_cast<uint32_t>(volume), by = static_cast<uint32_t>(step);
    const I32 high = splat32(0xFFFF0000u);
    // Samples 2m - 1 and 2m have the volume after m - 1 steps: each 32-bit lane's upper half the
    // volume of an odd sample, its lower half that of the even one before.
    I32 now = set32(v, v + by, v + 2 * by, v + 3 * by), before = set32(v, v, v + by, v + 2 * by);
    const I32 four = splat32(4 * by);
    unsigned i = 0;
    for (; i < 64; i += 8) {
        const I16 volumes = as16(bit_or(shr<16>(before), bit_and(now, high)));
        store(out + i, add_sat(load(out + i), mul_high(load(in + i), volumes)));
        before = i ? add(before, four) : set32(v + 3 * by, v + 4 * by, v + 5 * by, v + 6 * by);
        now = add(now, four);
    }
    const uint32_t last = v + 32 * by, then = v + 31 * by;
    const I16 steady = splat16(static_cast<uint16_t>(last >> 16));
    const I16 first = as16(bit_or(set32(then >> 16, last >> 16, last >> 16, last >> 16), bit_and(splat32(last), high)));
    store(out + 64, add_sat(load(out + 64), mul_high(load(in + 64), first)));
    store(out + 72, add_sat(load(out + 72), mul_high(load(in + 72), steady)));
    volume = sx40(volume + 32 * step);
    s.progress = true;
    return true;
}

// 00EB: samples times a constant (twice the product, rounded) added to others, wrapping.
bool mix_gain(Core& s, uint16_t from, uint16_t to, uint16_t gain, uint32_t samples) {
    if (samples != 40 && samples != kSamples) return false;
    if (from + samples + 2 > kRam || to + samples + 1 > kRam || !apart(from, samples, to, samples)) return false;
    const uint16_t* const in = s.dram + from;
    uint16_t* const out = s.dram + to;
    multiplied(in, gain, samples, [&](uint32_t i, I16 scaled) { store(out + i, add(load(out + i), scaled)); });
    s.progress = true;
    return true;
}

// 00FA: samples times a constant, to another place.
bool copy_gain(Core& s, uint16_t from, uint16_t to, uint16_t gain, uint32_t samples) {
    if (samples != kSamples || from + kSamples + 3 > kRam || to + kSamples > kRam || !apart(from, kSamples, to, kSamples)) return false;
    multiplied(s.dram + from, gain, kSamples, [&](uint32_t i, I16 scaled) { store(s.dram + to + i, scaled); });
    s.progress = true;
    return true;
}

// 0CC1: 80 samples times the master level (unsigned, 1000 is 1), saturated.
bool master_level(Core& s, uint16_t at, uint16_t level) {
    if (at + kSamples + 2 > kRam) return false;
    s.progress = true;
    if (level == 0x1000) return true;
    const I16 l = splat16(level), minus = splat16(level & 0x8000 ? 0xFFFF : 0);
    for (unsigned i = 0; i < kSamples; i += 8) {
        const I16 in = load(s.dram + at + i);
        // (The level unsigned: what a signed product takes for level - 65536 is short of 65536 samples.)
        const I16 low = mul_low(in, l), high = add(mul_high(in, l), bit_and(in, minus));
        store(s.dram + at + i, pack_sat(sar<12>(as32(zip_low(low, high))), sar<12>(as32(zip_high(low, high)))));
    }
    return true;
}

// 00DA: words copied.
bool copy_words(Core& s, uint16_t from, uint16_t to, uint32_t words) {
    if (words > kRam || from + words + 1 > kRam || to + words > kRam || !apart(from, words + 1, to, words)) return false;
    std::memcpy(s.dram + to, s.dram + from, words * 2);
    s.progress = true;
    return true;
}

// 0B2E: an effect line's filter: eight taps over 88 samples, written in place, wrapping.
bool filter8(Core& s, uint16_t taps, uint16_t at) {
    constexpr uint32_t kRing = 0x3E8;  // where the microcode keeps the taps while it filters
    if (at < 0x400 || at + kSamples + 8 > kRam || taps + 9u > kRam || !apart(taps, 9, kRing, 8) || !apart(taps, 9, at, kSamples)) return false;
    uint16_t tap[8];
    std::memcpy(tap, s.dram + taps, sizeof tap);
    std::memcpy(s.dram + kRing, tap, sizeof tap);
    I16 pair[4];
    for (unsigned k = 0; k < 4; ++k) pair[k] = as16(splat32(tap[2 * k] | (uint32_t{tap[2 * k + 1]} << 16)));
    const I32 half = splat32(0x8000), one = splat32(0x10000), low = splat32(0xFFFF), none = splat32(0);
    // (Only the low 32 bits of twice the sum matter: the store takes bits 16 to 31.)
    const auto rounded = [&](I32 sum) {
        const I32 up = add(shl<1>(sum), half);
        return shr<16>(and_not(up, bit_and(equal(bit_and(up, low), none), one)));
    };
    uint16_t* const x = s.dram + at;
    for (unsigned i = 0; i < kSamples; i += 8) {
        I32 first = none, second = none;
        for (unsigned k = 0; k < 4; ++k) {
            const I16 a = load(x + i + 2 * k), b = load(x + i + 2 * k + 1);
            first = add(first, mul_add(zip_low(a, b), pair[k]));
            second = add(second, mul_add(zip_high(a, b), pair[k]));
        }
        store(x + i, pack_low(rounded(first), rounded(second)));
    }
    s.progress = true;
    return true;
}

// 0C5E: the surround bus's delay read at a wavering rate: 80 samples out of the ring 0A60 to 0AFF,
// `step` 65536ths of a word a sample, from `fraction` of one. `ring` moves on.
bool waver(Core& s, uint16_t& ring, uint16_t to, uint32_t step, uint16_t& fraction) {
    constexpr uint32_t kFirst = 0xA60, kEnd = 0xB00, kSize = kEnd - kFirst;
    if (ring < kFirst || ring >= kEnd || step >= kSize << 16 || to + kSamples > kFirst) return false;
    uint32_t at = ring, part = fraction;
    for (unsigned i = 0; i < kSamples; ++i) {
        s.dram[to + i] = s.dram[at];
        part += step;
        at += part >> 16;
        part &= 0xFFFF;
        if (at >= kEnd) at -= kSize;
    }
    ring = static_cast<uint16_t>(at), fraction = static_cast<uint16_t>(part);
    s.progress = true;
    return true;
}

// 0D86: the resampler: 80 samples at 0520 out of the decoded ones at 0580, the four before them
// (043C) put in front. Four taps at each, chosen by the position's fraction from the table at 0000;
// from a pitch of 4 up, no filter.
void resample(Core& s) {
    uint16_t* const d = s.dram;
    constexpr uint32_t kIn = 0x57C, kOut = 0x520, kHistory = 0x43C;
    std::memcpy(d + kIn, d + kHistory, 4 * sizeof *d);
    const uint32_t pitch = d[0x402], step = pitch << 4;
    uint32_t at = (kIn << 16) | static_cast<uint16_t>(d[0x430] << 4);  // words, and a fraction of 16 bits
    if (pitch < 0x4000) {
        const auto two = [&](uint32_t a, uint32_t b) {
            return mul_add(load4x2(d + (a >> 16), d + (b >> 16)), load4x2(d + ((a >> 8) & 0xFC), d + ((b >> 8) & 0xFC)));
        };
        // A sum of two products lies in -7FFF0000 to 80000000: less 10000 it fits, its upper half then 1 too small.
        const I32 less = splat32(0x10000), low = splat32(0xFFFF), four_more = splat32(4), half = splat32(0x8000), one = splat32(1);
        const auto four = [&](uint32_t p) {
            const I32 ab = two(p, p + step), cd = two(p + 2 * step, p + 3 * step);
            const I32 x = even(ab, cd), y = odd(ab, cd);
            const I32 low_sum = add(bit_and(x, low), bit_and(y, low));
            const I32 sum = add(add(sar<16>(sub(x, less)), sar<16>(sub(y, less))), shr<16>(low_sum));  // (2 too small)
            // Twice sum:low_sum, rounded, a half to even.
            const I32 rest = bit_and(shl<1>(low_sum), low);
            const I32 up = add(add(shl<1>(sum), four_more), add(bit_and(shr<15>(low_sum), one), shr<15>(rest)));
            return and_not(up, bit_and(equal(rest, half), one));
        };
        for (unsigned i = 0; i < kSamples; i += 8) {
            store(d + kOut + i, pack_sat(four(at), four(at + 4 * step)));
            at += 8 * step;
        }
        // The last one once more: the block keeps it as it was before it was saturated.
        const uint32_t last = at - step;
        const uint16_t *const x = d + (last >> 16), *const t = d + ((last >> 8) & 0xFC);
        int64_t sum = 0;
        for (unsigned k = 0; k < 4; ++k) sum += int64_t{static_cast<int16_t>(x[k])} * static_cast<int16_t>(t[k]);
        d[0x433] = static_cast<uint16_t>(round_low(2 * sum) >> 16);
    } else {
        for (unsigned i = 0; i < kSamples; ++i, at += step) d[kOut + i] = d[at >> 16];
        d[0x433] = d[kOut + kSamples - 1];
    }
    d[0x430] = static_cast<uint16_t>(at) >> 4;
    std::memcpy(d + kHistory, d + (at >> 16), 4 * sizeof *d);
    s.progress = true;
}

// Can the raw port read `units` more units of `bytes` bytes from ARAM in one piece, before its end address?
static const uint8_t* port_run(const Core& s, uint32_t address, uint32_t units, uint32_t bytes) {
    if (address >= 0x80000000u || units >= s.acc_end - std::min(s.acc_end, address)) return nullptr;
    const size_t first = (size_t{address} * bytes) & (kAramSize - 1);
    return first + size_t{units} * bytes <= kAramSize ? s.aram + first : nullptr;
}

// Frames of ADPCM: `bytes` (9 or 5) each at `in`, sixteen samples each to `out`, with and to the
// history at 0466, 0467.
static void decode(Core& s, const uint8_t* in, uint16_t* out, unsigned frames, unsigned bytes) {
    uint16_t* const d = s.dram;
    if (!frames) return;
    // The sample before last and the last.
    int32_t second = static_cast<int16_t>(d[0x466]), last = static_cast<int16_t>(d[0x467]);
    for (unsigned frame = 0; frame < frames; ++frame, in += bytes, out += 16) {
        const unsigned header = in[0], down = 17 - (header >> 4);
        const int32_t c0 = static_cast<int16_t>(d[0x300 + 2 * (header & 15)]), c1 = static_cast<int16_t>(d[0x301 + 2 * (header & 15)]);
        // The codes, each times 2^(11 + the header's shift), signed: 2^26 at most.
        int32_t code[16];
        if (bytes == 9) {
            for (unsigned i = 0; i < 8; ++i) {
                const uint32_t b = in[1 + i];
                code[2 * i] = static_cast<int32_t>((b & 0xF0) << 24) >> down;
                code[2 * i + 1] = static_cast<int32_t>(b << 28) >> down;
            }
        } else {
            for (unsigned i = 0; i < 16; ++i) code[i] = static_cast<int32_t>((uint32_t{in[1 + i / 4]} << (24 + 2 * (i % 4))) & 0xC0000000u) >> down;
        }
        // Every sample waits for the one before, so what stands between two of them is all of the time
        // this takes. Without the saturation that is a product, a sum and a shift; whether a sample
        // didn't fit its 16 bits, as none does in a sound made to be played, is asked once a frame, and
        // that frame then done again with it. (Coefficients that add up to 6000 or less, as the game's
        // do, keep every sum within 32 bits up to the first sample that doesn't fit; later ones may wrap.)
        if (std::abs(c0) + std::abs(c1) <= 0x6000) {
            const auto m0 = static_cast<uint32_t>(c0), m1 = static_cast<uint32_t>(c1);
            auto x = static_cast<uint32_t>(second), y = static_cast<uint32_t>(last);
            uint32_t over = 0;
            for (unsigned i = 0; i < 16; i += 2) {
                x = static_cast<uint32_t>(static_cast<int32_t>((static_cast<uint32_t>(code[i]) + m1 * x) + m0 * y) >> 11);
                y = static_cast<uint32_t>(static_cast<int32_t>((static_cast<uint32_t>(code[i + 1]) + m1 * y) + m0 * x) >> 11);
                over |= (x + 0x8000u) | (y + 0x8000u);
                out[i] = static_cast<uint16_t>(x), out[i + 1] = static_cast<uint16_t>(y);
            }
            if (over < 0x10000u) [[likely]] {
                second = static_cast<int32_t>(x), last = static_cast<int32_t>(y);
                continue;
            }
        }
        // Predicted from are the last sample as the multiplier takes it (its middle word) and the one
        // before as a move does (saturated); a frame starts from the history as it is stored.
        int32_t middle = last;
        for (unsigned i = 0; i < 16; ++i) {
            const auto sample = static_cast<int32_t>((int64_t{code[i]} + int64_t{c1} * second + int64_t{c0} * middle) >> 11);
            second = last;
            middle = static_cast<int16_t>(sample);
            last = std::clamp(sample, -0x8000, 0x7FFF);
            out[i] = static_cast<uint16_t>(last);
        }
    }
    d[0x466] = static_cast<uint16_t>(second), d[0x467] = static_cast<uint16_t>(last);
}

// 07EB: frames of ADPCM (nine or five bytes, sixteen samples each) from ARAM at the block's address,
// with the block's history, to `to`.
bool adpcm(Core& s, uint16_t to, uint16_t frames) {
    uint16_t* const d = s.dram;
    const unsigned bytes = d[0x480];
    if (bytes != 9 && bytes != 5) return false;
    // (Into its own space: the sixteen samples kept in the block, or the buffer behind it.)
    if (!(to == 0x458 && frames == 1) && (to < 0x580 || to + 16u * frames > kRam)) return false;
    const uint32_t address = (uint32_t{d[0x438]} << 16) | d[0x439], length = uint32_t{frames} * bytes;
    const uint8_t* const in = port_run(s, address, length, 1);
    if (!in) return false;
    s.ifx[0xD1] = 5;
    s.acc_current = address + length;
    s.aram_reads += length;
    d[0x438] = static_cast<uint16_t>((address + length) >> 16), d[0x439] = static_cast<uint16_t>(address + length);
    decode(s, in, d + to, frames, bytes);
    s.progress = true;
    return true;
}

// 0A0A, 0A91: 8-bit and 16-bit samples from ARAM through the raw port, which is set up already.
bool pcm(Core& s, uint16_t to, uint16_t samples, bool wide) {
    if ((s.ifx[0xD1] & 3) != (wide ? 2 : 1) || to < 0x500 || uint32_t{to} + samples > kRam) return false;
    const uint8_t* const in = port_run(s, s.acc_current, samples, wide ? 2 : 1);
    if (!in) return false;
    if (wide) words_from_be(s.dram + to, in, samples);
    else
        for (unsigned i = 0; i < samples; ++i) s.dram[to + i] = static_cast<uint16_t>(in[i] << 8);
    s.acc_current += samples;
    s.aram_reads += samples;
    s.progress = true;
    return true;
}

// ---- a whole voice ----
//
// One channel's sub-frame, from its block in main memory to the buses and back (0270 to 03BB): the
// microcode keeps all of it in the block at 0400 between its steps, so a voice either runs here from
// one end to the other or, where it needs what isn't here (oscillators, streams from main memory,
// filters: the game uses none), as lifted.

namespace {

uint32_t pair(const uint16_t* p) { return (uint32_t{p[0]} << 16) | p[1]; }
void set_pair(uint16_t* p, uint32_t v) { p[0] = static_cast<uint16_t>(v >> 16), p[1] = static_cast<uint16_t>(v); }
int32_t s16(uint16_t v) { return static_cast<int16_t>(v); }
uint16_t sat16(int64_t v) { return static_cast<uint16_t>(std::clamp<int64_t>(v, -0x8000, 0x7FFF)); }

// Bytes of ARAM through the raw port, in place, or put together in `piece` where they go round its end.
const uint8_t* port(Core& s, uint32_t address, uint32_t units, uint32_t bytes, uint16_t format, uint8_t* piece) {
    if (units && (address >= 0x80000000u || units >= s.acc_end - std::min(s.acc_end, address)))
        s.die("the accelerator's raw port reached its end address %08X (from %08X): not handled", s.acc_end, address);
    s.ifx[0xD1] = format;
    s.acc_current = address + units;
    s.aram_reads += units;
    if (const uint8_t* const run = port_run(s, address, units, bytes)) return run;
    for (uint32_t i = 0; i < units * bytes; ++i) piece[i] = s.aram[(size_t{address} * bytes + i) & (kAramSize - 1)];
    return piece;
}
// The most a voice reads at once: 80 samples at the highest pitch, 16 to a sample, and a frame over.
constexpr uint32_t kMostSamples = 80 * 16 + 32;

// 07EB for a voice: `frames` from its address on.
void voice_frames(Core& s, uint16_t* out, uint32_t frames) {
    uint16_t* const d = s.dram;
    uint8_t piece[kMostSamples / 16 * 9];
    const uint32_t bytes = d[0x480], address = pair(d + 0x438);
    const uint8_t* const in = port(s, address, frames * bytes, 1, 5, piece);
    set_pair(d + 0x438, address + frames * bytes);
    decode(s, in, out, frames, bytes);
}

// 073D: the next `need` samples of an ADPCM voice at 0580: those left over from the last frame
// decoded, then whole frames, round the loop or to the end.
void adpcm_source(Core& s, uint32_t need) {
    uint16_t* const d = s.dram;
    uint16_t* out = d + 0x580;
    if (d[0x404]) {  // begun just now
        ++d[0x4FB];
        d[0x432] = d[0x466] = d[0x467] = 0;
        set_pair(d + 0x43A, pair(d + 0x48A)), set_pair(d + 0x438, pair(d + 0x48C));
    }
    for (;;) {
        const uint32_t left = d[0x432];
        std::memcpy(out, d + 0x468 - left, left * sizeof *d);
        if (need <= left) {
            d[0x432] = static_cast<uint16_t>(left - need);
            return;
        }
        need -= left, out += left;
        const uint32_t remaining = pair(d + 0x43A);
        if (remaining >= need) {
            const uint32_t frames = (need + 15) >> 4;
            if (remaining >= frames * 16) set_pair(d + 0x43A, remaining - frames * 16), d[0x432] = static_cast<uint16_t>(frames * 16 - need);
            else d[0x432] = static_cast<uint16_t>(remaining - need), d[0x43A] = d[0x43B] = 0;
            voice_frames(s, out, frames);
            out += 16 * frames;
            const uint32_t kept = d[0x432];
            if (!kept) return;
            std::memcpy(d + 0x458, out - 16, 16 * sizeof *d);
            // The sound's last frame: what it still has of samples goes to the end of the sixteen.
            if (pair(d + 0x43A) || !d[0x48B]) return;
            const uint16_t* from = d + 0x458 + ((d[0x48B] + 15) & 15);
            uint16_t* to = d + 0x467;
            for (uint32_t i = 0; i < kept; ++i) *to-- = *from--;
            return;
        }
        if (remaining) {
            need -= remaining;
            voice_frames(s, out, (remaining + 15) >> 4);
            out += remaining;
        }
        if (!d[0x481]) {  // no loop: over
            d[0x401] = 1;
            std::memset(out, 0, need * sizeof *d);
            return;
        }
        // Round: the frame the loop starts in, with the history kept for it, and of that frame the
        // samples from the loop's start on.
        const uint32_t start = pair(d + 0x488), skipped = start & 15;
        set_pair(d + 0x438, static_cast<uint32_t>(sx40(int64_t{start} << 8) >> 12) * d[0x480] + pair(d + 0x48C));
        d[0x467] = d[0x482], d[0x466] = d[0x483];
        voice_frames(s, d + 0x458, 1);
        d[0x432] = static_cast<uint16_t>(16 - skipped);
        set_pair(d + 0x43A, pair(d + 0x48A) - start - (16 - skipped));
    }
}

// 098F, 0A14: the next `need` samples of an 8-bit or 16-bit voice at 0580.
void pcm_source(Core& s, uint32_t need, bool wide) {
    uint16_t* const d = s.dram;
    uint16_t* out = d + 0x580;
    const auto begin = [&] {  // at the sample in 0434
        const uint32_t at = pair(d + 0x434);
        set_pair(d + 0x43A, pair(d + 0x48A) - at);
        set_pair(d + 0x438, (wide ? at * 2 : at) + pair(d + 0x48C));
        d[0x405] = 0;
    };
    const auto read = [&](uint32_t samples) {
        uint8_t piece[kMostSamples * 2];
        const uint32_t address = pair(d + 0x438);
        const uint8_t* const in = port(s, wide ? address >> 1 : address, samples, wide ? 2 : 1, wide ? 6 : 5, piece);
        if (wide) words_from_be(out, in, samples);
        else
            for (uint32_t i = 0; i < samples; ++i) out[i] = static_cast<uint16_t>(in[i] << 8);
        out += samples;
    };
    if (d[0x404]) begin();
    for (;;) {
        if (d[0x405]) {  // the end was reached
            d[0x405] = 0;
            if (!d[0x481]) {
                std::memset(out, 0, need * sizeof *d);
                d[0x401] = 1;
                return;
            }
            d[0x434] = d[0x488], d[0x435] = d[0x489];
            begin();
        }
        const uint32_t remaining = pair(d + 0x43A);
        if (remaining >= need) {
            read(need);
            if (remaining == need) d[0x405] = 1;
            set_pair(d + 0x43A, remaining - need);
            set_pair(d + 0x438, pair(d + 0x438) + (wide ? need * 2 : need));
            return;
        }
        read(remaining);
        need -= remaining;
        d[0x405] = 1;
    }
}

// The voice's 80 samples at `from` into a bus, from volume `now` in 32 steps to now + by * 32 / 65536.
void mix(Core& s, uint32_t from, uint32_t bus, uint16_t now, int32_t by) {
    int64_t volume = int64_t{s16(now)} << 16;
    (void)mix_ramp(s, static_cast<uint16_t>(from), static_cast<uint16_t>(bus), volume, by);
}

// 0CD3: the mixers' volumes from the voice's pan, effect and volume, by the sine table at 0200.
void mix_automatic(Core& s) {
    uint16_t* const d = s.dram;
    if (d[0x485]) {  // to be stopped: half the volume each time, over at none
        d[0x42B] = d[0x42A] >> 1;
        if (!d[0x42A]) d[0x401] = 1;
    }
    const auto product = [](int32_t a, int32_t b) { return sat16((int64_t{a} * b * 2) >> 16); };
    const unsigned left = d[0x428] >> 8, right = d[0x428] & 0x7F;
    const int32_t a = s16(d[0x200 + left]), b = s16(d[0x200 + right]), c = s16(d[0x200 + (left ^ 0x7F)]), e = s16(d[0x200 + (right ^ 0x7F)]);
    const uint16_t each[4] = {product(c, e), product(a, e), product(b, c), product(a, b)};
    const uint16_t volume = d[0x42A], effect = d[0x429], target = d[0x42B];
    const uint16_t effect_volume = product(s16(effect), s16(volume)), change = sat16(s16(target) - s16(volume));
    d[0x42A] = target;
    for (unsigned i = 0; i < 4; ++i) {
        d[0xB00 + i] = each[i];
        d[0xB04 + i] = product(s16(each[i]), s16(volume));
        d[0xB08 + i] = product(s16(each[i]), s16(effect_volume));
        d[0xB0C + i] = product(each[i], s16(change));  // (unsigned by signed)
        d[0xB10 + i] = product(s16(d[0xB0C + i]), s16(effect));
    }
    static constexpr uint16_t buses[8] = {0xD00, 0xD60, 0xF40, 0xCA0, 0xE80, 0xEE0, 0xC00, 0xC50};
    for (unsigned i = 0; i < 8; ++i) mix(s, 0x520, buses[i], d[0xB04 + i], s16(d[0xB0C + i]) * 2048);
    d[0xB24] = 0xB0C, d[0xB25] = 0xB14, d[0xB26] = 0xD86;
}

// 033D: the six mixers of the block, each its bus, target and present volume and delay.
void mix_by_hand(Core& s) {
    uint16_t* const d = s.dram;
    const uint32_t delays = d[0x407];
    std::memcpy(d + 0x520 - delays, d + 0x478 - delays, delays * sizeof *d);
    if (d[0x485]) {
        uint16_t any = 0;
        for (unsigned m = 0; m < 6; ++m) any |= d[0x40A + 4 * m], d[0x409 + 4 * m] = d[0x40A + 4 * m] >> 1;
        if (!any) d[0x401] = 1;
    }
    for (uint16_t* m = d + 0x408; m < d + 0x420; m += 4) {
        const uint16_t delay = m[3], now = delay & 0xFF, wanted = delay >> 8;
        if (wanted != now) m[3] = static_cast<uint16_t>(wanted > now ? delay + 1 : delay - 1);
        if (!m[0]) continue;
        mix(s, 0x520u - now, m[0], m[2], (s16(m[1]) - s16(m[2])) * 2048);
        m[2] = m[1];
    }
    std::memcpy(d + 0x478 - delays, d + 0x570 - delays, delays * sizeof *d);
}

// Whether the block at 0400 is a voice for here.
bool covered(const uint16_t* d) {
    if (d[0x4A8] || (d[0x484] & 0x3F)) return false;  // filters
    const uint16_t source = d[0x480];
    if (!d[0x406] && source != 9 && source != 5 && source != 8 && source != 16) return false;
    if (d[0x432] > 16) return false;
    // (An 8-bit or 16-bit loop of nothing never ends; as lifted it can at least be stopped.)
    if ((source == 8 || source == 16) && d[0x481] && pair(d + 0x488) == pair(d + 0x48A)) return false;
    if (d[0x42C]) return d[0x428] < 0x8000;
    if (d[0x407] > 0x20) return false;
    for (unsigned m = 0; m < 6; ++m)
        if (d[0x40B + 4 * m] >= 0x8000 || (d[0x408 + 4 * m] && (d[0x408 + 4 * m] < 0x800 || d[0x408 + 4 * m] + kSamples + 2 > kRam))) return false;
    return true;
}

void dma_block(Core& s, uint16_t control, uint32_t address, uint16_t bytes) {
    s.ifx[0xCD] = 0x400;
    s.start_dma(control, static_cast<uint16_t>(address >> 16), static_cast<uint16_t>(address), bytes);
}

}  // namespace

// 026E: the loop over the channels, as far as the CPU has released them.
Voices voices(Core& s) {
    uint16_t* const d = s.dram;
    uint16_t& rounds = s.stack[3][s.sp[3] - 1];
    Voices end = Voices::waits;
    uint32_t channel = d[0x354], skipped = 0;
    const uint32_t blocks = pair(d + 0x380);
    bool any = false;
    // (No DMA of a block that turns out not to play, but for the last one, which stays in data memory.)
    const auto load_skipped = [&] {
        if (skipped) dma_block(s, 0, skipped, 0x180);
    };
    while (channel < d[0x34E]) {
        if (d[0x4FC + (channel >> 4 & 3)] & (0x8000u >> (channel & 15))) {
            const uint32_t address = blocks + channel * 0x180;
            set_pair(d + 0x34C, address);
            const uint8_t* const block = s.memory(s.user, address, 0x180);
            if (!(block[0] | block[1]) || (block[2] | block[3])) {
                skipped = address;
                any = true;
            } else {
                skipped = 0;
                dma_block(s, 0, address, 0x180);
                if (!covered(d)) {
                    end = Voices::lifted;
                    break;
                }
                any = true;
                d[0x3F8] = d[0x433];
                if (d[0x406]) {  // paused: the last sample held
                    std::fill_n(d + 0x520, kSamples, d[0x433]);
                } else {
                    const uint32_t need = (d[0x430] + uint32_t{d[0x402]} * kSamples) >> 12;
                    if (d[0x480] == 9 || d[0x480] == 5) adpcm_source(s, need);
                    else pcm_source(s, need, d[0x480] == 16);
                    resample(s);
                }
                d[0x38F] = 0x520;
                if (d[0x42C]) mix_automatic(s);
                else mix_by_hand(s);
                if (!d[0x406]) d[0x404] = 0;
                dma_block(s, 1, address, 0x100);
            }
        } else {
            any = true;
        }
        ++channel;
        if (--rounds == 0) {
            end = Voices::done;
            break;
        }
    }
    load_skipped();
    d[0x354] = static_cast<uint16_t>(channel);
    if (any) s.progress = true;
    if (end == Voices::done) --s.sp[0], --s.sp[2], --s.sp[3];
    return end;
}

// ---- the sub-frame around the voices ----

namespace {

constexpr uint32_t kLeft = 0xD00, kRight = 0xD60, kEffects = 0xDC0;  // buses; the effect lines' four are 60 words apart

bool silent(const uint16_t* p, uint32_t words) {  // words: a multiple of 8
    I32 any = splat32(0);
    for (uint32_t i = 0; i < words; i += 8) any = bit_or(any, as32(load(p + i)));
    uint16_t all[8];
    store(all, as16(any));
    return !(all[0] | all[1] | all[2] | all[3] | all[4] | all[5] | all[6] | all[7]);
}
// One to four gains' worth of one bus added to others: nothing where it is silent, as most are most of the time.
struct Gain {
    uint16_t to, by;
};
void spread(Core& s, uint16_t from, std::initializer_list<Gain> to, uint32_t samples = kSamples) {
    if (silent(s.dram + from, samples)) return;
    for (const Gain g : to) (void)mix_gain(s, from, g.to, g.by, samples);
}
void clear(Core& s, uint32_t at, uint32_t words = kSamples) { std::memset(s.dram + at, 0, words * sizeof *s.dram); }
void dma(Core& s, uint16_t control, uint32_t at, uint32_t address, uint16_t words) {
    s.ifx[0xCD] = static_cast<uint16_t>(at);
    s.start_dma(control, static_cast<uint16_t>(address >> 16), static_cast<uint16_t>(address), static_cast<uint16_t>(words * 2));
}

// 095F: the two noise waves of the oscillators, 64 words each, made anew every sub-frame.
void noise(uint16_t* const d) {
    uint16_t* const first = d + 0x180;
    const auto at = [&](unsigned i) { return s16(first[i]); };
    int64_t product = int64_t{at(62)} * at(63);
    int64_t x = int64_t{first[0]} << 16, y = x;
    int32_t next = at(63);
    for (unsigned i = 0; i < 64; i += 2) {
        // (The words read here are ahead of those written: the last two reads are of the second wave's first.)
        x = sx40(product - x), product = int64_t{s16(acm(y))} * next, next = at(i + 1);
        y = int64_t{next} << 16;
        first[i] = acm(x);
        y = lsl(sx40(y + product), 1), product = int64_t{s16(acm(x))} * next, next = at(i + 2);
        x = int64_t{next} << 16;
        first[i + 1] = acm(y);
    }
    const uint16_t high = d[0x1FE], low = d[0x1FF];
    y = set_acm_raw(y, low);
    const int64_t mixed = sx40(round_low(int64_t{s16(low)} * s16(high)) + (int64_t{s16(high)} << 16));
    uint16_t step = static_cast<uint16_t>((acm(mixed) & 0x1FF) | 0x2000);
    if (y > 0) step = acm(sx40(-set_acm_raw(mixed, step)));
    uint16_t value = low;
    for (unsigned i = 0; i < 64; ++i) d[0x1C0 + i] = value = static_cast<uint16_t>(value + step);
}

// The effect line in the table at 03A8, copied to where the microcode works on it.
const uint16_t* effect_line(uint16_t* d, unsigned line) {
    std::memcpy(d + 0x390, d + 0x3A8 + 16 * line, 16 * sizeof *d);
    return d + 0x390;
}

}  // namespace

// 025C to 0261: the buses cleared (what the last sub-frame left of two of them, turned about, going
// to the output), the effect lines' delayed sound fetched, filtered and sent on, the noise.
bool begin_subframe(Core& s) {
    uint16_t* const d = s.dram;
    for (unsigned i = 0; i < 4; ++i) {  // each line on returns to a bus apart from its own?
        const uint16_t* const line = d + 0x3A8 + 16 * i;
        if (!line[0]) continue;
        for (const uint16_t bus : {line[4], line[6]})
            if (bus && (bus < 0x800 || bus + kSamples + 1u > kRam || !apart(bus, kSamples, kEffects + 0x60 * i, kSamples + 8))) return false;
    }
    clear(s, kLeft), clear(s, kRight);
    for (const auto& [from, to_left, to_right] : {std::array<uint16_t, 3>{0xF40, 0x7FFF, 0xB820}, {0xCA0, 0x47E0, 0x8001}}) {
        if (silent(d + from, kSamples)) {
            clear(s, 0xB00);
            continue;
        }
        (void)copy_gain(s, from, 0xB00, 0x6784, kSamples);
        (void)mix_gain(s, 0xB00, kLeft, to_left, kSamples);
        (void)mix_gain(s, 0xB00, kRight, to_right, kSamples);
    }
    clear(s, 0xCA0), clear(s, 0xF40), clear(s, 0xFA0), clear(s, 0xA00), clear(s, 0x9A0);

    for (unsigned i = 0; i < 4; ++i) {
        const uint16_t* const line = effect_line(d, i);
        if (!line[0]) continue;
        const auto buffer = static_cast<uint16_t>(kEffects + 0x60 * i);
        std::memcpy(d + buffer, d + buffer + kSamples, 8 * sizeof *d);  // (the filter's history)
        dma(s, 0, buffer + 8u, pair(line + 2) + static_cast<uint32_t>(s16(d[0x3A4 + i]) * 0xA0), kSamples);
        if (line[0] & 1) (void)filter8(s, 0x398, buffer);
        if (line[4]) spread(s, buffer, {{line[4], line[5]}});
        if (line[6]) spread(s, buffer, {{line[6], line[7]}});
        if (line[0] & 2) (void)filter8(s, 0x398, buffer);
    }
    d[0x3A0] = 0x3A8, d[0x3A1] = kEffects + 4 * 0x60, d[0x3A2] = 0x3E8;
    spread(s, 0xC00, {{0xE80, 0x7FFF}, {0xEE0, 0xB820}});
    spread(s, 0xC78, {{0xE80, 0xB820}, {0xEE0, 0x7FFF}}, 40);
    clear(s, 0xC00, 2 * kSamples);
    noise(d);
    s.progress = true;
    return true;
}

// 03CD to 0416: the surround bus through its wavering delay, the auxiliary buses and the master
// level, the two outputs to main memory, the effect lines' buses to their buffers.
bool end_subframe(Core& s) {
    uint16_t* const d = s.dram;
    constexpr uint32_t kRing = 0xA60, kRingSize = 160;
    const uint32_t write = d[0x3F0], read = d[0x3F1];
    if ((write != 0 && write != kSamples) || read >= kRingSize) return false;
    // The delay's input into its half of the ring, and the rate it is read at: a little over or
    // under one, changed over whenever the reader comes near either end of the half it is in.
    d[0x3F0] = write ? 0 : kSamples;
    std::memcpy(d + kRing + write, d + 0xA00, kSamples * sizeof *d);
    int32_t distance = static_cast<int32_t>(kRingSize - read);
    if (distance >= static_cast<int32_t>(kSamples)) distance -= static_cast<int32_t>(kSamples);
    if (const int32_t sense = s16(d[0x3F2]); sense < 0 ? d[0x3F3] <= distance : distance <= d[0x3F4]) {
        d[0x3F5] = static_cast<uint16_t>(sense < 0 ? 0x8000 + d[0x3F7] : 0x8000 - d[0x3F7]);
        d[0x3F2] = static_cast<uint16_t>(-sense);
    }
    const uint32_t step = uint32_t{d[0x3F5]} << 1;
    uint32_t place;  // where the reader comes to: words, and a fraction of 16 bits
    if (silent(d + kRing, kRingSize)) {  // (only that matters)
        const uint32_t on = d[0x3F6] + step * kSamples;
        clear(s, 0xA00);
        place = ((read + (on >> 16)) % kRingSize) << 16 | (on & 0xFFFF);
    } else {
        auto ring = static_cast<uint16_t>(kRing + read);
        uint16_t fraction = d[0x3F6];
        (void)waver(s, ring, 0xA00, step, fraction);
        place = (ring - kRing) << 16 | fraction;
        spread(s, 0xA00, {{kRight, 0x3FFF}, {kLeft, 0x3FFF}});
    }
    // (Kept less the rate's fraction: the microcode subtracts the ring's address with that still
    // under it. It can so end a word before the ring, from where the lifted routine goes on.)
    place -= step & 0xFFFF;
    d[0x3F1] = static_cast<uint16_t>(place >> 16), d[0x3F6] = static_cast<uint16_t>(place);
    --d[0x341];
    spread(s, 0x9A0, {{kLeft, 0x5A82}, {kRight, 0x5A82}});
    (void)master_level(s, kLeft, d[0x38E]);
    dma(s, 1, kLeft, pair(d + 0x388), kSamples);
    spread(s, 0xFA0, {{kRight, 0x8000}});
    (void)master_level(s, kRight, d[0x38E]);
    dma(s, 1, kRight, pair(d + 0x38A), kSamples);
    set_pair(d + 0x388, pair(d + 0x388) + 2 * kSamples), set_pair(d + 0x38A, pair(d + 0x38A) + 2 * kSamples);

    spread(s, 0xC50, {{0xEA8, 0xB820}, {0xF08, 0x7FFF}}, 40);
    for (unsigned i = 0; i < 4; ++i) {
        const uint16_t* const line = effect_line(d, i);
        if (!line[0]) continue;
        const uint16_t at = d[0x3A4 + i];
        d[0x3A4 + i] = at + 1 >= s16(line[1]) ? uint16_t{0} : static_cast<uint16_t>(at + 1);
        dma(s, 1, kEffects + 0x60 * i, pair(line + 2) + static_cast<uint32_t>(s16(at) * 0xA0), kSamples);
    }
    d[0x3A0] = 0x3A8, d[0x3A1] = kEffects + 4 * 0x60, d[0x3A2] = 0x3E8;
    s.progress = true;
    return true;
}

}  // namespace mkdd::dsp::MKDD_DSP_FAST
