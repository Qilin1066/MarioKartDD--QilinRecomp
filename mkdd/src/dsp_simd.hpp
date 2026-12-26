// Eight 16-bit or four 32-bit integers at a time, for the DSP microcode's hot
// loops (dsp_fast.cpp) and the host's copies of its samples (dsp_core.cpp,
// dsp.cpp): SSE2 on x86-64, NEON on ARM64, both always there, and plain C++
// elsewhere. Only what those loops use; every operation means the same on
// all three. MKDD_SIMD_PLAIN takes the plain C++ whatever the processor, in names of its own: a test
// holds the other two against it (mkdd/tests/dsp_fast_plain.cpp).
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(MKDD_SIMD_PLAIN)
#elif defined(__SSE2__) || defined(_M_X64)
#define MKDD_SIMD_SSE2 1
#include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(_M_ARM64)
#define MKDD_SIMD_NEON 1
#include <arm_neon.h>
#endif

#if defined(_MSC_VER)
#define MKDD_SIMD_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define MKDD_SIMD_INLINE inline __attribute__((always_inline))
#else
#define MKDD_SIMD_INLINE inline
#endif

namespace mkdd::simd {
#if defined(MKDD_SIMD_PLAIN)
inline namespace plain_only {
#endif

#if defined(MKDD_SIMD_SSE2)

struct I16 { __m128i v; };
struct I32 { __m128i v; };

MKDD_SIMD_INLINE I16 load(const uint16_t* p) { return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))}; }
// Four words from each of two places.
MKDD_SIMD_INLINE I16 load4x2(const uint16_t* a, const uint16_t* b) {
    return {_mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(a)), _mm_loadl_epi64(reinterpret_cast<const __m128i*>(b)))};
}
MKDD_SIMD_INLINE void store(uint16_t* p, I16 a) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), a.v); }
MKDD_SIMD_INLINE I16 splat16(uint16_t v) { return {_mm_set1_epi16(static_cast<int16_t>(v))}; }
MKDD_SIMD_INLINE I32 splat32(uint32_t v) { return {_mm_set1_epi32(static_cast<int32_t>(v))}; }
MKDD_SIMD_INLINE I32 set32(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return {_mm_setr_epi32(static_cast<int32_t>(a), static_cast<int32_t>(b), static_cast<int32_t>(c), static_cast<int32_t>(d))};
}
MKDD_SIMD_INLINE I16 as16(I32 a) { return {a.v}; }
MKDD_SIMD_INLINE I32 as32(I16 a) { return {a.v}; }
MKDD_SIMD_INLINE I16 add(I16 a, I16 b) { return {_mm_add_epi16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 add_sat(I16 a, I16 b) { return {_mm_adds_epi16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 mul_low(I16 a, I16 b) { return {_mm_mullo_epi16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 mul_high(I16 a, I16 b) { return {_mm_mulhi_epi16(a.v, b.v)}; }  // signed
MKDD_SIMD_INLINE I16 equal(I16 a, I16 b) { return {_mm_cmpeq_epi16(a.v, b.v)}; }     // all ones where equal
MKDD_SIMD_INLINE I16 and_not(I16 a, I16 b) { return {_mm_andnot_si128(b.v, a.v)}; }  // a & ~b
MKDD_SIMD_INLINE I16 bit_and(I16 a, I16 b) { return {_mm_and_si128(a.v, b.v)}; }
template <int N> MKDD_SIMD_INLINE I16 shl(I16 a) { return {_mm_slli_epi16(a.v, N)}; }
template <int N> MKDD_SIMD_INLINE I16 shr(I16 a) { return {_mm_srli_epi16(a.v, N)}; }  // zeros in
MKDD_SIMD_INLINE I32 add(I32 a, I32 b) { return {_mm_add_epi32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 sub(I32 a, I32 b) { return {_mm_sub_epi32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 equal(I32 a, I32 b) { return {_mm_cmpeq_epi32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 and_not(I32 a, I32 b) { return {_mm_andnot_si128(b.v, a.v)}; }
MKDD_SIMD_INLINE I32 bit_and(I32 a, I32 b) { return {_mm_and_si128(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 bit_or(I32 a, I32 b) { return {_mm_or_si128(a.v, b.v)}; }
template <int N> MKDD_SIMD_INLINE I32 shl(I32 a) { return {_mm_slli_epi32(a.v, N)}; }
template <int N> MKDD_SIMD_INLINE I32 shr(I32 a) { return {_mm_srli_epi32(a.v, N)}; }
template <int N> MKDD_SIMD_INLINE I32 sar(I32 a) { return {_mm_srai_epi32(a.v, N)}; }
// The products of neighbours added in pairs, in 32 bits (four products of -32768 squared wrap).
MKDD_SIMD_INLINE I32 mul_add(I16 a, I16 b) { return {_mm_madd_epi16(a.v, b.v)}; }
// a0 b0 a1 b1 ... of the low and of the high halves.
MKDD_SIMD_INLINE I16 zip_low(I16 a, I16 b) { return {_mm_unpacklo_epi16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 zip_high(I16 a, I16 b) { return {_mm_unpackhi_epi16(a.v, b.v)}; }
// The even and the odd ones of a, then b.
MKDD_SIMD_INLINE I32 even(I32 a, I32 b) {
    return {_mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a.v), _mm_castsi128_ps(b.v), _MM_SHUFFLE(2, 0, 2, 0)))};
}
MKDD_SIMD_INLINE I32 odd(I32 a, I32 b) {
    return {_mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a.v), _mm_castsi128_ps(b.v), _MM_SHUFFLE(3, 1, 3, 1)))};
}
// To 16 bits: the nearest there is, or the low halves.
MKDD_SIMD_INLINE I16 pack_sat(I32 a, I32 b) { return {_mm_packs_epi32(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 pack_low(I32 a, I32 b) { return pack_sat(sar<16>(shl<16>(a)), sar<16>(shl<16>(b))); }

#elif defined(MKDD_SIMD_NEON)

struct I16 { int16x8_t v; };
struct I32 { int32x4_t v; };

MKDD_SIMD_INLINE I16 load(const uint16_t* p) { return {vreinterpretq_s16_u16(vld1q_u16(p))}; }
MKDD_SIMD_INLINE I16 load4x2(const uint16_t* a, const uint16_t* b) { return {vreinterpretq_s16_u16(vcombine_u16(vld1_u16(a), vld1_u16(b)))}; }
MKDD_SIMD_INLINE void store(uint16_t* p, I16 a) { vst1q_u16(p, vreinterpretq_u16_s16(a.v)); }
MKDD_SIMD_INLINE I16 splat16(uint16_t v) { return {vdupq_n_s16(static_cast<int16_t>(v))}; }
MKDD_SIMD_INLINE I32 splat32(uint32_t v) { return {vdupq_n_s32(static_cast<int32_t>(v))}; }
MKDD_SIMD_INLINE I32 set32(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    const uint32_t each[4] = {a, b, c, d};
    return {vreinterpretq_s32_u32(vld1q_u32(each))};
}
MKDD_SIMD_INLINE I16 as16(I32 a) { return {vreinterpretq_s16_s32(a.v)}; }
MKDD_SIMD_INLINE I32 as32(I16 a) { return {vreinterpretq_s32_s16(a.v)}; }
MKDD_SIMD_INLINE I16 add(I16 a, I16 b) { return {vaddq_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 add_sat(I16 a, I16 b) { return {vqaddq_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 mul_low(I16 a, I16 b) { return {vmulq_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 mul_high(I16 a, I16 b) {
    const int32x4_t low = vmull_s16(vget_low_s16(a.v), vget_low_s16(b.v)), high = vmull_high_s16(a.v, b.v);
    return {vuzp2q_s16(vreinterpretq_s16_s32(low), vreinterpretq_s16_s32(high))};
}
MKDD_SIMD_INLINE I16 equal(I16 a, I16 b) { return {vreinterpretq_s16_u16(vceqq_s16(a.v, b.v))}; }
MKDD_SIMD_INLINE I16 and_not(I16 a, I16 b) { return {vbicq_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 bit_and(I16 a, I16 b) { return {vandq_s16(a.v, b.v)}; }
template <int N> MKDD_SIMD_INLINE I16 shl(I16 a) { return {vshlq_n_s16(a.v, N)}; }
template <int N> MKDD_SIMD_INLINE I16 shr(I16 a) { return {vreinterpretq_s16_u16(vshrq_n_u16(vreinterpretq_u16_s16(a.v), N))}; }
MKDD_SIMD_INLINE I32 add(I32 a, I32 b) { return {vaddq_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 sub(I32 a, I32 b) { return {vsubq_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 equal(I32 a, I32 b) { return {vreinterpretq_s32_u32(vceqq_s32(a.v, b.v))}; }
MKDD_SIMD_INLINE I32 and_not(I32 a, I32 b) { return {vbicq_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 bit_and(I32 a, I32 b) { return {vandq_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 bit_or(I32 a, I32 b) { return {vorrq_s32(a.v, b.v)}; }
template <int N> MKDD_SIMD_INLINE I32 shl(I32 a) { return {vshlq_n_s32(a.v, N)}; }
template <int N> MKDD_SIMD_INLINE I32 shr(I32 a) { return {vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(a.v), N))}; }
template <int N> MKDD_SIMD_INLINE I32 sar(I32 a) { return {vshrq_n_s32(a.v, N)}; }
MKDD_SIMD_INLINE I32 mul_add(I16 a, I16 b) {
    return {vpaddq_s32(vmull_s16(vget_low_s16(a.v), vget_low_s16(b.v)), vmull_high_s16(a.v, b.v))};
}
MKDD_SIMD_INLINE I16 zip_low(I16 a, I16 b) { return {vzip1q_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 zip_high(I16 a, I16 b) { return {vzip2q_s16(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 even(I32 a, I32 b) { return {vuzp1q_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I32 odd(I32 a, I32 b) { return {vuzp2q_s32(a.v, b.v)}; }
MKDD_SIMD_INLINE I16 pack_sat(I32 a, I32 b) { return {vqmovn_high_s32(vqmovn_s32(a.v), b.v)}; }
MKDD_SIMD_INLINE I16 pack_low(I32 a, I32 b) { return {vuzp1q_s16(vreinterpretq_s16_s32(a.v), vreinterpretq_s16_s32(b.v))}; }

#else

struct I16 { uint16_t v[8]; };
struct I32 { uint32_t v[4]; };

namespace plain {
template <class F> MKDD_SIMD_INLINE I16 each16(F f) {
    I16 out;
    for (int i = 0; i < 8; ++i) out.v[i] = static_cast<uint16_t>(f(i));
    return out;
}
template <class F> MKDD_SIMD_INLINE I32 each32(F f) {
    I32 out;
    for (int i = 0; i < 4; ++i) out.v[i] = static_cast<uint32_t>(f(i));
    return out;
}
MKDD_SIMD_INLINE int32_t s16(uint16_t v) { return static_cast<int16_t>(v); }
MKDD_SIMD_INLINE int32_t s32(uint32_t v) { return static_cast<int32_t>(v); }
MKDD_SIMD_INLINE int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
}  // namespace plain

MKDD_SIMD_INLINE I16 load(const uint16_t* p) { return plain::each16([&](int i) { return p[i]; }); }
MKDD_SIMD_INLINE I16 load4x2(const uint16_t* a, const uint16_t* b) { return plain::each16([&](int i) { return i < 4 ? a[i] : b[i - 4]; }); }
MKDD_SIMD_INLINE void store(uint16_t* p, I16 a) { for (int i = 0; i < 8; ++i) p[i] = a.v[i]; }
MKDD_SIMD_INLINE I16 splat16(uint16_t v) { return plain::each16([&](int) { return v; }); }
MKDD_SIMD_INLINE I32 splat32(uint32_t v) { return {{v, v, v, v}}; }
MKDD_SIMD_INLINE I32 set32(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return {{a, b, c, d}}; }
// (The low half first, whatever this processor's byte order.)
MKDD_SIMD_INLINE I16 as16(I32 a) { return plain::each16([&](int i) { return i & 1 ? a.v[i / 2] >> 16 : a.v[i / 2]; }); }
MKDD_SIMD_INLINE I32 as32(I16 a) { return plain::each32([&](int i) { return a.v[2 * i] | (uint32_t{a.v[2 * i + 1]} << 16); }); }
MKDD_SIMD_INLINE I16 add(I16 a, I16 b) { return plain::each16([&](int i) { return a.v[i] + b.v[i]; }); }
MKDD_SIMD_INLINE I16 add_sat(I16 a, I16 b) { return plain::each16([&](int i) { return plain::clamp16(plain::s16(a.v[i]) + plain::s16(b.v[i])); }); }
MKDD_SIMD_INLINE I16 mul_low(I16 a, I16 b) { return plain::each16([&](int i) { return uint32_t{a.v[i]} * b.v[i]; }); }
MKDD_SIMD_INLINE I16 mul_high(I16 a, I16 b) { return plain::each16([&](int i) { return (plain::s16(a.v[i]) * plain::s16(b.v[i])) >> 16; }); }
MKDD_SIMD_INLINE I16 equal(I16 a, I16 b) { return plain::each16([&](int i) { return a.v[i] == b.v[i] ? 0xFFFF : 0; }); }
MKDD_SIMD_INLINE I16 and_not(I16 a, I16 b) { return plain::each16([&](int i) { return a.v[i] & ~b.v[i]; }); }
MKDD_SIMD_INLINE I16 bit_and(I16 a, I16 b) { return plain::each16([&](int i) { return a.v[i] & b.v[i]; }); }
template <int N> MKDD_SIMD_INLINE I16 shl(I16 a) { return plain::each16([&](int i) { return a.v[i] << N; }); }
template <int N> MKDD_SIMD_INLINE I16 shr(I16 a) { return plain::each16([&](int i) { return a.v[i] >> N; }); }
MKDD_SIMD_INLINE I32 add(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] + b.v[i]; }); }
MKDD_SIMD_INLINE I32 sub(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] - b.v[i]; }); }
MKDD_SIMD_INLINE I32 equal(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] == b.v[i] ? 0xFFFFFFFFu : 0u; }); }
MKDD_SIMD_INLINE I32 and_not(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] & ~b.v[i]; }); }
MKDD_SIMD_INLINE I32 bit_and(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] & b.v[i]; }); }
MKDD_SIMD_INLINE I32 bit_or(I32 a, I32 b) { return plain::each32([&](int i) { return a.v[i] | b.v[i]; }); }
template <int N> MKDD_SIMD_INLINE I32 shl(I32 a) { return plain::each32([&](int i) { return a.v[i] << N; }); }
template <int N> MKDD_SIMD_INLINE I32 shr(I32 a) { return plain::each32([&](int i) { return a.v[i] >> N; }); }
template <int N> MKDD_SIMD_INLINE I32 sar(I32 a) { return plain::each32([&](int i) { return plain::s32(a.v[i]) >> N; }); }
MKDD_SIMD_INLINE I32 mul_add(I16 a, I16 b) {
    const auto product = [&](int i) { return static_cast<uint32_t>(plain::s16(a.v[i]) * plain::s16(b.v[i])); };
    return plain::each32([&](int i) { return product(2 * i) + product(2 * i + 1); });
}
MKDD_SIMD_INLINE I16 zip_low(I16 a, I16 b) { return plain::each16([&](int i) { return i & 1 ? b.v[i / 2] : a.v[i / 2]; }); }
MKDD_SIMD_INLINE I16 zip_high(I16 a, I16 b) { return plain::each16([&](int i) { return i & 1 ? b.v[4 + i / 2] : a.v[4 + i / 2]; }); }
MKDD_SIMD_INLINE I32 even(I32 a, I32 b) { return {{a.v[0], a.v[2], b.v[0], b.v[2]}}; }
MKDD_SIMD_INLINE I32 odd(I32 a, I32 b) { return {{a.v[1], a.v[3], b.v[1], b.v[3]}}; }
MKDD_SIMD_INLINE I16 pack_sat(I32 a, I32 b) { return plain::each16([&](int i) { return plain::clamp16(plain::s32(i < 4 ? a.v[i] : b.v[i - 4])); }); }
MKDD_SIMD_INLINE I16 pack_low(I32 a, I32 b) { return plain::each16([&](int i) { return i < 4 ? a.v[i] : b.v[i - 4]; }); }

#endif

// Each word's two bytes changed over.
MKDD_SIMD_INLINE I16 swap_bytes(I16 a) {
#if defined(MKDD_SIMD_SSE2)
    return {_mm_or_si128(_mm_slli_epi16(a.v, 8), _mm_srli_epi16(a.v, 8))};
#elif defined(MKDD_SIMD_NEON)
    return {vreinterpretq_s16_u8(vrev16q_u8(vreinterpretq_u8_s16(a.v)))};
#else
    return plain::each16([&](int i) { return (a.v[i] << 8) | (a.v[i] >> 8); });
#endif
}
MKDD_SIMD_INLINE I16 load_bytes(const uint8_t* p) {
#if defined(MKDD_SIMD_SSE2)
    return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))};
#elif defined(MKDD_SIMD_NEON)
    return {vreinterpretq_s16_u8(vld1q_u8(p))};
#else
    I16 out;
    std::memcpy(&out, p, sizeof out);
    return out;
#endif
}
MKDD_SIMD_INLINE void store_bytes(uint8_t* p, I16 a) {
#if defined(MKDD_SIMD_SSE2)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p), a.v);
#elif defined(MKDD_SIMD_NEON)
    vst1q_u8(p, vreinterpretq_u8_s16(a.v));
#else
    std::memcpy(p, &a, sizeof a);
#endif
}

// `words` big-endian 16-bit words to the host's order and back (memory that doesn't overlap).
inline void words_from_be(uint16_t* to, const uint8_t* from, size_t words) {
    if constexpr (std::endian::native != std::endian::little) {
        std::memcpy(to, from, words * 2);
        return;
    }
    size_t i = 0;
    for (; i + 8 <= words; i += 8) store(to + i, swap_bytes(load_bytes(from + 2 * i)));
    for (; i < words; ++i) to[i] = static_cast<uint16_t>((from[2 * i] << 8) | from[2 * i + 1]);
}
inline void words_to_be(uint8_t* to, const uint16_t* from, size_t words) {
    if constexpr (std::endian::native != std::endian::little) {
        std::memcpy(to, from, words * 2);
        return;
    }
    size_t i = 0;
    for (; i + 8 <= words; i += 8) store_bytes(to + 2 * i, swap_bytes(load(from + i)));
    for (; i < words; ++i) to[2 * i] = static_cast<uint8_t>(from[i] >> 8), to[2 * i + 1] = static_cast<uint8_t>(from[i]);
}

#if defined(MKDD_SIMD_PLAIN)
}  // namespace plain_only
#endif
}  // namespace mkdd::simd
