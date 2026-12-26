// Vectors for the native versions of guest routines (native_math.hpp, native_thp.hpp): four and
// eight floats at a time, on SSE2 with the FMA instruction (asked of the CPU once where the
// build doesn't take it for granted, as fp::fused does), AVX2 where the build has it, and NEON.
//
// Only where a multiply-add rounded once is one instruction: without it a native routine says no
// (`fused_here()`) and the lifted original runs, whose helpers work it out in software.
#pragma once

#include "qilin/rt/cpu.hpp"

#if QILIN_PS_IMPL == 1 && (defined(QILIN_PS_FUSED) || defined(QILIN_PS_FUSED_AT_RUN_TIME))
#define QILIN_NATIVE_VEC 1
#if defined(__AVX2__)
#define QILIN_NATIVE_AVX2 1
#include <immintrin.h>
#endif
#elif QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
#define QILIN_NATIVE_VEC 1
#endif

#if defined(QILIN_NATIVE_VEC)
namespace qilin::rt::native {

QILIN_INLINE bool fused_here() {
#if defined(QILIN_PS_FUSED_AT_RUN_TIME)
    return fp::g_fma;
#else
    return true;
#endif
}

// ---------------------------------------------------------------- four floats
#if QILIN_PS_IMPL == 1
using F4 = __m128;
QILIN_INLINE F4 add(F4 a, F4 b) { return _mm_add_ps(a, b); }
QILIN_INLINE F4 sub(F4 a, F4 b) { return _mm_sub_ps(a, b); }
QILIN_INLINE F4 mul(F4 a, F4 b) { return _mm_mul_ps(a, b); }
QILIN_INLINE F4 neg4(F4 a) { return _mm_xor_ps(a, _mm_set1_ps(-0.0f)); }
QILIN_INLINE F4 fma(F4 a, F4 b, F4 c) { return ps::fma_fast(a, b, c); }  // a * b + c
QILIN_INLINE F4 fms(F4 a, F4 b, F4 c) {                                  // a * b - c
#if defined(QILIN_PS_FUSED)
    return _mm_fmsub_ps(a, b, c);
#else
    return ps::fma_fast(a, b, neg4(c));
#endif
}
QILIN_INLINE F4 fnma(F4 a, F4 b, F4 c) {  // c - a * b
#if defined(QILIN_PS_FUSED)
    return _mm_fnmadd_ps(a, b, c);
#else
    return ps::fma_fast(neg4(a), b, c);
#endif
}
QILIN_INLINE F4 set4(float a) { return _mm_set1_ps(a); }
QILIN_INLINE F4 load4(const float* p) { return _mm_loadu_ps(p); }
QILIN_INLINE void store4(float* p, F4 a) { _mm_storeu_ps(p, a); }
// Four signed 16-bit integers as floats.
QILIN_INLINE F4 load4_s16(const int16_t* p) {
    const __m128i x = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
    return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(x, x), 16));
}
// Lane k from a where bit k of the mask is set, else from b.
QILIN_INLINE F4 choose4(unsigned mask, F4 a, F4 b) {
    const __m128i bits = _mm_setr_epi32(1, 2, 4, 8);
    const F4 m = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(static_cast<int>(mask)), bits), bits));
    return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b));
}
QILIN_INLINE void transpose4(F4& a, F4& b, F4& c, F4& d) { _MM_TRANSPOSE4_PS(a, b, c, d); }
#else
using F4 = float32x4_t;
QILIN_INLINE F4 add(F4 a, F4 b) { return vaddq_f32(a, b); }
QILIN_INLINE F4 sub(F4 a, F4 b) { return vsubq_f32(a, b); }
QILIN_INLINE F4 mul(F4 a, F4 b) { return vmulq_f32(a, b); }
QILIN_INLINE F4 neg4(F4 a) { return vnegq_f32(a); }
QILIN_INLINE F4 fma(F4 a, F4 b, F4 c) { return vfmaq_f32(c, a, b); }
QILIN_INLINE F4 fms(F4 a, F4 b, F4 c) { return vfmaq_f32(vnegq_f32(c), a, b); }
QILIN_INLINE F4 fnma(F4 a, F4 b, F4 c) { return vfmsq_f32(c, a, b); }
QILIN_INLINE F4 set4(float a) { return vdupq_n_f32(a); }
QILIN_INLINE F4 load4(const float* p) { return vld1q_f32(p); }
QILIN_INLINE void store4(float* p, F4 a) { vst1q_f32(p, a); }
QILIN_INLINE F4 load4_s16(const int16_t* p) { return vcvtq_f32_s32(vmovl_s16(vld1_s16(p))); }
QILIN_INLINE F4 choose4(unsigned mask, F4 a, F4 b) {
    static constexpr uint32_t kBits[4] = {1, 2, 4, 8};
    return vbslq_f32(vtstq_u32(vdupq_n_u32(mask), vld1q_u32(kBits)), a, b);
}
QILIN_INLINE void transpose4(F4& a, F4& b, F4& c, F4& d) {
    const float32x4x2_t p = vtrnq_f32(a, b), q = vtrnq_f32(c, d);
    a = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0]));
    b = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1]));
    c = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0]));
    d = vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1]));
}
#endif

// ---------------------------------------------------------------- eight floats
#if defined(QILIN_NATIVE_AVX2)
using F8 = __m256;
QILIN_INLINE F8 add(F8 a, F8 b) { return _mm256_add_ps(a, b); }
QILIN_INLINE F8 sub(F8 a, F8 b) { return _mm256_sub_ps(a, b); }
QILIN_INLINE F8 mul(F8 a, F8 b) { return _mm256_mul_ps(a, b); }
QILIN_INLINE F8 fma(F8 a, F8 b, F8 c) { return _mm256_fmadd_ps(a, b, c); }
QILIN_INLINE F8 fms(F8 a, F8 b, F8 c) { return _mm256_fmsub_ps(a, b, c); }
QILIN_INLINE F8 fnma(F8 a, F8 b, F8 c) { return _mm256_fnmadd_ps(a, b, c); }
QILIN_INLINE F8 set8(float a) { return _mm256_set1_ps(a); }
QILIN_INLINE F8 load8(const float* p) { return _mm256_loadu_ps(p); }
QILIN_INLINE F8 load8_s16(const int16_t* p) {
    return _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))));
}
QILIN_INLINE F8 choose8(unsigned mask, F8 a, F8 b) {
    const __m256i bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
    return _mm256_blendv_ps(b, a, _mm256_castsi256_ps(_mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32(static_cast<int>(mask)), bits), bits)));
}
QILIN_INLINE void transpose8(F8 (&v)[8]) {
    F8 t[8], u[8];
    for (int i = 0; i < 8; i += 2) t[i] = _mm256_unpacklo_ps(v[i], v[i + 1]), t[i + 1] = _mm256_unpackhi_ps(v[i], v[i + 1]);
    for (int i = 0; i < 8; i += 4) {
        u[i] = _mm256_shuffle_ps(t[i], t[i + 2], 0x44), u[i + 1] = _mm256_shuffle_ps(t[i], t[i + 2], 0xEE);
        u[i + 2] = _mm256_shuffle_ps(t[i + 1], t[i + 3], 0x44), u[i + 3] = _mm256_shuffle_ps(t[i + 1], t[i + 3], 0xEE);
    }
    for (int i = 0; i < 4; ++i) v[i] = _mm256_permute2f128_ps(u[i], u[i + 4], 0x20), v[i + 4] = _mm256_permute2f128_ps(u[i], u[i + 4], 0x31);
}
// Four rows of eight floats cut to integers and clamped to bytes: 32 bytes, row after row.
QILIN_INLINE void store_bytes(uint8_t* p, F8 a, F8 b, F8 c, F8 d) {
    const __m256i x = _mm256_packs_epi32(_mm256_cvttps_epi32(a), _mm256_cvttps_epi32(b));
    const __m256i y = _mm256_packs_epi32(_mm256_cvttps_epi32(c), _mm256_cvttps_epi32(d));
    const __m256i z = _mm256_permutevar8x32_epi32(_mm256_packus_epi16(x, y), _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), z);
}
#else
struct F8 {
    F4 a, b;
};
QILIN_INLINE F8 add(const F8& x, const F8& y) { return {add(x.a, y.a), add(x.b, y.b)}; }
QILIN_INLINE F8 sub(const F8& x, const F8& y) { return {sub(x.a, y.a), sub(x.b, y.b)}; }
QILIN_INLINE F8 mul(const F8& x, const F8& y) { return {mul(x.a, y.a), mul(x.b, y.b)}; }
QILIN_INLINE F8 fma(const F8& x, const F8& y, const F8& z) { return {fma(x.a, y.a, z.a), fma(x.b, y.b, z.b)}; }
QILIN_INLINE F8 fms(const F8& x, const F8& y, const F8& z) { return {fms(x.a, y.a, z.a), fms(x.b, y.b, z.b)}; }
QILIN_INLINE F8 fnma(const F8& x, const F8& y, const F8& z) { return {fnma(x.a, y.a, z.a), fnma(x.b, y.b, z.b)}; }
QILIN_INLINE F8 set8(float a) { return {set4(a), set4(a)}; }
QILIN_INLINE F8 load8(const float* p) { return {load4(p), load4(p + 4)}; }
QILIN_INLINE F8 load8_s16(const int16_t* p) { return {load4_s16(p), load4_s16(p + 4)}; }
QILIN_INLINE F8 choose8(unsigned mask, const F8& x, const F8& y) { return {choose4(mask, x.a, y.a), choose4(mask >> 4, x.b, y.b)}; }
QILIN_INLINE void transpose8(F8 (&v)[8]) {
    transpose4(v[0].a, v[1].a, v[2].a, v[3].a);
    transpose4(v[4].b, v[5].b, v[6].b, v[7].b);
    transpose4(v[0].b, v[1].b, v[2].b, v[3].b);
    transpose4(v[4].a, v[5].a, v[6].a, v[7].a);
    for (int i = 0; i < 4; ++i) {
        const F4 t = v[i].b;
        v[i].b = v[i + 4].a, v[i + 4].a = t;
    }
}
QILIN_INLINE void store_bytes(uint8_t* p, const F8& a, const F8& b, const F8& c, const F8& d) {
#if QILIN_PS_IMPL == 1
    const auto half = [](const F8& x) { return _mm_packs_epi32(_mm_cvttps_epi32(x.a), _mm_cvttps_epi32(x.b)); };
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p), _mm_packus_epi16(half(a), half(b)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p + 16), _mm_packus_epi16(half(c), half(d)));
#else
    const auto half = [](const F8& x) { return vcombine_s16(vqmovn_s32(vcvtq_s32_f32(x.a)), vqmovn_s32(vcvtq_s32_f32(x.b))); };
    vst1q_u8(p, vcombine_u8(vqmovun_s16(half(a)), vqmovun_s16(half(b))));
    vst1q_u8(p + 16, vcombine_u8(vqmovun_s16(half(c)), vqmovun_s16(half(d))));
#endif
}
#endif

}  // namespace qilin::rt::native
#else
// (A build without these vectors: the lifted code asks for its natives all the same, and always hears no.)
#define QILIN_NO_NATIVE(name)                   \
    template <class... Args>                    \
    QILIN_INLINE bool name(Cpu&, const Args&...) { \
        return false;                           \
    }                                           \
    template <uint64_t, class... Args>          \
    QILIN_INLINE bool name(Cpu&, const Args&...) { \
        return false;                           \
    }
#endif  // QILIN_NATIVE_VEC
