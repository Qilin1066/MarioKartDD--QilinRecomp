// The SDK's and J3D's matrix and vector routines, natively: four lanes at a time where the lifted
// original works on paired singles, and one test for the whole routine where the original's
// helpers test every result.
//
// Each leaves the guest's memory and registers bit for bit as the original does, every FPR half it
// writes included. That holds because the lanes are the same operations on the same operands
// (IEEE single precision, one rounding each), and the console differs from the host only where a
// result isn't ordinary (fp::ordinary: a NaN, an infinity, or at or below the smallest normal
// single). `Ordinary` below finds those over the whole routine; then nothing has been written yet,
// the routine says no, and the lifted original does it all. The same for what the native forms
// don't take on: a GQR0 that isn't floats, an address in the slow range, matrices that overlap
// where the order of the original's loads and stores would show.
//
// Checked against the reference interpreter running the original (qilin_game_difftest --natives).
#pragma once

#include "qilin/rt/native_vec.hpp"

namespace qilin::rt {

#if defined(QILIN_NATIVE_VEC)
namespace native {

// One float of the guest's.
QILIN_INLINE float float_at(Mem m, uint32_t a) { return readf32_stack(m, a); }

// ---- guest rows: four big-endian floats as one vector
#if QILIN_PS_IMPL == 1
QILIN_INLINE __m128i swap4(__m128i x) {
#if defined(__SSSE3__) || defined(__AVX__) || (defined(_MSC_VER) && !defined(__clang__))  // (a CPU with FMA has it)
    return _mm_shuffle_epi8(x, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
#else
    x = _mm_or_si128(_mm_slli_epi16(x, 8), _mm_srli_epi16(x, 8));
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(x, 0xB1), 0xB1);
#endif
}
QILIN_INLINE F4 row(Mem m, uint32_t a) { return _mm_castsi128_ps(swap4(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m.base + a)))); }
QILIN_INLINE void put_row(Mem m, uint32_t a, F4 v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(m.base + a), swap4(_mm_castps_si128(v))); }
template <int N>
QILIN_INLINE F4 lane(F4 v) { return _mm_shuffle_ps(v, v, N * 0x55); }
// Lanes 0 and 1 of a, 2 and 3 of b.
QILIN_INLINE F4 low_high(F4 a, F4 b) { return _mm_castpd_ps(_mm_move_sd(_mm_castps_pd(b), _mm_castps_pd(a))); }
QILIN_INLINE F4 high_high(F4 a, F4 b) { return _mm_movehl_ps(b, a); }  // lanes 2 and 3 of a, then of b
QILIN_INLINE F4 low_low(F4 a, F4 b) { return _mm_movelh_ps(a, b); }
QILIN_INLINE F4 high_low(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0x4E); }  // lanes 2 and 3 of a, 0 and 1 of b
QILIN_INLINE F4 swap_pairs(F4 v) { return _mm_shuffle_ps(v, v, 0xB1); }      // 1 0 3 2
QILIN_INLINE F4 evens(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0x88); }     // a0 a2 b0 b2
QILIN_INLINE F4 odds(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0xDD); }      // a1 a3 b1 b3
QILIN_INLINE F4 make_turned(F4 v) { return _mm_shuffle_ps(v, v, 0x03); }              // lane 3, then lane 0 (and two that don't count)
QILIN_INLINE F4 low_high_of(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0x44 | 0xA0); }  // a0 a1 b2 b3
QILIN_INLINE F4 blend_odd(F4 a, F4 b) {                                               // b0 a1 b2 a3
    const F4 odd = _mm_castsi128_ps(_mm_setr_epi32(0, -1, 0, -1));
    return _mm_or_ps(_mm_and_ps(odd, a), _mm_andnot_ps(odd, b));
}
QILIN_INLINE F4 first_and_last(F4 v) { return _mm_shuffle_ps(v, v, 0xEC); }  // v0 v3
QILIN_INLINE F4 make4(float a, float b, float c, float d) { return _mm_setr_ps(a, b, c, d); }
QILIN_INLINE float first(F4 v) { return _mm_cvtss_f32(v); }
QILIN_INLINE F4 flip4(F4 v) { return neg4(v); }  // the sign bit, whatever the lane holds
// Two floats and no more (lanes 2 and 3: 0), and three (lane 3: `fourth`).
QILIN_INLINE F4 pair(Mem m, uint32_t a) { return _mm_castsi128_ps(swap4(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(m.base + a)))); }
QILIN_INLINE F4 vec(Mem m, uint32_t a, float fourth) { return _mm_movelh_ps(pair(m, a), _mm_unpacklo_ps(_mm_set_ss(float_at(m, a + 8)), _mm_set_ss(fourth))); }
QILIN_INLINE void put_pair(Mem m, uint32_t a, F4 v) { _mm_storel_epi64(reinterpret_cast<__m128i*>(m.base + a), swap4(_mm_castps_si128(v))); }

// Whether every result noted is one the console gives too (fp::ordinary). Twice the bits drops the
// sign; less one makes a zero the largest number there is. An infinity or a NaN goes on into
// whatever it is added or multiplied to, so only the last results of a chain need `last`.
struct Ordinary {
#if defined(QILIN_PS_SSE41)
    __m128i low = _mm_set1_epi32(-1), high = _mm_setzero_si128();
    QILIN_INLINE void mid(F4 r) {
        const __m128i b = _mm_castps_si128(r);
        low = _mm_min_epu32(low, _mm_add_epi32(_mm_add_epi32(b, b), _mm_set1_epi32(-1)));
    }
    QILIN_INLINE void last(F4 r) {
        const __m128i b = _mm_castps_si128(r), u = _mm_add_epi32(b, b);
        low = _mm_min_epu32(low, _mm_add_epi32(u, _mm_set1_epi32(-1)));
        high = _mm_max_epu32(high, u);
    }
    QILIN_INLINE bool all() const {
        const __m128i few = _mm_cmpeq_epi32(_mm_max_epu32(low, _mm_set1_epi32(0x01000001)), low);           // low >= 0x01000001
        const __m128i many = _mm_cmpeq_epi32(_mm_min_epu32(high, _mm_set1_epi32(static_cast<int>(0xFEFFFFFFu))), high);
        return _mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(few, many))) == 15;
    }
#else
    __m128i bad = _mm_setzero_si128();
    QILIN_INLINE void mid(F4 r) { last(r); }
    QILIN_INLINE void last(F4 r) {
        const __m128i b = _mm_castps_si128(r), u = _mm_add_epi32(b, b);
        const __m128i odd = _mm_cmpgt_epi32(_mm_add_epi32(u, _mm_set1_epi32(0x7EFFFFFE)), _mm_set1_epi32(0x7DFFFFFC));
        bad = _mm_or_si128(bad, _mm_andnot_si128(_mm_cmpeq_epi32(u, _mm_setzero_si128()), odd));
    }
    QILIN_INLINE bool all() const { return _mm_movemask_ps(_mm_castsi128_ps(bad)) == 0; }
#endif
};
// FPRs n and n + 1 from a row (ps0, ps1, ps0, ps1), as the Cpu keeps them. No NaN: the host's
// conversion would quiet a signalling one.
QILIN_INLINE void put_two(Cpu& c, unsigned n, F4 v) {
    const F4 s = _mm_shuffle_ps(v, v, 0xD8);
#if defined(QILIN_NATIVE_AVX2)
    const __m256d d = _mm256_cvtps_pd(s);
    _mm_storeu_pd(&c.ps0[n], _mm256_castpd256_pd128(d));
    _mm_storeu_pd(&c.ps1[n], _mm256_extractf128_pd(d, 1));
#else
    _mm_storeu_pd(&c.ps0[n], _mm_cvtps_pd(s));
    _mm_storeu_pd(&c.ps1[n], _mm_cvtps_pd(_mm_movehl_ps(s, s)));
#endif
}
#else
QILIN_INLINE F4 row(Mem m, uint32_t a) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(m.base + a))); }
QILIN_INLINE void put_row(Mem m, uint32_t a, F4 v) { vst1q_u8(m.base + a, vrev32q_u8(vreinterpretq_u8_f32(v))); }
template <int N>
QILIN_INLINE F4 lane(F4 v) { return vdupq_laneq_f32(v, N); }
QILIN_INLINE F4 low_high(F4 a, F4 b) { return vcombine_f32(vget_low_f32(a), vget_high_f32(b)); }
QILIN_INLINE F4 high_high(F4 a, F4 b) { return vcombine_f32(vget_high_f32(a), vget_high_f32(b)); }
QILIN_INLINE F4 low_low(F4 a, F4 b) { return vcombine_f32(vget_low_f32(a), vget_low_f32(b)); }
QILIN_INLINE F4 high_low(F4 a, F4 b) { return vextq_f32(a, b, 2); }
QILIN_INLINE F4 swap_pairs(F4 v) { return vrev64q_f32(v); }
QILIN_INLINE F4 evens(F4 a, F4 b) { return vuzp1q_f32(a, b); }
QILIN_INLINE F4 odds(F4 a, F4 b) { return vuzp2q_f32(a, b); }
QILIN_INLINE F4 make_turned(F4 v) { return vcombine_f32(vext_f32(vget_high_f32(v), vget_low_f32(v), 1), vget_low_f32(v)); }
QILIN_INLINE F4 low_high_of(F4 a, F4 b) { return low_high(a, b); }
QILIN_INLINE F4 blend_odd(F4 a, F4 b) {
    static constexpr uint32_t kOdd[4] = {0, 0xFFFFFFFFu, 0, 0xFFFFFFFFu};
    return vbslq_f32(vld1q_u32(kOdd), a, b);
}
QILIN_INLINE F4 first_and_last(F4 v) { return vcombine_f32(vset_lane_f32(vgetq_lane_f32(v, 3), vget_low_f32(v), 1), vget_low_f32(v)); }
QILIN_INLINE F4 make4(float a, float b, float c, float d) { return vcombine_f32(ps::make(a, b), ps::make(c, d)); }
QILIN_INLINE float first(F4 v) { return vgetq_lane_f32(v, 0); }
QILIN_INLINE F4 flip4(F4 v) { return vnegq_f32(v); }
QILIN_INLINE F4 pair(Mem m, uint32_t a) { return vcombine_f32(vreinterpret_f32_u8(vrev32_u8(vld1_u8(m.base + a))), vdup_n_f32(0.0f)); }
QILIN_INLINE F4 vec(Mem m, uint32_t a, float fourth) {
    // (The third by its own lane load, turned with the others.)
    float third;
    std::memcpy(&third, m.base + a + 8, 4);
    const F4 v = vcombine_f32(vreinterpret_f32_u8(vld1_u8(m.base + a)), vset_lane_f32(third, vdup_n_f32(0.0f), 0));
    return vsetq_lane_f32(fourth, vreinterpretq_f32_u8(vrev32q_u8(vreinterpretq_u8_f32(v))), 3);
}
QILIN_INLINE void put_pair(Mem m, uint32_t a, F4 v) { vst1_u8(m.base + a, vrev32_u8(vreinterpret_u8_f32(vget_low_f32(v)))); }
struct Ordinary {
    uint32x4_t low = vdupq_n_u32(0xFFFFFFFFu), high = vdupq_n_u32(0);
    QILIN_INLINE void mid(F4 r) { low = vminq_u32(low, vsubq_u32(vshlq_n_u32(vreinterpretq_u32_f32(r), 1), vdupq_n_u32(1))); }
    QILIN_INLINE void last(F4 r) {
        const uint32x4_t u = vshlq_n_u32(vreinterpretq_u32_f32(r), 1);
        low = vminq_u32(low, vsubq_u32(u, vdupq_n_u32(1)));
        high = vmaxq_u32(high, u);
    }
    // (`high` is even, twice a float's bits: below 0xFF000000 is its complement being 0x01000001 or more, so
    // one smallest lane answers for both.)
    QILIN_INLINE bool all() const { return vminvq_u32(vminq_u32(low, vmvnq_u32(high))) >= 0x01000001u; }
};
QILIN_INLINE void put_two(Cpu& c, unsigned n, F4 v) {
    vst1q_f64(&c.ps0[n], vcvt_f64_f32(vget_low_f32(vuzp1q_f32(v, v))));
    vst1q_f64(&c.ps1[n], vcvt_f64_f32(vget_low_f32(vuzp2q_f32(v, v))));
}
#endif
// One FPR of two different halves, or of the same.
QILIN_INLINE void put_one(Cpu& c, unsigned n, float ps0, float ps1) {
    c.ps0[n] = static_cast<double>(ps0);
    c.ps1[n] = static_cast<double>(ps1);
}
QILIN_INLINE void put_one(Cpu& c, unsigned n, F4 v) {  // (lanes 0 and 1)
#if QILIN_PS_IMPL == 1
    const __m128d d = _mm_cvtps_pd(v);
    _mm_storel_pd(&c.ps0[n], d);
    _mm_storeh_pd(&c.ps1[n], d);
#else
    const float64x2_t d = vcvt_f64_f32(vget_low_f32(v));
    vst1q_lane_f64(&c.ps0[n], d, 0);
    vst1q_lane_f64(&c.ps1[n], d, 1);
#endif
}
// The same where something may still read it: `kRead` has a bit for each half of the FPRs that a caller may read once
// the routine is back (ps0 from bit 0, ps1 from 32), as the lifter's liveness has it. Of the 28 halves PSMTXConcat
// leaves, that is ten.
constexpr bool half_read(uint64_t read, unsigned n, bool second) { return (read >> (second ? 32 + n : n) & 1) != 0; }
template <uint64_t kRead>
QILIN_INLINE void leave_two(Cpu& c, unsigned n, F4 v) {
    const bool ps0 = (kRead >> n & 3) != 0, ps1 = (kRead >> (32 + n) & 3) != 0;
    if (ps0 && ps1) return put_two(c, n, v);
#if QILIN_PS_IMPL == 1
    if (ps0) _mm_storeu_pd(&c.ps0[n], _mm_cvtps_pd(_mm_shuffle_ps(v, v, 0x88)));
    if (ps1) _mm_storeu_pd(&c.ps1[n], _mm_cvtps_pd(_mm_shuffle_ps(v, v, 0xDD)));
#else
    if (ps0) vst1q_f64(&c.ps0[n], vcvt_f64_f32(vget_low_f32(vuzp1q_f32(v, v))));
    if (ps1) vst1q_f64(&c.ps1[n], vcvt_f64_f32(vget_low_f32(vuzp2q_f32(v, v))));
#endif
}
template <uint64_t kRead>
QILIN_INLINE void leave_one(Cpu& c, unsigned n, F4 v) {
    if ((kRead >> n & 0x100000001ull) != 0) put_one(c, n, v);
}
template <uint64_t kRead>
QILIN_INLINE void leave_one(Cpu& c, unsigned n, float ps0, float ps1) {
    if ((kRead >> n & 0x100000001ull) != 0) put_one(c, n, ps0, ps1);
}
QILIN_INLINE void put_word(Mem m, uint32_t a, float f) { writef32_stack(m, a, f); }
// An FPR a caller left, as the float the routine takes it for; false where that isn't exactly what it holds.
QILIN_INLINE bool argument(double d, float& f) {
    f = static_cast<float>(d);
    return static_cast<double>(f) == d;  // (false for a NaN)
}
// Whether a write of `size` bytes at `to` leaves alone what the original still has to read at `from`
// when it copies upwards piece by piece.
QILIN_INLINE bool apart(uint32_t to, uint32_t from, uint32_t size) { return to - from - 1u >= size - 1u; }
QILIN_INLINE bool gqr0_floats(const Cpu& c) { return (c.gqr[0] & 0x00070007u) == 0; }

struct Rows {
    F4 r[3];
};
QILIN_INLINE Rows rows(Mem m, uint32_t a) { return {{row(m, a), row(m, a + 16), row(m, a + 32)}}; }
// One row of a * b for 3x4 matrices: `unit` is (_, _, 0, 1), which takes the translation in.
QILIN_INLINE F4 product_row(F4 a, const Rows& b, F4 unit, Ordinary& ok) {
    const F4 p = mul(b.r[0], lane<0>(a));
    const F4 q = fma(b.r[1], lane<1>(a), p);
    const F4 s = fma(b.r[2], lane<2>(a), q);
    const F4 t = low_high(s, fma(unit, lane<3>(a), s));
    ok.mid(p), ok.mid(q), ok.mid(s), ok.last(t);
    return t;
}
// What PSMTXConcat's body leaves in f0 to f13, and in the second halves of the three registers it
// saves only the first of.
template <uint64_t kRead>
QILIN_INLINE void leave_concat(Cpu& c, const Rows& a, const Rows& b, const Rows& r, float unit1) {
    leave_two<kRead>(c, 0, high_high(r.r[2], a.r[0]));
    leave_two<kRead>(c, 2, low_high(r.r[2], a.r[1]));
    leave_two<kRead>(c, 4, a.r[2]);
    leave_two<kRead>(c, 6, b.r[0]), leave_two<kRead>(c, 8, b.r[1]), leave_two<kRead>(c, 10, b.r[2]);
    leave_two<kRead>(c, 12, r.r[0]);
    if constexpr ((kRead >> 32 & 0xC000u) != 0) {
        const F4 rest = odds(r.r[1], r.r[1]);
#if QILIN_PS_IMPL == 1
        _mm_storeu_pd(&c.ps1[14], _mm_cvtps_pd(rest));
#else
        vst1q_f64(&c.ps1[14], vcvt_f64_f32(vget_low_f32(rest)));
#endif
    }
    if constexpr (half_read(kRead, 31, true)) c.ps1[31] = static_cast<double>(unit1);
}
// The frame PSMTXConcat's prologue writes: r1, and the three registers it saves.
QILIN_INLINE void concat_frame(Cpu& c, Mem m) {
    const uint32_t sp = c.r[1];
    put32(m, sp - 64, sp);
    write64_stack(m, sp - 56, fp::bits(c.ps0[14]));
    write64_stack(m, sp - 48, fp::bits(c.ps0[15]));
    write64_stack(m, sp - 24, fp::bits(c.ps0[31]));
}

}  // namespace native

// PSMTXCopy(src, dst)
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_copy(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    Ordinary ok;
    ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]);
    if (!ok.all()) [[unlikely]] return false;
    std::memmove(m.base + dst, m.base + src, 48);
    leave_two<kRead>(c, 0, a.r[0]), leave_two<kRead>(c, 2, a.r[1]), leave_two<kRead>(c, 4, a.r[2]);
    return true;
}

// PSMTXConcat(a, b, ab); `unit_at` is where this build has the routine's (0, 1).
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_concat(Cpu& c, uint32_t unit_at) {
    using namespace native;
    const uint32_t pa = c.r[3], pb = c.r[4], pr = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pa, 48) || is_slow_n(pb, 48) || is_slow_n(pr, 48) || !fused_here()) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pa), b = rows(m, pb);
    const F4 unit = row(m, unit_at - 8);
    Ordinary ok;
    const Rows r{{product_row(a.r[0], b, unit, ok), product_row(a.r[1], b, unit, ok), product_row(a.r[2], b, unit, ok)}};
    if (!ok.all()) [[unlikely]] return false;
    concat_frame(c, m);
    put_row(m, pr, r.r[0]), put_row(m, pr + 16, r.r[1]), put_row(m, pr + 32, r.r[2]);
    leave_concat<kRead>(c, a, b, r, float_at(m, unit_at + 4));
    c.r[6] = unit_at;
    return true;
}

// J3DPSMtxArrayConcat(a, b[], ab[], count): `a` times each of an array of matrices.
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_mtx_array_concat(Cpu& c, uint32_t unit_at) {
    using namespace native;
    const uint32_t pa = c.r[3], pb = c.r[4], pr = c.r[5], n = c.r[6], size = 48 * n;
    if (n - 1u >= 256u || !gqr0_floats(c) || !fused_here() || poll_due()) return false;
    if (is_slow_n(pa, 48) || is_slow_n(pb, size) || is_slow_n(pr, size)) return false;
    // Apart from both, so that where a result isn't ordinary the original can still start over: what
    // is written by then it writes again. (It also reads `a` anew for every matrix.)
    if (pr - pa + (size - 1) < size + 47 || pr - pb + (size - 1) < 2 * size - 1) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pa);
    const F4 unit = row(m, unit_at - 8);
    Rows b, r;
    for (uint32_t at = 0; at < size; at += 48) {
        b = rows(m, pb + at);
        Ordinary ok;
        r = Rows{{product_row(a.r[0], b, unit, ok), product_row(a.r[1], b, unit, ok), product_row(a.r[2], b, unit, ok)}};
        if (!ok.all()) [[unlikely]] return false;
        put_row(m, pr + at, r.r[0]), put_row(m, pr + at + 16, r.r[1]), put_row(m, pr + at + 32, r.r[2]);
    }
    concat_frame(c, m);
    leave_concat<kRead>(c, a, b, r, float_at(m, unit_at + 4));
    c.r[4] = pb + size - 8, c.r[5] = pr + size - 8, c.r[7] = unit_at;
    c.ctr = 0;
    return true;
}

// PSMTXScaleApply(src, dst, x, y, z): a scale in front of a matrix.
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_scale_apply(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    float x, y, z;
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    if (!argument(c.ps0[1], x) || !argument(c.ps0[2], y) || !argument(c.ps0[3], z)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    const Rows r{{mul(a.r[0], set4(x)), mul(a.r[1], set4(y)), mul(a.r[2], set4(z))}};
    Ordinary ok;
    ok.last(r.r[0]), ok.last(r.r[1]), ok.last(r.r[2]), ok.last(make4(x, y, z, 0.0f));
    if (!ok.all()) [[unlikely]] return false;
    put_row(m, dst, r.r[0]), put_row(m, dst + 16, r.r[1]), put_row(m, dst + 32, r.r[2]);
    leave_one<kRead>(c, 1, x, x), leave_one<kRead>(c, 3, z, z);
    leave_two<kRead>(c, 4, r.r[0]), leave_two<kRead>(c, 6, r.r[1]);
    leave_one<kRead>(c, 8, r.r[2]), leave_one<kRead>(c, 2, high_high(r.r[2], r.r[2]));
    return true;
}

// PSMTXTransApply(src, dst, x, y, z): a translation in front of a matrix.
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_trans_apply(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    float x, y, z;
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    if (!argument(c.ps0[1], x) || !argument(c.ps0[2], y) || !argument(c.ps0[3], z)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    const F4 by = make4(x, y, z, 0.0f);
    const F4 moved = add(make4(float_at(m, src + 12), float_at(m, src + 28), float_at(m, src + 44), 0.0f), by);
    Ordinary ok;
    ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]), ok.last(moved), ok.last(by);
    if (!ok.all()) [[unlikely]] return false;
    std::memmove(m.base + dst, m.base + src, 48);
    const float mx = first(moved), my = first(lane<1>(moved)), mz = first(lane<2>(moved));
    put_word(m, dst + 12, mx), put_word(m, dst + 28, my), put_word(m, dst + 44, mz);
    leave_one<kRead>(c, 1, x, x), leave_one<kRead>(c, 2, y, y), leave_one<kRead>(c, 3, z, z);
    leave_two<kRead>(c, 4, a.r[0]), leave_two<kRead>(c, 6, a.r[1]);
    leave_one<kRead>(c, 9, a.r[2]), leave_one<kRead>(c, 8, high_high(a.r[2], a.r[2]));
    if constexpr ((kRead >> 32 & 0x1A0u) != 0) c.ps1[5] = static_cast<double>(mx), c.ps1[7] = static_cast<double>(my), c.ps1[8] = static_cast<double>(mz);
    return true;
}

namespace native {
// The cofactors both inversions start from, and the determinant. By the register that holds each in
// the original: x is f11 and f13, y f12 and f10, z f9 and f8, two lanes each.
struct Cofactors {
    F4 f01, f23, f45;  // f0 to f5 as loaded: (a00, 1), (a01, a02) and so on down the rows
    F4 x, y, z;
    F4 det;  // f7
};
QILIN_INLINE Cofactors cofactors(Mem m, uint32_t p, Ordinary& ok) {
    Cofactors k;
    const F4 ones = set4(1.0f);
    const F4 r0 = row(m, p), r1 = row(m, p + 16), r2 = row(m, p + 32);
#if QILIN_PS_IMPL == 1
    const auto split = [&](F4 r) { return _mm_shuffle_ps(_mm_unpacklo_ps(r, ones), r, 0x94); };  // r0 1 r1 r2
#else
    const auto split = [&](F4 r) { return vcombine_f32(vset_lane_f32(1.0f, vget_low_f32(r), 1), vget_low_f32(vextq_f32(r, r, 1))); };
#endif
    (void)ones;
    k.f01 = split(r0), k.f23 = split(r1), k.f45 = split(r2);
    // f6, f7 and f8 at first: (a02, a00), (a12, a10), (a22, a20)
    const F4 s6 = make_turned(k.f01), s7 = make_turned(k.f23), s8 = make_turned(k.f45);
    const F4 px = mul(high_high(k.f23, k.f45), low_low(s6, s7));
    k.x = fms(high_high(k.f01, k.f23), low_low(s7, s8), px);
    const F4 py = mul(high_high(k.f01, k.f23), low_low(s8, k.f45));
    k.y = fms(high_low(k.f45, k.f23), low_high_of(s6, k.f45), py);
    const F4 pz = mul(low_high(k.f01, k.f01), high_low(k.f45, k.f23));
    k.z = fms(high_low(k.f01, k.f01), low_high(k.f45, k.f23), pz);
    ok.mid(px), ok.mid(py), ok.mid(pz), ok.mid(k.x), ok.mid(k.y), ok.mid(k.z);
    const F4 d0 = mul(k.f01, high_high(k.x, k.x)), d1 = fma(k.f23, k.y, d0);
    k.det = fma(k.f45, k.x, d1);
    k.det = low_low(k.det, k.det);
    ok.mid(low_low(d0, d1)), ok.last(k.det);
    return k;
}
// The inverse of a 3x4 matrix, and what the original has in its registers at the end: false where it
// isn't ordinary, or has none.
struct Inverse {
    Rows r;
    F4 x, y, z, u, b, by;  // (f13 f12 f11 f6, and so on: put_two in try_native_mtx_inverse)
    float a03, a13, a23, det;
};
QILIN_INLINE bool invert(Mem m, uint32_t src, Inverse& v) {
    Ordinary ok;
    const Cofactors k = cofactors(m, src, ok);
    v.det = first(k.det);
    if (v.det == 0.0f) [[unlikely]] return false;
    // The reciprocal: the estimate, and one step of Newton's (its last
    // subtraction the other way about and negated, as the original's: a zero's sign is that way's).
    const F4 e = set4(fp::res_s(v.det)), twice = add(e, e), square = mul(e, e);
    v.by = flip4(fms(k.det, square, twice));
    const F4 by = lane<0>(v.by);
    ok.mid(twice), ok.mid(square), ok.last(v.by);
    const F4 x = mul(k.x, by), y = mul(k.y, by), z = mul(k.z, by);
    v.a03 = float_at(m, src + 12), v.a13 = float_at(m, src + 28), v.a23 = float_at(m, src + 44);
    // f6 and f7: the translation back, by f13 f12 f11 and by f10 f9 f8
    const F4 u0 = mul(high_high(x, y), set4(v.a03)), u1 = fma(low_low(y, z), set4(v.a13), u0);
    const F4 u2 = fma(low_high(x, z), set4(v.a23), u1), u = flip4(u2);
    ok.last(x), ok.last(y), ok.last(z), ok.mid(u0), ok.mid(u1), ok.last(u2);
    ok.last(make4(v.a03, v.a13, v.a23, 0.0f));
    // Rows 0 and 1 of the result are columns of f13, f12, f11 and f6
#if QILIN_PS_IMPL == 1
    const F4 a = _mm_unpacklo_ps(high_high(x, x), y);     // f13.0 f12.0 f13.1 f12.1
    v.b = _mm_unpacklo_ps(x, u);                          // f11.0 f6.0 f11.1 f6.1
#else
    const F4 a = vzip1q_f32(high_high(x, x), y);
    v.b = vzip1q_f32(x, u);
#endif
    v.r.r[0] = low_low(a, v.b), v.r.r[1] = high_high(a, v.b);
    v.r.r[2] = evens(high_low(y, z), high_high(z, u));  // f10.0 f9.0 f8.0 f7.0
    v.x = x, v.y = y, v.z = z, v.u = u;
    return ok.all();
}
}  // namespace native

// PSMTXInverse(src, inv)
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_mtx_inverse(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !fused_here()) return false;
    const Mem m{c.mem, c};
    Inverse v;
    if (!invert(m, src, v)) [[unlikely]] return false;
    put_row(m, dst, v.r.r[0]), put_row(m, dst + 16, v.r.r[1]), put_row(m, dst + 32, v.r.r[2]);
    leave_one<kRead>(c, 0, v.by);
    leave_one<kRead>(c, 1, v.a03, v.a03), leave_one<kRead>(c, 2, v.a13, v.a13), leave_one<kRead>(c, 3, v.a23, v.a23);
    leave_two<kRead>(c, 4, high_low(v.b, v.b)), leave_two<kRead>(c, 6, v.u);
    leave_two<kRead>(c, 8, high_low(v.z, v.z)), leave_two<kRead>(c, 10, high_low(v.y, v.x)), leave_two<kRead>(c, 12, low_high(v.y, v.x));
    c.cr = (c.cr & 0x0FFFFFFFu) | (v.det < 0.0f ? 8u : 4u) << 28;
    c.r[3] = 1;
    return true;
}

// J3DPSCalcInverseTranspose(src, dst): the 3x3 part's inverse, transposed (normals).
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_inverse_transpose(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 36) || !fused_here()) return false;
    const Mem m{c.mem, c};
    Ordinary ok;
    const Cofactors k = cofactors(m, src, ok);
    const float det = first(k.det);
    if (det == 0.0f) [[unlikely]] return false;
    const F4 e = set4(fp::res_s(det)), twice0 = add(e, e), square0 = mul(e, e);
    const F4 i0 = flip4(fms(k.det, square0, twice0)), twice = add(i0, i0), square = mul(i0, i0);
    const F4 inverse = flip4(fms(k.det, square, twice)), by = lane<0>(inverse);
    ok.mid(twice0), ok.mid(square0), ok.mid(i0), ok.last(twice), ok.last(square), ok.last(inverse);
    const F4 x = mul(k.x, by), y = mul(k.y, by), z = mul(k.z, by);
    ok.last(x), ok.last(y), ok.last(z);
    if (!ok.all()) [[unlikely]] return false;
    put_pair(m, dst, high_high(x, x)), put_word(m, dst + 8, first(high_high(y, y)));
    put_pair(m, dst + 12, y), put_word(m, dst + 20, first(z));
    put_pair(m, dst + 24, x), put_word(m, dst + 32, first(high_high(z, z)));
    leave_one<kRead>(c, 0, inverse), leave_one<kRead>(c, 1, 0.0f, 0.0f);
    leave_two<kRead>(c, 2, k.f23), leave_one<kRead>(c, 4, k.f45);
    leave_two<kRead>(c, 5, low_low(square, twice)), leave_one<kRead>(c, 7, k.det);
    leave_two<kRead>(c, 8, high_low(z, z)), leave_two<kRead>(c, 10, high_low(y, x)), leave_two<kRead>(c, 12, low_high(y, x));
    c.cr = (c.cr & 0x0FFFFFFFu) | (det < 0.0f ? 8u : 4u) << 28;
    c.r[3] = 1;
    return true;
}

// PSMTXMultVec(m, src, dst)
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_mult_vec(Cpu& c) {
    using namespace native;
    const uint32_t pm = c.r[3], src = c.r[4], dst = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pm, 48) || is_slow_n(src, 12) || is_slow_n(dst, 12) || !fused_here()) return false;
    if (dst - pm - 29u < 19u) return false;  // (the first result is stored before the last row is read)
    // f6 and f12 keep a half the caller left, through a rounding to single that changes no single.
    float kept6 = 0.0f, kept12 = 0.0f;
    if constexpr (half_read(kRead, 6, true) || half_read(kRead, 12, true))
        if (!argument(c.ps1[6], kept6) || !argument(c.ps1[12], kept12)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pm);
    const F4 v = vec(m, src, 1.0f), xy = low_low(v, v), z1 = high_high(v, v);
    Ordinary ok;
    const F4 p0 = mul(low_low(a.r[0], a.r[1]), xy), q0 = fma(high_high(a.r[0], a.r[1]), z1, p0);
    const F4 p1 = mul(a.r[2], xy), q1 = fma(high_high(a.r[2], a.r[2]), z1, p1);
    const F4 even = evens(q0, q1), odd = odds(q0, q1), r = add(even, odd);  // (lanes 2 and 3: the third row's)
    ok.mid(p0), ok.last(q0), ok.last(low_low(p1, q1)), ok.last(r), ok.last(make4(kept6, kept12, 0.0f, 0.0f));
    if (!ok.all()) [[unlikely]] return false;
    put_pair(m, dst, r);
    const float last = first(high_high(r, r)), middle = first(lane<1>(r));
    put_word(m, dst + 8, last);
    leave_two<kRead>(c, 0, v), leave_two<kRead>(c, 2, a.r[2]), leave_two<kRead>(c, 4, low_low(p1, q1));
    if constexpr (half_read(kRead, 6, false) || half_read(kRead, 12, false)) c.ps0[6] = static_cast<double>(last), c.ps0[12] = static_cast<double>(middle);
    leave_two<kRead>(c, 8, a.r[1]), leave_two<kRead>(c, 10, high_high(p0, q0));
    return true;
}

// PSMTXMultVecSR(m, src, dst): the 3x3 part alone.
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_mtx_mult_vec_sr(Cpu& c) {
    using namespace native;
    const uint32_t pm = c.r[3], src = c.r[4], dst = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pm, 48) || is_slow_n(src, 12) || is_slow_n(dst, 12) || !fused_here()) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pm);
    const F4 v = vec(m, src, 1.0f), xy = low_low(v, v), z1 = high_high(v, v);
    Ordinary ok;
    const F4 p0 = mul(low_low(a.r[0], a.r[1]), xy), p1 = mul(a.r[2], xy);
    // f8, f10 and f12: (the sum, the second product)
    const F4 second0 = blend_odd(p0, add(p0, swap_pairs(p0))), second1 = blend_odd(p1, add(p1, swap_pairs(p1)));
    const F4 q0 = fma(high_high(a.r[0], a.r[1]), z1, second0), q1 = fma(high_high(a.r[2], a.r[2]), z1, second1);
    ok.mid(p0), ok.mid(low_low(p1, p1)), ok.last(second0), ok.last(q0), ok.last(low_low(second1, q1));
    if (!ok.all()) [[unlikely]] return false;
    put_pair(m, dst, evens(q0, q0));
    put_word(m, dst + 8, first(q1));
    leave_two<kRead>(c, 0, low_high(a.r[0], a.r[0]));
    leave_two<kRead>(c, 2, a.r[1]), leave_two<kRead>(c, 4, a.r[2]), leave_two<kRead>(c, 6, v);
    leave_two<kRead>(c, 8, low_low(second0, q0)), leave_two<kRead>(c, 10, high_high(second0, q0)), leave_two<kRead>(c, 12, low_low(second1, q1));
    return true;
}

// PSVECCrossProduct(a, b, axb)
template <uint64_t kRead = ~uint64_t{0}>
QILIN_INLINE bool try_native_vec_cross(Cpu& c) {
    using namespace native;
    const uint32_t pa = c.r[3], pb = c.r[4], pr = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pa, 12) || is_slow_n(pb, 12) || is_slow_n(pr, 12) || !fused_here()) return false;
    const Mem m{c.mem, c};
    const F4 a = vec(m, pa, 0.0f), b = vec(m, pb, 0.0f);
    const F4 aa = low_low(a, a), bb = low_low(b, b);
    // f4 and f7, then f5 and f8: b1 b0 by a's last and its first; a0 a1 by b's last and by b1 b0 turned
    const F4 p = mul(bb, low_low(lane<2>(a), lane<0>(a)));
    const F4 turned = swap_pairs(bb);
    const F4 r = fms(aa, low_low(lane<2>(b), turned), p);
    Ordinary ok;
    ok.last(p), ok.last(r);
    if (!ok.all()) [[unlikely]] return false;
    // f9: r1 twice; f10: r0 and r3, their signs turned
    const float x = first(lane<1>(r));
    const F4 yz = flip4(first_and_last(r));
    put_word(m, pr, x);
    put_pair(m, pr + 4, yz);
    leave_two<kRead>(c, 0, low_low(a, b)), leave_two<kRead>(c, 2, low_low(lane<2>(a), lane<2>(b)));
    leave_two<kRead>(c, 4, low_low(p, r)), leave_two<kRead>(c, 6, low_low(turned, high_high(p, p)));
    leave_two<kRead>(c, 8, high_low(r, lane<1>(r))), leave_one<kRead>(c, 10, yz);
    return true;
}

#else
QILIN_NO_NATIVE(try_native_mtx_copy)
QILIN_NO_NATIVE(try_native_mtx_concat)
QILIN_NO_NATIVE(try_native_mtx_array_concat)
QILIN_NO_NATIVE(try_native_mtx_scale_apply)
QILIN_NO_NATIVE(try_native_mtx_trans_apply)
QILIN_NO_NATIVE(try_native_mtx_inverse)
QILIN_NO_NATIVE(try_native_inverse_transpose)
QILIN_NO_NATIVE(try_native_mtx_mult_vec)
QILIN_NO_NATIVE(try_native_mtx_mult_vec_sr)
QILIN_NO_NATIVE(try_native_vec_cross)
#endif

}  // namespace qilin::rt
