// JSystem's busy loops, natively (native_math.hpp has how these stay bit for bit the originals):
// a shape's vertices deformed by its key shapes, an animation key looked up and interpolated, and
// two channels of samples interleaved.
//
// The loops write only what they write again when run from the start, and are taken only where
// that can't touch what they read; so when a number isn't ordinary halfway, the lifted original
// just does the whole of it over.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "qilin/rt/native_math.hpp"

namespace qilin::rt {

#if defined(QILIN_NATIVE_VEC)
namespace native {
QILIN_INLINE uint32_t half(Mem m, uint32_t a) {
    uint16_t v;
    std::memcpy(&v, m.base + a, 2);
    return std::byteswap(v);
}
QILIN_INLINE int32_t half_signed(Mem m, uint32_t a) { return static_cast<int16_t>(half(m, a)); }
// Whether two ranges of guest memory (neither empty) have no byte in common.
QILIN_INLINE bool disjoint(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) { return a - b >= b_size && b - a >= a_size; }
#if QILIN_PS_IMPL == 1
QILIN_INLINE F4 div(F4 a, F4 b) { return _mm_div_ps(a, b); }
QILIN_INLINE F4 firsts(F4 a, F4 b, F4 c, F4 d) { return _mm_movelh_ps(_mm_unpacklo_ps(a, b), _mm_unpacklo_ps(c, d)); }
// Lanes 0, 1 and 2 with their signs turned where bits 15, 14 and 13 say so.
QILIN_INLINE F4 turn(F4 v, uint32_t signs) {
    const __m128i bits = _mm_setr_epi32(0x8000, 0x4000, 0x2000, 1 << 16);
    const __m128i set = _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(static_cast<int>(signs)), bits), bits);
    return _mm_xor_ps(v, _mm_castsi128_ps(_mm_slli_epi32(set, 31)));
}
#else
QILIN_INLINE F4 div(F4 a, F4 b) { return vdivq_f32(a, b); }
QILIN_INLINE F4 firsts(F4 a, F4 b, F4 c, F4 d) { return vcombine_f32(vget_low_f32(vzip1q_f32(a, b)), vget_low_f32(vzip1q_f32(c, d))); }
QILIN_INLINE F4 turn(F4 v, uint32_t signs) {
    static constexpr int32_t kUp[4] = {16, 17, 18, -31};
    const uint32x4_t sign = vandq_u32(vshlq_u32(vdupq_n_u32(signs), vld1q_s32(kUp)), vdupq_n_u32(0x80000000u));
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), sign));
}
#endif
}  // namespace native

// J3DDeformer::deform_VtxPosF32(buffer, cluster, keys, weights): each of the cluster's vertices is
// the sum over its keys of weight * (the key's position, its signs turned by the index's top bits).
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_deform_positions(Cpu& c) {
    using namespace native;
    const Mem m{c.mem, c};
    const uint32_t sp = c.r[1], cluster = c.r[5], keys = c.r[6], weights = c.r[7];
    if (!fused_here() || poll_due() || is_slow(c.r[3]) || is_slow(c.r[4]) || is_slow_n(cluster, 28) || is_slow(sp)) return false;
    const uint32_t shapes = get32(m, c.r[3]), to = get32(m, c.r[4] + 4);
    if (is_slow_n(shapes, 28)) return false;
    const uint32_t from = get32(m, shapes + 24), n = half(m, cluster + 18), count = half(m, cluster + 16), indices = get32(m, cluster + 24);
    if (n == 0 || count - 1u >= 256u || is_slow_n(from, 0x18000) || is_slow_n(indices, 2 * n) || is_slow_n(keys, 12 * count) || is_slow_n(weights, 4 * count))
        return false;
    uint32_t last = 0;
    for (uint32_t i = 0; i < n; ++i) last = std::max(last, half(m, indices + 2 * i));
    const uint32_t size = 12 * last + 12;
    if (is_slow_n(to, size) || !disjoint(to, size, indices, 2 * n) || !disjoint(to, size, keys, 12 * count) || !disjoint(to, size, weights, 4 * count) ||
        !disjoint(to, size, from, 0x18000) || !disjoint(to, size, sp - 48, 48))
        return false;
    struct Key {
        F4 weight;
        uint32_t list;
    };
    Key key[256];
    for (uint32_t k = 0; k < count; ++k) {
        key[k] = {set4(float_at(m, weights + 4 * k)), get32(m, keys + 12 * k + 4)};
        if (is_slow_n(key[k].list, 2 * n) || !disjoint(to, size, key[k].list, 2 * n)) return false;
    }
    // What the original sums from, and turns signs with (its own constants: 0, and 1 and -1).
    const uint32_t zero = get32(m, c.r[2] - 31180), plus = get32(m, c.r[2] - 31188), minus = get32(m, c.r[2] - 31184);
    if (zero != 0 || plus != 0x3F800000u || minus != 0xBF800000u) return false;
    for (uint32_t i = 0; i < n; ++i) std::memset(m.base + to + 12 * half(m, indices + 2 * i), 0, 12);
    Ordinary ok;
    F4 turned = set4(0.0f), sum = turned;
    uint32_t index = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t at = to + 12 * half(m, indices + 2 * i);
        sum = vec(m, at, 0.0f);
        for (uint32_t k = 0; k < count; ++k) {
            index = half(m, key[k].list + 2 * i);
            turned = turn(vec(m, from + 12 * (index & 0x1FFF), 0.0f), index);
            sum = fma(turned, key[k].weight, sum);
            ok.last(turned), ok.last(sum);
        }
        put_pair(m, at, sum);
        put_word(m, at + 8, first(lane<2>(sum)));
    }
    if (!ok.all()) [[unlikely]] return false;
    put32(m, sp - 48, sp), put32(m, sp - 40, plus), put32(m, sp - 36, minus);
    for (uint32_t r = 26; r < 32; ++r) put32(m, sp - 24 + 4 * (r - 26), c.r[r]);
    const auto both = [&](unsigned f, F4 v) { leave_one<kRead>(c, f, first(v), first(v)); };
    both(0, lane<2>(sum)), both(1, key[count - 1].weight);
    both(2, set4((index & 0x2000) ? -1.0f : 1.0f)), both(3, set4((index & 0x4000) ? -1.0f : 1.0f));
    both(4, turned), both(5, lane<1>(turned)), both(6, lane<2>(turned));
    c.r[0] = from, c.r[3] = n, c.r[4] = to, c.r[8] = n, c.r[9] = count, c.r[10] = n, c.r[11] = count, c.r[12] = count;
    c.ctr = 0, c.xer_ca = 0;
    c.cr = (c.cr & 0x0FFFFFFFu) | (2u | (c.xer_so & 1u)) << 28;
    return true;
}

// J3DGetKeyFrameInterpolation<s>(frame, table, keys): the keys around the frame, and the cubic
// between them. A frame before the first key or after the last is the original's (two compares).
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_key_frame_s16(Cpu& c) {
    using namespace native;
    const uint32_t table = c.r[3], sp = c.r[1];
    uint32_t keys = c.r[4];
    float frame;
    // (GQR5: signed halves, no scale)
    if (!fused_here() || (c.gqr[5] & 0x3F070000u) != 0x00070000u || !argument(c.ps0[1], frame) || is_slow_n(table, 6) || is_slow(sp)) return false;
    const Mem m{c.mem, c};
    uint32_t n = half(m, table);
    const uint32_t halves = half(m, table + 4) ? 4 : 3, size = n * 2 * halves;
    if (n < 2 || is_slow_n(keys, size)) return false;
    if (!(frame >= static_cast<float>(half_signed(m, keys))) || static_cast<float>(half_signed(m, keys + size - 2 * halves)) <= frame) return false;
    // The last key at or before the frame. Keys are whole numbers: compare with the frame's floor.
    int32_t whole = static_cast<int32_t>(frame);
    whole -= static_cast<float>(whole) > frame;
    uint32_t middle, offset;
    int32_t at;
    do {
        middle = n >> 1;
        offset = middle * 2 * halves;
        at = half_signed(m, keys + offset);
        const bool after = whole >= at;
        keys += after ? offset : 0;
        n = after ? n - middle : middle;
    } while (n > 1);
    const auto number = [&](uint32_t k) { return set4(static_cast<float>(half_signed(m, keys + 2 * k))); };
    const F4 one = set4(1.0f);
    const F4 t0 = number(0), t1 = number(halves), v0 = number(1), v1 = number(halves + 1), in = number(halves + 2), out = number(halves - 1);
    const F4 length = sub(t1, t0), since = sub(set4(frame), t0), rise = sub(v1, v0);
    const F4 t = div(since, length), tt = mul(t, t);
    const F4 a = fma(in, length, v0), b = flip4(fms(length, out, rise));  // (-(x - y): a zero comes out negative)
    const F4 d = sub(a, v1), e = sub(d, b), cubic = mul(tt, e);
    const F4 g = fma(length, out, cubic), h = fma(g, t, v0), i = fma(b, tt, h), r = sub(i, cubic);
    Ordinary ok;
    ok.last(firsts(length, since, rise, t)), ok.last(firsts(tt, a, b, d)), ok.last(firsts(e, cubic, g, h)), ok.last(firsts(i, r, r, r));
    if (!ok.all()) [[unlikely]] return false;
    const auto store = [&](unsigned f, F4 v) { leave_one<kRead>(c, f, firsts(v, v, v, v)); };
    store(0, cubic), store(1, r), store(2, tt), store(3, t), store(4, b), store(5, length);
    leave_one<kRead>(c, 6, firsts(v1, one, one, one)), leave_one<kRead>(c, 7, firsts(v0, one, one, one));
    const uint32_t biased = static_cast<uint32_t>(at) ^ 0x80000000u;
    put32(m, sp - 16, sp), put32(m, sp - 8, 0x43300000u), put32(m, sp - 4, biased);
    c.r[0] = biased, c.r[3] = offset, c.r[4] = keys, c.r[5] = 0x43300000u, c.r[6] = n, c.r[7] = middle;
    c.cr = (c.cr & 0x0FFFFFFFu) | (2u | (c.xer_so & 1u)) << 28;
    return true;
}

// JASCalc::imixcopy(left, right, both, count)
inline bool try_native_interleave(Cpu& c) {
    const uint32_t a = c.r[3], b = c.r[4], to = c.r[5], n = c.r[6];
    if (n - 1u >= 0x4000u || poll_due() || is_slow_n(a, 2 * n) || is_slow_n(b, 2 * n) || is_slow_n(to, 4 * n)) return false;
    if (!native::disjoint(to, 4 * n, a, 2 * n) || !native::disjoint(to, 4 * n, b, 2 * n)) return false;
    const uint8_t *x = c.mem + a, *y = c.mem + b;
    uint8_t* z = c.mem + to;
    uint32_t k = 0;
    for (; k + 8 <= n; k += 8, x += 16, y += 16, z += 32) {
#if QILIN_PS_IMPL == 1
        const __m128i p = _mm_loadu_si128(reinterpret_cast<const __m128i*>(x)), q = _mm_loadu_si128(reinterpret_cast<const __m128i*>(y));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(z), _mm_unpacklo_epi16(p, q));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(z + 16), _mm_unpackhi_epi16(p, q));
#else
        const uint16x8_t p = vreinterpretq_u16_u8(vld1q_u8(x)), q = vreinterpretq_u16_u8(vld1q_u8(y));
        vst1q_u8(z, vreinterpretq_u8_u16(vzip1q_u16(p, q)));
        vst1q_u8(z + 16, vreinterpretq_u8_u16(vzip2q_u16(p, q)));
#endif
    }
    for (; k < n; ++k, x += 2, y += 2, z += 4) std::memcpy(z, x, 2), std::memcpy(z + 2, y, 2);
    const Mem m{c.mem, c};
    c.r[7] = static_cast<uint32_t>(native::half_signed(m, a + 2 * n - 2)), c.r[0] = static_cast<uint32_t>(native::half_signed(m, b + 2 * n - 2));
    c.r[3] = a + 2 * n, c.r[4] = b + 2 * n, c.r[5] = to + 4 * n, c.r[6] = n & 7;
    c.ctr = 0;
    c.cr = (c.cr & 0x0FFFFFFFu) | (((n >> 3) && (n & 7) ? 4u : 2u) | (c.xer_so & 1u)) << 28;
    return true;
}
#else
QILIN_NO_NATIVE(try_native_deform_positions)
QILIN_NO_NATIVE(try_native_key_frame_s16)
QILIN_NO_NATIVE(try_native_interleave)
#endif

}  // namespace qilin::rt
