// Whether two blocks of memory hold the same bytes: for the recorder's checks that the game's memory is
// still what it was (display lists, vertex arrays, textures, palettes), megabytes a frame that nearly
// always are the same. memcmp has to find the first difference and its order; MSVC's reads eight bytes at a
// time, and was half of a four-view frame's recording. This looks at 64 bytes at a time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

namespace mkdd {

// Has the processor fetch the cache line at p, which needn't be memory that is still there: nothing is read.
inline void fetch_ahead(const void* p) {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_prefetch(static_cast<const char*>(p), _MM_HINT_T0);
#elif defined(_MSC_VER)
    __prefetch(p);
#else
    __builtin_prefetch(p);
#endif
}

inline bool same_bytes(const void* a, const void* b, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(a);
    const uint8_t* q = static_cast<const uint8_t*>(b);
#if defined(__x86_64__) || defined(_M_X64)
    const auto differ = [](const uint8_t* x, const uint8_t* y) {
        return _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(x)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(y)));
    };
    const auto none = [](__m128i d) { return _mm_movemask_epi8(_mm_cmpeq_epi8(d, _mm_setzero_si128())) == 0xFFFF; };
    for (; n >= 64; p += 64, q += 64, n -= 64)
        if (!none(_mm_or_si128(_mm_or_si128(differ(p, q), differ(p + 16, q + 16)), _mm_or_si128(differ(p + 32, q + 32), differ(p + 48, q + 48)))))
            return false;
    for (; n >= 16; p += 16, q += 16, n -= 16)
        if (!none(differ(p, q))) return false;
#elif defined(__aarch64__) || defined(_M_ARM64)
    const auto differ = [](const uint8_t* x, const uint8_t* y) { return veorq_u8(vld1q_u8(x), vld1q_u8(y)); };
    const auto none = [](uint8x16_t d) {
        // (One number out of the vector registers, not two: each takes a Cortex-A72's load unit five cycles.)
        return vget_lane_u64(vreinterpret_u64_u32(vqmovn_u64(vreinterpretq_u64_u8(d))), 0) == 0;
    };
    for (; n >= 64; p += 64, q += 64, n -= 64)
        if (!none(vorrq_u8(vorrq_u8(differ(p, q), differ(p + 16, q + 16)), vorrq_u8(differ(p + 32, q + 32), differ(p + 48, q + 48))))) return false;
    for (; n >= 16; p += 16, q += 16, n -= 16)
        if (!none(differ(p, q))) return false;
#endif
    for (; n >= 8; p += 8, q += 8, n -= 8) {
        uint64_t x, y;
        std::memcpy(&x, p, 8), std::memcpy(&y, q, 8);
        if (x != y) return false;
    }
    for (; n; ++p, ++q, --n)
        if (*p != *q) return false;
    return true;
}

// memcpy of a size the compiler knows, a multiple of 16, in line: they call the library for a state's 256 bytes.
template <size_t Bytes>
inline void copy_block(void* to, const void* from) {
#if defined(__x86_64__) || defined(_M_X64)
    static_assert(Bytes % 16 == 0);
    auto* const t = static_cast<uint8_t*>(to);
    const auto* const f = static_cast<const uint8_t*>(from);
    const auto get = [](const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); };
    const auto put = [](uint8_t* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); };
    size_t i = 0;
    for (; i + 64 <= Bytes; i += 64) {
        const __m128i a = get(f + i), b = get(f + i + 16), c = get(f + i + 32), d = get(f + i + 48);
        put(t + i, a), put(t + i + 16, b), put(t + i + 32, c), put(t + i + 48, d);
    }
    for (; i < Bytes; i += 16) put(t + i, get(f + i));
#else
    std::memcpy(to, from, Bytes);
#endif
}

// A number for 256 bytes, to look up blocks that may be the same (gx.hpp's States): four lanes of 64 bits, each its
// words' sum and the sum of those sums. Additions alone, which all processors have as vectors. The same for all.
inline uint64_t lanes_sum(const uint64_t (&sums)[8]) {
    uint64_t h = 0;
    for (const uint64_t s : sums) h = (h ^ s) * 0x9E3779B97F4A7C15u, h ^= h >> 32;
    return h;
}
inline uint64_t block_sum_plain(const uint8_t* p) {
    uint64_t sums[8] = {};
    for (size_t k = 0; k < 256; k += 8) {
        uint64_t w;
        std::memcpy(&w, p + k, 8);
        const size_t i = k / 8 % 4;
        sums[4 + i] += w, sums[i] += sums[4 + i];
    }
    return lanes_sum(sums);
}
inline uint64_t block_sum(const uint8_t* p) {
#if defined(__x86_64__) || defined(_M_X64)
    __m128i a = _mm_setzero_si128(), b = a, as = a, bs = a;
    for (size_t k = 0; k < 256; k += 32) {
        a = _mm_add_epi64(a, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + k))), as = _mm_add_epi64(as, a);
        b = _mm_add_epi64(b, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + k + 16))), bs = _mm_add_epi64(bs, b);
    }
    uint64_t sums[8];
    _mm_storeu_si128(reinterpret_cast<__m128i*>(sums), as), _mm_storeu_si128(reinterpret_cast<__m128i*>(sums + 2), bs);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(sums + 4), a), _mm_storeu_si128(reinterpret_cast<__m128i*>(sums + 6), b);
    return lanes_sum(sums);
#elif defined(__aarch64__) || defined(_M_ARM64)
    uint64x2_t a = vdupq_n_u64(0), b = a, as = a, bs = a;
    for (size_t k = 0; k < 256; k += 32) {
        a = vaddq_u64(a, vreinterpretq_u64_u8(vld1q_u8(p + k))), as = vaddq_u64(as, a);
        b = vaddq_u64(b, vreinterpretq_u64_u8(vld1q_u8(p + k + 16))), bs = vaddq_u64(bs, b);
    }
    uint64_t sums[8];
    vst1q_u64(sums, as), vst1q_u64(sums + 2, bs), vst1q_u64(sums + 4, a), vst1q_u64(sums + 6, b);
    return lanes_sum(sums);
#else
    return block_sum_plain(p);
#endif
}

}  // namespace mkdd
