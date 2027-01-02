// Textures from guest memory (texture.hpp).
//
// The formats, tiling and colour expansions are the hardware's, as YAGCD
// and Dolphin's TextureDecoder_Generic.cpp document them: 8x8, 8x4 or 4x4
// tiles of 32 bytes (RGBA8: 64, in two halves, AR then GB); 4-bit, 8-bit
// and 14-bit indices into a palette in TMEM; CMPR as 2x2 DXT1-like blocks
// with the console's own blends.
#include "pack_names.hpp"
#include "texture.hpp"
#include "hash_bytes.hpp"
#include "memory_watch.hpp"
#include "recorder.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

#include "priority.hpp"
#include "qilin/host/image.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/thread.hpp"

namespace mkdd::gx {
namespace rt = qilin::rt;

namespace {

uint8_t g_tmem[1024 * 1024];  // TMEM: palettes live here (offsets in 512-byte units)

constexpr uint8_t c3(unsigned v) { return static_cast<uint8_t>((v << 5) | (v << 2) | (v >> 1)); }
constexpr uint8_t c4(unsigned v) { return static_cast<uint8_t>(v * 17); }
constexpr uint8_t c5(unsigned v) { return static_cast<uint8_t>((v << 3) | (v >> 2)); }
constexpr uint8_t c6(unsigned v) { return static_cast<uint8_t>((v << 2) | (v >> 4)); }

void put(uint8_t* p, unsigned r, unsigned g, unsigned b, unsigned a) {
    p[0] = static_cast<uint8_t>(r);
    p[1] = static_cast<uint8_t>(g);
    p[2] = static_cast<uint8_t>(b);
    p[3] = static_cast<uint8_t>(a);
}
void rgb565(uint8_t* p, uint16_t v) { put(p, c5(v >> 11), c6((v >> 5) & 63), c5(v & 31), 255); }
void rgb5a3(uint8_t* p, uint16_t v) {
    if (v & 0x8000) put(p, c5((v >> 10) & 31), c5((v >> 5) & 31), c5(v & 31), 255);
    else put(p, c4((v >> 8) & 15), c4((v >> 4) & 15), c4(v & 15), c3((v >> 12) & 7));
}
void ia8(uint8_t* p, uint8_t a, uint8_t i) { put(p, i, i, i, a); }
void palette(uint8_t* p, const uint8_t* tlut, unsigned index, unsigned format) {
    const uint8_t* e = tlut + 2 * index;
    const uint16_t v = static_cast<uint16_t>((e[0] << 8) | e[1]);
    switch (format) {
        case 0: ia8(p, e[0], e[1]); break;
        case 1: rgb565(p, v); break;
        default: rgb5a3(p, v); break;
    }
}


// (Below: sixteen texels, a tile's 32 bytes, to four rows of four pixels.)
template<bool HasAlpha> void decode_rgb16_tile(const uint8_t* src, uint8_t* dst, size_t pitch);
void decode_ia8_tile(const uint8_t* src, uint8_t* dst, size_t pitch);

// Expand the TLUT once, then write RGBA pixels with a single indexed copy.
// A clipped tile still advances by the full encoded row width.
template<bool FourBit>
void decode_indexed(const uint8_t* src, uint32_t w, uint32_t h, const uint8_t* tlut,
                    unsigned tf, uint8_t* out) {
    constexpr unsigned kEntries = FourBit ? 16 : 256;
    constexpr unsigned kTileHeight = FourBit ? 8 : 4;
    constexpr unsigned kSourcePitch = FourBit ? 4 : 8;
    uint8_t rgba[kEntries][4];
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
    const auto expand = tf == 0 ? decode_ia8_tile : tf == 1 ? decode_rgb16_tile<false> : decode_rgb16_tile<true>;
    for (unsigned i = 0; i < kEntries; i += 16) expand(tlut + 2 * i, rgba[i], 16);  // (its entries are texels of those formats)
#else
    for (unsigned i = 0; i < kEntries; ++i) palette(rgba[i], tlut, i, tf);
#endif

    const size_t pitch = size_t(w) * 4;
    for (uint32_t y0 = 0; y0 < h; y0 += kTileHeight) {
        const unsigned rows = std::min(h - y0, kTileHeight);
        for (uint32_t x0 = 0; x0 < w; x0 += 8, src += 32) {
            const unsigned columns = std::min(w - x0, 8u);
            for (unsigned y = 0; y < rows; ++y) {
                const uint8_t* row = src + y * kSourcePitch;
                uint8_t* dst = out + (size_t(y0) + y) * pitch + size_t(x0) * 4;
                if constexpr (FourBit) {
                    unsigned x = 0;
                    for (; x + 1 < columns; x += 2) {
                        const uint8_t pair = row[x / 2];
                        std::memcpy(dst + x * 4, rgba[pair >> 4], 4);
                        std::memcpy(dst + x * 4 + 4, rgba[pair & 15], 4);
                    }
                    if (x < columns) std::memcpy(dst + x * 4, rgba[row[x / 2] >> 4], 4);
                } else {
                    for (unsigned x = 0; x < columns; ++x) std::memcpy(dst + x * 4, rgba[row[x]], 4);
                }
            }
        }
    }
}

#if defined(__aarch64__) || defined(_M_ARM64)
constexpr auto kCmprRowOrder = [] {
    std::array<std::array<uint8_t, 16>, 256> order{};
    for (unsigned indices = 0; indices < order.size(); ++indices)
        for (unsigned pixel = 0; pixel < 4; ++pixel)
            for (unsigned channel = 0; channel < 4; ++channel)
                order[indices][4 * pixel + channel] = uint8_t(4 * ((indices >> (6 - 2 * pixel)) & 3) + channel);
    return order;
}();
#endif

void decode_cmpr(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* out) {
    static_assert(std::endian::native == std::endian::little);
    constexpr uint32_t kAlpha = 0xFF000000u;
    const size_t pitch = size_t(w) * 4;
    const auto expand = [](unsigned v) {
        return uint32_t(c5(v >> 11)) | (uint32_t(c6((v >> 5) & 63)) << 8) | (uint32_t(c5(v & 31)) << 16);
    };
    // Red and blue have room for their weighted sums in independent lanes.
    const auto mix = [](uint32_t a, uint32_t b, unsigned wa, unsigned wb, unsigned shift) {
        constexpr uint32_t kRB = 0x00FF00FFu, kG = 0x0000FF00u;
        const uint32_t rb = ((a & kRB) * wa + (b & kRB) * wb) >> shift;
        const uint32_t g = ((a & kG) * wa + (b & kG) * wb) >> shift;
        return (rb & kRB) | (g & kG);
    };
    for (uint32_t ty = 0; ty < h; ty += 8) {
        for (uint32_t tx = 0; tx < w; tx += 8, src += 32) {
            for (unsigned b = 0; b < 4; ++b) {
                const uint32_t bx = tx + (b & 1) * 4, by = ty + (b >> 1) * 4;
                if (bx >= w || by >= h) continue;
                const uint8_t* block = src + b * 8;
                const unsigned v0 = (block[0] << 8) | block[1], v1 = (block[2] << 8) | block[3];
                const uint32_t a = expand(v0), c = expand(v1);
                uint32_t colors[4] = {a | kAlpha, c | kAlpha, 0, 0};
                if (v0 > v1) {
                    colors[2] = mix(a, c, 5, 3, 3) | kAlpha;
                    colors[3] = mix(a, c, 3, 5, 3) | kAlpha;
                } else {
                    colors[3] = mix(a, c, 1, 1, 1);  // transparent, with the same RGB as index 2
                    colors[2] = colors[3] | kAlpha;
                }

                const unsigned rows = std::min(h - by, 4u), columns = std::min(w - bx, 4u);
#if defined(__aarch64__) || defined(_M_ARM64)
                const uint8x16_t table = vld1q_u8(reinterpret_cast<const uint8_t*>(colors));
#elif defined(__x86_64__) || defined(_M_X64)
                // An index's two bits as masks choose by exclusive or: low takes colour 0 to 1, high 0 to 2, both on to 3.
                const __m128i first = _mm_set1_epi32(int(colors[0])), low_turns = _mm_set1_epi32(int(colors[0] ^ colors[1])),
                              high_turns = _mm_set1_epi32(int(colors[0] ^ colors[2])),
                              both_turn = _mm_set1_epi32(int(colors[0] ^ colors[1] ^ colors[2] ^ colors[3]));
                const __m128i low_bit = _mm_setr_epi32(0x40, 0x10, 0x04, 0x01), high_bit = _mm_setr_epi32(0x80, 0x20, 0x08, 0x02);
#endif
                for (unsigned y = 0; y < rows; ++y) {
                    uint8_t* dst = out + (size_t(by) + y) * pitch + size_t(bx) * 4;
                    const unsigned indices = block[4 + y];
                    if (columns == 4) {
#if defined(__aarch64__) || defined(_M_ARM64)
                        vst1q_u8(dst, vqtbl1q_u8(table, vld1q_u8(kCmprRowOrder[indices].data())));
#elif defined(__x86_64__) || defined(_M_X64)
                        const __m128i v = _mm_set1_epi32(int(indices));
                        const __m128i low = _mm_cmpeq_epi32(_mm_and_si128(v, low_bit), low_bit), high = _mm_cmpeq_epi32(_mm_and_si128(v, high_bit), high_bit);
                        const __m128i turned = _mm_xor_si128(_mm_xor_si128(_mm_and_si128(low, low_turns), _mm_and_si128(high, high_turns)),
                                                             _mm_and_si128(_mm_and_si128(low, high), both_turn));
                        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_xor_si128(first, turned));
#else
                        const uint32_t row[] = {colors[indices >> 6], colors[(indices >> 4) & 3],
                                                colors[(indices >> 2) & 3], colors[indices & 3]};
                        std::memcpy(dst, row, sizeof row);
#endif
                    } else {
                        for (unsigned x = 0; x < columns; ++x)
                            std::memcpy(dst + x * 4, &colors[(indices >> (6 - 2 * x)) & 3], 4);
                    }
                }
            }
        }
    }
}

// A full RGBA8 tile stores the AR and GB byte pairs in separate planes.
// Interleave them in four-pixel rows, matching the host RGBA byte order.
void decode_rgba8_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
#if defined(__x86_64__) || defined(_M_X64)
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i ar = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));
        const __m128i gb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32 + y * 8));
        const __m128i rg = _mm_or_si128(_mm_srli_epi16(ar, 8), _mm_slli_epi16(gb, 8));
        const __m128i ba = _mm_or_si128(_mm_srli_epi16(gb, 8), _mm_slli_epi16(ar, 8));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(rg, ba));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + (y + 1) * pitch), _mm_unpackhi_epi16(rg, ba));
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
    static constexpr uint8_t kOrder[] = {1, 8, 9, 0, 3, 10, 11, 2, 5, 12, 13, 4, 7, 14, 15, 6};
    const uint8x16_t order = vld1q_u8(kOrder);
    for (unsigned y = 0; y < 4; ++y) {
        const uint8x16_t planes = vcombine_u8(vld1_u8(src + y * 8), vld1_u8(src + 32 + y * 8));
        vst1q_u8(dst + y * pitch, vqtbl1q_u8(planes, order));
    }
#else
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            const unsigned i = y * 8 + x * 2;
            put(dst + y * pitch + x * 4, src[i + 1], src[32 + i], src[33 + i], src[i]);
        }
    }
#endif
}

#if defined(__x86_64__) || defined(_M_X64)
// Decode eight big-endian RGB565 or RGB5A3 texels into two RGBA8 rows.
template<bool HasAlpha>
void decode_rgb16_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const auto expand5 = [](__m128i v) {
        v = _mm_and_si128(v, _mm_set1_epi16(31));
        return _mm_or_si128(_mm_slli_epi16(v, 3), _mm_srli_epi16(v, 2));
    };
    const auto expand4 = [](__m128i v) {
        return _mm_mullo_epi16(_mm_and_si128(v, _mm_set1_epi16(15)), _mm_set1_epi16(17));
    };
    const auto pair = [](__m128i low, __m128i high) { return _mm_or_si128(low, _mm_slli_epi16(high, 8)); };
    const auto select = [](__m128i mask, __m128i a, __m128i b) {
        return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
    };
    const __m128i opaque = _mm_set1_epi16(255);
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i raw = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));
        const __m128i v = _mm_or_si128(_mm_slli_epi16(raw, 8), _mm_srli_epi16(raw, 8));
        __m128i rg, ba;
        if constexpr (HasAlpha) {
            const __m128i rgb555 = _mm_srai_epi16(v, 15);
            const __m128i a3 = _mm_and_si128(_mm_srli_epi16(v, 12), _mm_set1_epi16(7));
            const __m128i alpha = _mm_or_si128(_mm_mullo_epi16(a3, _mm_set1_epi16(36)), _mm_srli_epi16(a3, 1));
            rg = select(rgb555, pair(expand5(_mm_srli_epi16(v, 10)), expand5(_mm_srli_epi16(v, 5))),
                        pair(expand4(_mm_srli_epi16(v, 8)), expand4(_mm_srli_epi16(v, 4))));
            ba = select(rgb555, pair(expand5(v), opaque), pair(expand4(v), alpha));
        } else {
            const __m128i g6 = _mm_and_si128(_mm_srli_epi16(v, 5), _mm_set1_epi16(63));
            const __m128i green = _mm_or_si128(_mm_slli_epi16(g6, 2), _mm_srli_epi16(g6, 4));
            rg = pair(expand5(_mm_srli_epi16(v, 11)), green);
            ba = pair(expand5(v), opaque);
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(rg, ba));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + (y + 1) * pitch), _mm_unpackhi_epi16(rg, ba));
    }
}
#elif defined(__aarch64__) || defined(_M_ARM64)
template<bool HasAlpha>
void decode_rgb16_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const auto expand5 = [](uint16x8_t v) {
        v = vandq_u16(v, vdupq_n_u16(31));
        return vorrq_u16(vshlq_n_u16(v, 3), vshrq_n_u16(v, 2));
    };
    const auto expand4 = [](uint16x8_t v) {
        return vmulq_n_u16(vandq_u16(v, vdupq_n_u16(15)), 17);
    };
    const auto pair = [](uint16x8_t low, uint16x8_t high) { return vsliq_n_u16(low, high, 8); };
    const uint16x8_t opaque = vdupq_n_u16(255);
    for (unsigned y = 0; y < 4; y += 2) {
        const uint16x8_t v = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(src + y * 8)));
        uint16x8_t rg, ba;
        if constexpr (HasAlpha) {
            const uint16x8_t rgb555 = vcgeq_u16(v, vdupq_n_u16(0x8000));
            const uint16x8_t a3 = vandq_u16(vshrq_n_u16(v, 12), vdupq_n_u16(7));
            const uint16x8_t alpha = vorrq_u16(vmulq_n_u16(a3, 36), vshrq_n_u16(a3, 1));
            rg = vbslq_u16(rgb555, pair(expand5(vshrq_n_u16(v, 10)), expand5(vshrq_n_u16(v, 5))),
                           pair(expand4(vshrq_n_u16(v, 8)), expand4(vshrq_n_u16(v, 4))));
            ba = vbslq_u16(rgb555, pair(expand5(v), opaque), pair(expand4(v), alpha));
        } else {
            const uint16x8_t g6 = vandq_u16(vshrq_n_u16(v, 5), vdupq_n_u16(63));
            const uint16x8_t green = vorrq_u16(vshlq_n_u16(g6, 2), vshrq_n_u16(g6, 4));
            rg = pair(expand5(vshrq_n_u16(v, 11)), green);
            ba = pair(expand5(v), opaque);
        }
        const uint16x8x2_t rows = vzipq_u16(rg, ba);
        vst1q_u8(dst + y * pitch, vreinterpretq_u8_u16(rows.val[0]));
        vst1q_u8(dst + (y + 1) * pitch, vreinterpretq_u8_u16(rows.val[1]));
    }
}
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
// These intensity formats share the three colour channels. Keep their
// expansion and interleaving in registers until the destination row is written.
uint8x8_t expand_nibbles(uint8x8_t v) { return vorr_u8(v, vshl_n_u8(v, 4)); }
void store_intensity(uint8_t* dst, uint8x8_t intensity, uint8x8_t alpha) {
    const uint8x8x4_t rgba{{intensity, intensity, intensity, alpha}};
    vst4_u8(dst, rgba);
}

void decode_i4_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    for (unsigned y = 0; y < 8; y += 2) {
        const uint8x8_t packed = vld1_u8(src + y * 4);
        const uint8x8x2_t rows = vzip_u8(vshr_n_u8(packed, 4), vand_u8(packed, vdup_n_u8(15)));
        for (unsigned r = 0; r < 2; ++r) {
            const uint8x8_t v = expand_nibbles(rows.val[r]);
            store_intensity(dst + (y + r) * pitch, v, v);
        }
    }
}

template<bool HasAlpha>
void decode_i8_ia4_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    for (unsigned y = 0; y < 4; ++y) {
        const uint8x8_t row = vld1_u8(src + y * 8);
        if constexpr (HasAlpha) {
            const uint8x8_t v = expand_nibbles(vand_u8(row, vdup_n_u8(15)));
            const uint8x8_t a = expand_nibbles(vshr_n_u8(row, 4));
            store_intensity(dst + y * pitch, v, a);
        } else {
            store_intensity(dst + y * pitch, row, row);
        }
    }
}

void decode_ia8_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    static constexpr uint8_t kOrder[] = {1, 1, 1, 0, 3, 3, 3, 2, 5, 5, 5, 4, 7, 7, 7, 6};
    const uint8x16_t order = vld1q_u8(kOrder);
    for (unsigned y = 0; y < 4; ++y) {
        const uint8x8_t row = vld1_u8(src + y * 8);
        const uint8x16_t input = vcombine_u8(row, row);
        vst1q_u8(dst + y * pitch, vqtbl1q_u8(input, order));
    }
}
#endif

#if defined(__x86_64__) || defined(_M_X64)
// The same with SSE2: sixteen intensities and alphas to four registers of pixels (i i i a).
void store_intensities(uint8_t* first, uint8_t* second, __m128i intensity, __m128i alpha) {
    const __m128i ii_low = _mm_unpacklo_epi8(intensity, intensity), ia_low = _mm_unpacklo_epi8(intensity, alpha);
    const __m128i ii_high = _mm_unpackhi_epi8(intensity, intensity), ia_high = _mm_unpackhi_epi8(intensity, alpha);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(first), _mm_unpacklo_epi16(ii_low, ia_low));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(first + 16), _mm_unpackhi_epi16(ii_low, ia_low));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(second), _mm_unpacklo_epi16(ii_high, ia_high));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(second + 16), _mm_unpackhi_epi16(ii_high, ia_high));
}
// Nibbles in the low half of each byte to bytes (v * 17).
__m128i expand_nibbles(__m128i v) { return _mm_or_si128(v, _mm_slli_epi16(v, 4)); }

void decode_i4_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const __m128i low = _mm_set1_epi8(15);
    for (unsigned y = 0; y < 8; y += 4) {
        const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 4));
        const __m128i left = expand_nibbles(_mm_and_si128(_mm_srli_epi16(packed, 4), low)), right = expand_nibbles(_mm_and_si128(packed, low));
        const __m128i a = _mm_unpacklo_epi8(left, right), b = _mm_unpackhi_epi8(left, right);
        store_intensities(dst + y * pitch, dst + (y + 1) * pitch, a, a);
        store_intensities(dst + (y + 2) * pitch, dst + (y + 3) * pitch, b, b);
    }
}

template<bool HasAlpha>
void decode_i8_ia4_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const __m128i low = _mm_set1_epi8(15);
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i rows = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));
        if constexpr (HasAlpha)
            store_intensities(dst + y * pitch, dst + (y + 1) * pitch, expand_nibbles(_mm_and_si128(rows, low)),
                              expand_nibbles(_mm_and_si128(_mm_srli_epi16(rows, 4), low)));
        else store_intensities(dst + y * pitch, dst + (y + 1) * pitch, rows, rows);
    }
}

void decode_ia8_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));  // alpha, intensity
        const __m128i i = _mm_srli_epi16(v, 8), ii = _mm_or_si128(i, _mm_slli_epi16(i, 8));
        const __m128i ia = _mm_or_si128(i, _mm_slli_epi16(v, 8));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(ii, ia));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + (y + 1) * pitch), _mm_unpackhi_epi16(ii, ia));
    }
}
#endif

struct Layout {
    unsigned x_shift, y_shift, byte_shift;  // powers of two for the tile dimensions and its size
    uint32_t bytes(uint32_t w, uint32_t h) const {
        const uint32_t across = (w + (1u << x_shift) - 1) >> x_shift;
        const uint32_t down = (h + (1u << y_shift) - 1) >> y_shift;
        return (across * down) << byte_shift;
    }
};

template<unsigned Width, unsigned Height, unsigned Bytes = 32, class Pixel, class FullTile = std::nullptr_t>
void decode_tiles(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* out, Pixel pixel, FullTile full_tile = nullptr) {
    const size_t pitch = size_t(w) * 4;
    for (uint32_t y0 = 0; y0 < h; y0 += Height) {
        const unsigned rows = std::min(h - y0, Height);
        for (uint32_t x0 = 0; x0 < w; x0 += Width, src += Bytes) {
            const unsigned columns = std::min(w - x0, Width);
            uint8_t* tile = out + size_t(y0) * pitch + size_t(x0) * 4;
            if constexpr (!std::is_same_v<FullTile, std::nullptr_t>) {
                if (rows == Height && columns == Width) {
                    full_tile(src, tile, pitch);
                    continue;
                }
            }
            for (unsigned y = 0; y < rows; ++y) {
                uint8_t* row = tile + y * pitch;
                for (unsigned x = 0; x < columns; ++x) pixel(src, y * Width + x, row + 4 * x);
            }
        }
    }
}

Layout layout(unsigned format) {
    switch (format) {
        case 0: case 8: case 14: return {3, 3, 5};  // I4, C4, CMPR: 8 x 8, 32 bytes
        case 1: case 2: case 9: return {3, 2, 5};   // I8, IA4, C8: 8 x 4, 32 bytes
        case 6: return {2, 2, 6};                   // RGBA8: 4 x 4, 64 bytes
        default: return {2, 2, 5};                  // IA8, RGB565, RGB5A3, C14X2: 4 x 4, 32 bytes
    }
}

}  // namespace

uint32_t texture_bytes(unsigned format, uint32_t w, uint32_t h) {
    return layout(format).bytes(w, h);
}

void decode_texture(unsigned format, const uint8_t* src, uint32_t w, uint32_t h, const uint8_t* tlut, unsigned tf,
                    uint8_t* out) {
    if (format == 14) return decode_cmpr(src, w, h, out);
    // Small mips can decode directly without paying to expand a whole palette.
    const uint64_t pixels = uint64_t(w) * h;
    if (format == 8 && pixels >= 64) return decode_indexed<true>(src, w, h, tlut, tf, out);
    if (format == 9 && pixels >= 1024) return decode_indexed<false>(src, w, h, tlut, tf, out);
    switch (format) {
        case 0: {  // I4
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                const uint8_t v = c4((tile[i / 2] >> ((i & 1) ? 0 : 4)) & 15);
                put(dst, v, v, v, v);
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<8, 8>(src, w, h, out, pixel, decode_i4_tile);
#else
            return decode_tiles<8, 8>(src, w, h, out, pixel);
#endif
        }
        case 1: {  // I8
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                const uint8_t v = tile[i];
                put(dst, v, v, v, v);
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<8, 4>(src, w, h, out, pixel, decode_i8_ia4_tile<false>);
#else
            return decode_tiles<8, 4>(src, w, h, out, pixel);
#endif
        }
        case 2: {  // IA4: alpha in the high nibble
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                ia8(dst, c4(tile[i] >> 4), c4(tile[i] & 15));
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<8, 4>(src, w, h, out, pixel, decode_i8_ia4_tile<true>);
#else
            return decode_tiles<8, 4>(src, w, h, out, pixel);
#endif
        }
        case 3: {  // IA8: alpha, then intensity
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                ia8(dst, tile[2 * i], tile[2 * i + 1]);
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<4, 4>(src, w, h, out, pixel, decode_ia8_tile);
#else
            return decode_tiles<4, 4>(src, w, h, out, pixel);
#endif
        }
        case 4: {  // RGB565
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                rgb565(dst, uint16_t((tile[2 * i] << 8) | tile[2 * i + 1]));
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<4, 4>(src, w, h, out, pixel, decode_rgb16_tile<false>);
#else
            return decode_tiles<4, 4>(src, w, h, out, pixel);
#endif
        }
        case 5: {  // RGB5A3
            const auto pixel = [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                rgb5a3(dst, uint16_t((tile[2 * i] << 8) | tile[2 * i + 1]));
            };
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
            return decode_tiles<4, 4>(src, w, h, out, pixel, decode_rgb16_tile<true>);
#else
            return decode_tiles<4, 4>(src, w, h, out, pixel);
#endif
        }
        case 6:  // RGBA8: AR pairs, then GB pairs
            return decode_tiles<4, 4, 64>(src, w, h, out, [](const uint8_t* tile, unsigned i, uint8_t* dst) {
                put(dst, tile[2 * i + 1], tile[32 + 2 * i], tile[33 + 2 * i], tile[2 * i]);
            }, decode_rgba8_tile);
        case 8:  // C4
            return decode_tiles<8, 8>(src, w, h, out, [&](const uint8_t* tile, unsigned i, uint8_t* dst) {
                palette(dst, tlut, (tile[i / 2] >> ((i & 1) ? 0 : 4)) & 15, tf);
            });
        case 9:  // C8
            return decode_tiles<8, 4>(src, w, h, out, [&](const uint8_t* tile, unsigned i, uint8_t* dst) {
                palette(dst, tlut, tile[i], tf);
            });
        case 10: {  // C14X2
            const auto decode = [&](auto color) {
                decode_tiles<4, 4>(src, w, h, out, [&](const uint8_t* tile, unsigned i, uint8_t* dst) {
                    const unsigned index = ((tile[2 * i] << 8) | tile[2 * i + 1]) & 0x3FFF;
                    color(dst, tlut + 2 * index);
                });
            };
            if (tf == 0) return decode([](uint8_t* dst, const uint8_t* e) { ia8(dst, e[0], e[1]); });
            if (tf == 1) return decode([](uint8_t* dst, const uint8_t* e) { rgb565(dst, uint16_t((e[0] << 8) | e[1])); });
            return decode([](uint8_t* dst, const uint8_t* e) { rgb5a3(dst, uint16_t((e[0] << 8) | e[1])); });
        }
        default:
            rt::fatal(nullptr, "texture format %u: not a GX texture format", format);
    }
}

namespace {

// Texture data already hashed since the GPU's texture cache was last
// invalidated (BP 0x66) or the frame began, by address and length. On the
// Wii the GPU keeps what it fetched until told to drop it, so a game that
// changes a texture in memory invalidates before drawing with it again: until
// then the data the GPU would use is the data hashed.
struct TextureHash {
    uint64_t value = 0;
    uint64_t epoch = 0;
    uint64_t stamp = 0;  // of its memory when it was hashed (memory_watch.hpp)
};
std::unordered_map<uint64_t, TextureHash> g_hashed;
uint64_t g_hash_epoch = 1;
const bool g_check_hashes = std::getenv("MKDD_CHECK_DECODE") != nullptr;
uint64_t g_places_serial = 1;  // one more whenever an entry of g_hashed or g_cache is gone (NearTexture)

void forget_texture_hashes() {
    // Keep nodes for hot addresses between frames so the next check can reuse
    // them. Clear old addresses in bulk before they grow beyond the cache.
    if (++g_hash_epoch == 0 || g_hashed.size() > 2 * kCacheEntries) g_hashed.clear(), ++g_places_serial;
    if (g_hash_epoch == 0) g_hash_epoch = 1;
}

void hash_again(TextureHash& cached, uint32_t address, const uint8_t* src, uint32_t bytes) {
    const uint32_t at = address & 0x03FFFFFFu;
    if (memory_same(at, bytes, cached.stamp)) {  // nothing was written to it
        if (g_check_hashes && hash_bytes(src, bytes) != cached.value && memory_same(at, bytes, cached.stamp)) [[unlikely]]
            rt::fatal(nullptr, "MKDD_CHECK_DECODE: the texture at %08X changed without its write being seen", at);
        cached.epoch = g_hash_epoch;
        return;
    }
    RecorderStats& st = recorder_stats();
    const uint64_t t0 = now_ns();
    const uint64_t stamp = memory_stamp(at, bytes);  // (before the bytes are read)
    cached = {hash_bytes(src, bytes), g_hash_epoch, stamp};
    st.hash_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    st.hashed_bytes.fetch_add(bytes, std::memory_order_relaxed);
}
TextureHash& hash_texture(uint32_t address, const uint8_t* src, uint32_t bytes) {
    const uint64_t key = uint64_t(address) << 32 | bytes;
    TextureHash& cached = g_hashed[key];
    if (cached.epoch != g_hash_epoch) hash_again(cached, address, src, bytes);
    return cached;
}

// `map`: the texture map it is for (0-7), for the report; 8: a palette load's source; 9: an EFB copy's destination.
// Null where it isn't all in MEM1, told once for each of the three: the caller does without. The console's GPU reads
// whatever its bus answers there and goes on; a pointer left over from a scene that is gone ended the game here.
const uint8_t* guest(uint32_t phys, uint32_t size, unsigned map) {
    const uint32_t a = phys & 0x03FFFFFFu;
    if (in_memory(a, size)) [[likely]] return rt::guest_ptr(0x80000000u | a);
    static std::atomic<bool> said[3];
    if (said[map < 8 ? 0 : map - 7].exchange(true, std::memory_order_relaxed)) return nullptr;
    const uint32_t reg = map < 8 ? (map < 4 ? 0x94u : 0xB4u) + map % 4 : map == 8 ? 0x64u : 0x4Bu;
    char from[96] = "unknown";
    if (g_bp_source) g_bp_source(reg, from, sizeof from);
    rt::log("gpu: %s %u: %u bytes at %08X are outside MEM1 (BP %02X, written from %s): %s (said once)",
            map < 8 ? "texture map" : map == 8 ? "the palette load" : "the memory under an EFB copy", map < 8 ? map : 0u, size, phys, reg, from,
            map < 8 ? "drawn without it" : map == 8 ? "left out" : "not looked at");
    return nullptr;
}

using Key = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint64_t>;  // address, format, w, h, levels, palette
struct Entry {
    int32_t id;
    uint64_t hash;
    uint64_t used;
    PackId native_pack{};
    std::optional<PackId> foreign_pack{};
    std::optional<PackId> selected_pack{};
    bool waiting = false;  // its replacement is pending or deferred
    size_t bytes = 0;      // decoded (RGBA8, every level)
};
using TextureCache = std::map<Key, Entry>;
TextureCache g_cache;
size_t g_cache_bytes = 0;

TextureCache::iterator release_texture(TextureCache::iterator it, Frame& frame) {
    frame.released.push_back(it->second.id);
    g_cache_bytes -= it->second.bytes;
    ++g_places_serial;
    return g_cache.erase(it);
}

void clear_texture_cache(Frame& frame) {
    for (const auto& [key, entry] : g_cache) frame.released.push_back(entry.id);
    g_cache.clear();
    ++g_places_serial;
    g_cache_bytes = 0;
}

// The textures lately bound, by a hash of their key: where their entry and their data's hash are, so that
// binding one again (after a cache invalidation or a palette load, hundreds of times a frame) doesn't
// search the two maps.
struct NearTexture {
    Key key{};
    uint64_t serial = 0;  // g_places_serial when it was put here: another now, and the pointers mean nothing
    TextureHash* hash = nullptr;
    Entry* entry = nullptr;
    uint32_t bytes = 0;
};
std::array<NearTexture, 512> g_near;
NearTexture& near_texture(uint32_t address, uint32_t image0, uint32_t levels, uint64_t palette_hash) {
    const uint64_t h = ((uint64_t{address} << 32) + (image0 & 0xFFFFFF) + (uint64_t{levels} << 24)) ^ palette_hash;
    return g_near[(h * 0x9E3779B97F4A7C15ull) >> 55];
}

struct PaletteHash {
    uint32_t offset = UINT32_MAX;
    uint64_t hash = 0;
};
// Keep the last palette of each index size until TMEM is written again.
std::array<PaletteHash, 3> g_palette_hashes;
struct CopyEntry {
    int32_t id;
    uint32_t width, height;
    uint32_t bits;  // its texels' (copy_bits)
    uint64_t ram;   // a hash of the memory under it when it was made
    uint64_t used;
};
std::map<uint32_t, CopyEntry> g_copies;
uint64_t g_copies_near = 0;  // a bit for each of 64 kinds of address a copy has been made to: none there, no search
constexpr uint64_t copy_near(uint32_t address) { return uint64_t{1} << ((address >> 5) * 0x9E3779B1u >> 26); }

// The last answer for each texture map: draws mostly reuse their textures,
// and the answer can only change with the map's registers, or when what
// texture_for reads may have changed: a cache invalidation (BP 0x66), a
// palette load, an EFB copy, a new frame. Any of those clears it.
struct Memo {
    uint32_t regs[5];  // mode0, mode1, image0, image3, tlut
    int32_t id;
    uint32_t w, h;
    bool valid;
};
Memo g_memo[8];
void forget_memo() {
    ++g_textures_serial;
    for (Memo& m : g_memo) m.valid = false;
}
int32_t g_next_id = 1;
uint64_t g_frame = 0;

// The bits a texel a copy of format `format` (Copy::format) writes to memory: R4 4; R8, RA4,
// A8, I8, G8, B8 8; RA8, RGB565, RGB5A3, RG8, GB8 16; RGBA8 32. 0: none known.
uint32_t copy_bits(uint32_t format) {
    switch (format & 0xFF) {
        case 0: return 4;
        case 1: case 2: case 7: case 8: case 9: case 10: return 8;
        case 3: case 4: case 5: case 11: case 12: return 16;
        case 6: return 32;
        default: return 0;
    }
}

// The memory under a copy of `bits` a texel (copy_bits; 0: as 32), all of it: a write anywhere in
// it (the CPU's, a heap's reuse) is seen. Hashed as textures are (again after a cache invalidation
// or a frame's end).
uint64_t ram_hash(uint32_t address, uint32_t w, uint32_t h, uint32_t bits) {
    const uint32_t n = texture_bytes(bits == 4 ? 0 : bits == 8 ? 1 : bits == 16 ? 3 : 6, w, h);
    const uint8_t* const src = guest(address, n, 9);
    return src ? hash_texture(address, src, n).value : 0;  // (no memory there that could change)
}

}  // namespace

// ---- texture packs (texture.hpp)
//
// The game's thread (the recorder's, which decodes) keeps what it knows of the packs in g_packs:
// the load folder's files by identity, what it has dumped, and the replacements read so far. The
// packs' thread (PackWorker) reads the load folder, reads and prepares replacements, and writes
// dumps; the two meet only under the worker's lock, at a decode that needs it and at a frame's end.

namespace {

static_assert(std::endian::native == std::endian::little, "pack_hash reads little-endian words: the names must be the same everywhere");

// The hash pack names are made of: their own, so that the cache's change check (hash_bytes) may change
// without renaming every pack's files. Four lanes of 8 bytes, then a full avalanche.
uint64_t pack_hash(const uint8_t* p, size_t n, uint64_t seed) {
    constexpr uint64_t m = 0x9FB21C651E98DF25ull;
    uint64_t a = seed ^ 0x243F6A8885A308D3ull, b = seed + 0x13198A2E03707344ull, c = ~seed ^ 0xA4093822299F31D0ull, d = seed * m + n;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        std::memcpy(v, p + i, 32);
        a = (a ^ v[0]) * m, a ^= a >> 29;
        b = (b ^ v[1]) * m, b ^= b >> 29;
        c = (c ^ v[2]) * m, c ^= c >> 29;
        d = (d ^ v[3]) * m, d ^= d >> 29;
    }
    uint64_t h = a ^ std::rotl(b, 16) ^ std::rotl(c, 32) ^ std::rotl(d, 48) ^ n;
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33, h *= 0xFF51AFD7ED558CCDull, h ^= h >> 33, h *= 0xC4CEB9FE1A85EC53ull, h ^= h >> 33;  // (MurmurHash3's finaliser)
    return h;
}

constexpr const char* kFormatNames[16] = {"I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8", nullptr,
                                          "C4", "C8", "C14X2", nullptr, nullptr, nullptr, "CMPR", nullptr};
constexpr bool has_palette(unsigned format) { return format >= 8 && format <= 10; }

struct PackIdHash {
    size_t operator()(const PackId& id) const { return size_t(id.texture ^ std::rotl(id.palette, 21)); }
};
// One Dolphin filename can replace textures drawn with different LOD ranges.
struct PackVariant {
    PackId id;
    uint32_t levels;
    uint32_t limit;
    bool operator==(const PackVariant&) const = default;
};
struct PackVariantHash {
    size_t operator()(const PackVariant& variant) const {
        return PackIdHash{}(variant.id) ^ (size_t(variant.levels) << 16) ^ variant.limit;
    }
};
// A file in the load folder, with what tells an edit of it (reading the folder again: packs_end_frame).
struct PackFile {
    std::filesystem::path path;
    std::filesystem::file_time_type time{};
    uintmax_t size = 0;
    bool operator==(const PackFile&) const = default;
};
struct PackFiles : std::unordered_map<PackId, PackFile, PackIdHash> {
    bool foreign = false;  // some have the names of pack_names.hpp: textures are looked for by those too
};

// A replacement made ready: every level, the largest first.
struct Replacement {
    uint32_t width = 0, height = 0, levels = 1;
    int8_t lod_shift = 0;
    std::vector<uint8_t> rgba;
};

std::atomic<uint32_t> g_largest_texture{0};  // (set_largest_texture)

// For an odd extent, an output texel covers up to three input texels
// on each axis. Weigh fractional overlaps so the last row and column count.
void downsample_odd_level(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h, uint32_t nw, uint32_t nh) {
    const uint64_t area = uint64_t{w} * h;
    for (uint32_t y = 0; y < nh; ++y) {
        const uint32_t top = y * h, bottom = top + h;
        for (uint32_t x = 0; x < nw; ++x) {
            const uint32_t left = x * w, right = left + w;
            std::array<uint64_t, 4> rgba{};
            for (uint32_t sy = top / nh; sy <= (bottom - 1) / nh; ++sy) {
                const uint32_t height = std::min(bottom, (sy + 1) * nh) - std::max(top, sy * nh);
                for (uint32_t sx = left / nw; sx <= (right - 1) / nw; ++sx) {
                    const uint32_t width = std::min(right, (sx + 1) * nw) - std::max(left, sx * nw);
                    const uint64_t weight = uint64_t{width} * height;
                    const uint8_t* pixel = src + (size_t(sy) * w + sx) * 4;
                    for (size_t channel = 0; channel < rgba.size(); ++channel)
                        rgba[channel] += weight * pixel[channel];
                }
            }
            uint8_t* pixel = dst + (size_t(y) * nw + x) * 4;
            for (size_t channel = 0; channel < rgba.size(); ++channel)
                pixel[channel] = static_cast<uint8_t>((rgba[channel] + area / 2) / area);
        }
    }
}

void downsample_level(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h, uint32_t nw, uint32_t nh) {
    if ((w > 1 && w % 2) || (h > 1 && h % 2)) {
        downsample_odd_level(src, dst, w, h, nw, nh);
        return;
    }
    // Two pixels by two (a pack's 4K texture has 22 million of them to go through), four at a time.
    uint32_t together = 0;
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
    if (w > 1 && h > 1) together = nw & ~3u;
    for (uint32_t y = 0; together && y < nh; ++y) {
        const uint8_t* const upper = src + size_t(2 * y) * w * 4;
        const uint8_t* const lower = upper + size_t(w) * 4;
        uint8_t* const to = dst + size_t(y) * nw * 4;
        for (uint32_t x = 0; x < together; x += 4) {
#if defined(__x86_64__) || defined(_M_X64)
            const auto half = [&](size_t at) {  // two pixels' sums, 16 bits a channel
                const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(upper + at)), b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(lower + at));
                const __m128i zero = _mm_setzero_si128();
                const __m128i left = _mm_add_epi16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
                const __m128i right = _mm_add_epi16(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero));
                const __m128i sum = _mm_add_epi16(_mm_unpacklo_epi64(left, right), _mm_unpackhi_epi64(left, right));
                return _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
            };
            _mm_storeu_si128(reinterpret_cast<__m128i*>(to + 4 * size_t(x)), _mm_packus_epi16(half(8 * size_t(x)), half(8 * size_t(x) + 16)));
#else
            const auto half = [&](size_t at) {
                const uint8x16_t a = vld1q_u8(upper + at), b = vld1q_u8(lower + at);
                const uint16x8_t left = vaddl_u8(vget_low_u8(a), vget_low_u8(b)), right = vaddl_u8(vget_high_u8(a), vget_high_u8(b));
                const uint16x8_t sum = vaddq_u16(vcombine_u16(vget_low_u16(left), vget_low_u16(right)), vcombine_u16(vget_high_u16(left), vget_high_u16(right)));
                return vrshrn_n_u16(sum, 2);
            };
            vst1q_u8(to + 4 * size_t(x), vcombine_u8(half(8 * size_t(x)), half(8 * size_t(x) + 16)));
#endif
        }
    }
#endif
    for (uint32_t y = 0; y < nh; ++y)
        for (uint32_t x = together; x < nw; ++x) {
            const uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
            const uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
            for (unsigned k = 0; k < 4; ++k) {
                const unsigned sum = src[(size_t(y0) * w + x0) * 4 + k] + src[(size_t(y0) * w + x1) * 4 + k] +
                                     src[(size_t(y1) * w + x0) * 4 + k] + src[(size_t(y1) * w + x1) * 4 + k];
                dst[(size_t(y) * nw + x) * 4 + k] = uint8_t((sum + 2) / 4);
            }
        }
}

// Each level is sized as the GPU expects, halving each extent down to one.
bool make_levels(Replacement& r) {
    size_t total = 0;
    for (uint32_t l = 0, w = r.width, h = r.height; l < r.levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) total += size_t(w) * h * 4;
    try {
        r.rgba.resize(total);
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1, w = r.width, h = r.height; l < r.levels; ++l) {
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        const uint8_t* src = r.rgba.data() + from;
        uint8_t* dst = r.rgba.data() + from + size_t(w) * h * 4;
        downsample_level(src, dst, w, h, nw, nh);
        from += size_t(w) * h * 4;
        w = nw, h = nh;
    }
    return true;
}

std::string utf8(const std::filesystem::path& p) { return qilin::utf8_path(p); }  // (never throws: odd Windows names)

// The packs' thread. Never destroyed (a dump still queued at exit is lost; the game's thread may
// be using it as static destructors run).
class PackWorker {
public:
    // What the game's thread takes at a frame's end once the load folder has been read.
    struct Config {
        uint64_t generation = 0;
        uint64_t dump_generation = 0;
        std::shared_ptr<const PackFiles> files;  // null: loading off
        std::filesystem::path load;              // the folder they were read from
        std::filesystem::path dump;              // empty: dumping off
        std::vector<PackId> failed_dumps;
        unsigned others = 0;                     // files in the load folder that aren't a texture's
        bool dump_refused = false;               // the dump folder can't be made
        bool load_complete = true;
    };
    struct Loaded {
        uint64_t generation;
        PackVariant variant;
        Replacement r;
    };

    PackWorker() {
        rt::start_thread([this] { run(); }).detach();
    }

    void configure(const std::filesystem::path& load, const std::filesystem::path& dump) {
        std::lock_guard l(lock_);
        if (dump != wanted_dump_) {
            ++dump_generation_;
            failed_dumps_.clear();
            for (const Dump& job : dumps_) dump_bytes_ -= job.rgba.capacity();
            dumps_.clear();
        }
        wanted_load_ = load, wanted_dump_ = dump, ++wanted_;
        loads_.clear();
        loaded_.clear();
        has_loaded_.store(false, std::memory_order_relaxed);
        cv_.notify_all();
    }
    // The configuration, if it is newer than `have`.
    bool take_config(uint64_t have, Config& out) {
        if (published_.load(std::memory_order_relaxed) == have) return false;
        std::lock_guard l(lock_);
        if (config_.generation == have || config_.generation != wanted_) return false;
        out = config_;
        if (out.dump_generation == dump_generation_) out.failed_dumps.swap(failed_dumps_);
        return true;
    }
    // A replacement wanted: the original's size and levels. False if it must be retried later.
    bool request(uint64_t generation, const PackVariant& variant, const std::filesystem::path& file, uint32_t width, uint32_t height) {
        std::lock_guard l(lock_);
        if (!can_request_locked(generation)) return false;
        loads_.push_back({generation, variant, file, width, height});
        cv_.notify_all();
        return true;
    }
    bool can_request(uint64_t generation) {
        std::lock_guard l(lock_);
        return can_request_locked(generation);
    }
    void set_texture_limit(uint32_t limit) {
        std::lock_guard l(lock_);
        texture_limit_ = limit;
        std::erase_if(loads_, [limit](const Load& job) { return job.variant.limit != limit; });
        std::erase_if(loaded_, [limit](const Loaded& result) { return result.variant.limit != limit; });
        has_loaded_.store(!loaded_.empty(), std::memory_order_relaxed);
        idle_cv_.notify_all();
    }
    std::vector<Loaded> take_loaded(uint64_t generation) {
        if (!has_loaded_.load(std::memory_order_relaxed)) return {};
        std::lock_guard l(lock_);
        if (config_.generation != generation) return {};
        std::vector<Loaded> out;
        out.swap(loaded_);
        has_loaded_.store(false, std::memory_order_relaxed);
        return out;
    }
    // A texture to write (its first level). False if 64 MB are already waiting to be written.
    bool dump(uint64_t generation, const PackId& id, std::filesystem::path file, uint32_t width, uint32_t height, std::vector<uint8_t> rgba) {
        if (!width || !height || rgba.size() % 4 || uint64_t(width) * height != rgba.size() / 4) return false;
        std::lock_guard l(lock_);
        const size_t bytes = rgba.capacity();
        if (generation != dump_generation_ || wanted_dump_.empty() || bytes > kDumpBacklog - dump_bytes_) return false;
        dumps_.push_back({id, std::move(file), width, height, std::move(rgba)});
        dump_bytes_ += bytes;
        cv_.notify_all();
        return true;
    }
    void wait_idle() {
        std::unique_lock l(lock_);
        idle_cv_.wait(l, [&] { return !busy_ && wanted_ == config_.generation && loads_.empty() && dumps_.empty(); });
    }

private:
    static constexpr size_t kDumpBacklog = size_t{64} << 20;
    static constexpr size_t kPendingLoads = 8;
    static constexpr unsigned kLoadsBeforeDump = 4;

    bool can_request_locked(uint64_t generation) const {
        return generation == wanted_ && loads_.size() + loaded_.size() + size_t(loading_) < kPendingLoads;
    }

    struct Load {
        uint64_t generation;
        PackVariant variant;
        std::filesystem::path file;
        uint32_t width, height;
    };
    struct Dump {
        PackId id;
        std::filesystem::path file;
        uint32_t width, height;
        std::vector<uint8_t> rgba;
    };

    void run() {
        set_this_thread_priority(Priority::background);  // (never ahead of a frame)
        unsigned loads_before_dump = 0;
        std::unique_lock l(lock_);
        for (;;) {
            idle_cv_.notify_all();
            cv_.wait(l, [&] { return wanted_ != config_.generation || !loads_.empty() || !dumps_.empty(); });
            busy_ = true;
            if (wanted_ != config_.generation) {  // first: what the rest is for
                const uint64_t generation = wanted_, dump_generation = dump_generation_;
                const std::filesystem::path load = wanted_load_, dump = wanted_dump_;
                l.unlock();
                Config c = scan(load, dump);
                c.generation = generation, c.dump_generation = dump_generation;
                l.lock();
                if (generation == wanted_) {
                    if (!c.load_complete && c.load == config_.load && config_.files) {
                        rt::log("texture packs: keeping the previous scan of %s", utf8(c.load).c_str());
                        c.files = config_.files;
                    }
                    g_pack_files.store(c.files ? c.files->size() : 0, std::memory_order_relaxed);
                    g_pack_others.store(c.others, std::memory_order_relaxed), g_pack_unread.store(0, std::memory_order_relaxed);
                    g_pack_read.store(c.files ? 1 : 0, std::memory_order_relaxed);
                    g_dump_failures.store(c.dump_refused ? 1 : 0, std::memory_order_relaxed);
                    config_ = std::move(c);
                    published_.store(config_.generation, std::memory_order_relaxed);
                }
            } else if (!loads_.empty() && (dumps_.empty() || loads_before_dump < kLoadsBeforeDump)) {
                if (!dumps_.empty()) ++loads_before_dump;
                const Load job = std::move(loads_.front());
                loads_.pop_front();
                loading_ = true;
                l.unlock();
                Loaded done{job.generation, job.variant, prepare(job)};
                l.lock();
                loading_ = false;
                if (job.generation == wanted_ && job.variant.limit == texture_limit_) {
                    loaded_.push_back(std::move(done));
                    has_loaded_.store(true, std::memory_order_relaxed);
                }
            } else {
                loads_before_dump = 0;
                Dump job = std::move(dumps_.front());
                dumps_.pop_front();
                const uint64_t generation = dump_generation_;
                l.unlock();
                const bool saved = write(job);
                l.lock();
                if (!saved && generation == dump_generation_) failed_dumps_.push_back(job.id);
                dump_bytes_ -= job.rgba.capacity();
            }
            busy_ = false;
        }
    }

    static Config scan(const std::filesystem::path& load, const std::filesystem::path& dump) {
        Config c;
        std::error_code ec;
        if (!dump.empty()) {
            std::filesystem::create_directories(rt::storage_path(dump), ec);
            if (ec) {  // (a player's folder: said, and the game goes on without dumping)
                rt::log("texture packs: cannot make the dump folder %s: %s; not dumping", utf8(dump).c_str(), ec.message().c_str());
                c.dump_refused = true;
            } else {
                c.dump = dump;
                rt::log("texture packs: dumping textures to %s", utf8(dump).c_str());
            }
        }
        if (load.empty()) return c;
        c.load = load;
        const auto disk_load = rt::storage_path(load);
        auto files = std::make_shared<PackFiles>();
        std::filesystem::create_directories(disk_load, ec);
        unsigned others = 0;
        const auto options = std::filesystem::directory_options::follow_directory_symlink;
        const std::filesystem::recursive_directory_iterator end;
        auto it = ec ? end : std::filesystem::recursive_directory_iterator(disk_load, options, ec);
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code entry_error;
            const auto status = it->status(entry_error);
            if (entry_error == std::errc::no_such_file_or_directory) continue;
            if (entry_error) {
                ec = entry_error;
                break;
            }
            if (std::filesystem::is_directory(status)) {
                // Directory links may point outside the pack, but revisiting
                // an ancestor here would recurse into the same tree again.
                auto parent = it->path().parent_path();
                for (int depth = it.depth(); depth >= 0; --depth, parent = parent.parent_path()) {
                    if (std::filesystem::equivalent(it->path(), parent, entry_error)) {
                        it.disable_recursion_pending();
                        break;
                    }
                }
                continue;
            }
            if (!std::filesystem::is_regular_file(status)) continue;
            PackId id;
            if (const std::string name = utf8(it->path().filename()); parse_foreign_pack_name(name, id)) {
                files->foreign = true;
            } else if (!parse_pack_name(name, id)) {
                ++others;
                continue;
            }
            const auto stamp = it->last_write_time(entry_error);
            if (entry_error) {
                ec = entry_error;
                break;
            }
            const auto size = it->file_size(entry_error);
            if (entry_error) {
                ec = entry_error;
                break;
            }
            PackFile candidate{it->path(), stamp, size};
            const auto [at, added] = files->emplace(id, candidate);
            if (!added) {
                if (utf8(candidate.path.lexically_relative(disk_load)) < utf8(at->second.path.lexically_relative(disk_load)))
                    std::swap(candidate, at->second);
                rt::log("texture packs: using %s; ignoring duplicate %s", utf8(at->second.path).c_str(), utf8(candidate.path).c_str());
            }
        }
        if (ec) {
            c.load_complete = false;
            rt::log("texture packs: cannot read all of the folder %s: %s", utf8(load).c_str(), ec.message().c_str());
        }
        if (!files->empty() || others)
            rt::log("texture packs: %zu replacements in %s%s", files->size(), utf8(load).c_str(),
                    others ? (", " + std::to_string(others) + " other files there ignored (not named as a texture's)").c_str() : "");
        c.files = std::move(files), c.others = others;
        return c;
    }

    static Replacement prepare(const Load& job) {
        Replacement r;
        std::string error;
        if (!qilin::host::load_png(job.file, r.width, r.height, r.rgba, error) || r.rgba.empty()) {
            rt::log("texture packs: cannot read %s: %s; trying another match or the game's texture", utf8(job.file).c_str(), error.c_str());
            g_pack_unread.fetch_add(1, std::memory_order_relaxed);
            return {};
        }
        // Larger than the GPU's textures may be: halved (as its next level would be) until it fits.
        for (const uint32_t most = job.variant.limit; most && (r.width > most || r.height > most);) {
            const uint32_t nw = std::max(1u, r.width / 2), nh = std::max(1u, r.height / 2);
            std::vector<uint8_t> pixels;
            try {
                pixels.resize(size_t(nw) * nh * 4);
            } catch (const std::bad_alloc&) {
                rt::log("texture packs: cannot shrink %s in memory; the game's own texture is drawn", utf8(job.file).c_str());
                return {};
            }
            downsample_level(r.rgba.data(), pixels.data(), r.width, r.height, nw, nh);
            r.rgba = std::move(pixels);
            r.width = nw, r.height = nh;
        }
        // Its size against the original's in powers of 2 (by area: a replacement of another shape too).
        const double ratio = (double(r.width) * r.height) / (double(job.width) * job.height);
        const int shift = int(std::lround(std::log2(ratio) / 2.0));
        if (job.variant.levels > 1) {
            const int most = int(std::bit_width(std::max(r.width, r.height)));
            r.levels = uint32_t(std::clamp(int(job.variant.levels) + shift, 1, most));
            r.lod_shift = int8_t(std::clamp(shift, -15, 15));
            if (!make_levels(r)) {
                r.levels = 1;
                r.lod_shift = 0;
            }
        }
        return r;
    }

    static bool write(const Dump& job) {
        std::string error;
        const auto result = qilin::host::save_new_png(job.file, job.width, job.height, job.rgba.data(), error);
        if (result == qilin::host::NewPng::kept) {
            g_pack_kept.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (result != qilin::host::NewPng::written) {
            g_dump_failures.fetch_add(1, std::memory_order_relaxed);
            static std::atomic<unsigned> said{0};  // (a full disk would say it for every texture: the first few)
            if (said.fetch_add(1, std::memory_order_relaxed) < 5) rt::log("texture packs: cannot write %s: %s", utf8(job.file).c_str(), error.c_str());
            return false;
        }
        g_pack_dumped.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

public:
    static inline std::atomic<uint64_t> g_pack_read{0}, g_pack_others{0}, g_pack_unread{0}, g_dump_failures{0};  // (the first: the folder was looked at)
    static inline std::atomic<uint64_t> g_pack_files{0}, g_pack_dumped{0}, g_pack_kept{0};

private:
    std::mutex lock_;
    std::condition_variable cv_, idle_cv_;
    uint64_t wanted_ = 0;  // configure's count; config_.generation: the one read
    uint64_t dump_generation_ = 0;
    uint32_t texture_limit_ = 0;
    std::filesystem::path wanted_load_, wanted_dump_;
    Config config_;
    // The game can skip locking while there's nothing to take. The queues and config are still read under the lock.
    std::atomic<uint64_t> published_{0};
    std::atomic<bool> has_loaded_{false};
    std::deque<Load> loads_;
    std::deque<Dump> dumps_;
    std::vector<PackId> failed_dumps_;
    size_t dump_bytes_ = 0;
    std::vector<Loaded> loaded_;
    bool busy_ = false;
    bool loading_ = false;
};

std::atomic<PackWorker*> g_worker{nullptr};
std::mutex& g_worker_lock = *new std::mutex;  // (never destroyed, as the worker)

// The game's thread's side.
struct Packs {
    uint64_t generation = 0, dump_generation = 0;
    std::shared_ptr<const PackFiles> files;
    std::filesystem::path load, dump;
    uint32_t texture_limit = 0;
    bool active = false;  // files to replace, or dumping: textures are hashed for their identity
    std::unordered_set<PackId, PackIdHash> dumped;
    std::unordered_set<PackVariant, PackVariantHash> requested;
    bool deferred_loads = false;
    // The replacements read, up to kReady bytes (the oldest let go first, read again if wanted again).
    static constexpr size_t kReady = size_t{256} << 20;
    std::unordered_map<PackVariant, std::shared_ptr<const Replacement>, PackVariantHash> ready;
    std::deque<PackVariant> order;
    size_t ready_bytes = 0;
    // Places in memory (address, format, size) a texture was dumped from: when, and how many times
    // running the one before was less than kQuick frames earlier.
    struct Place {
        uint64_t frame;
        uint32_t quick;
    };
    static constexpr uint64_t kQuick = 30;
    static constexpr uint32_t kQuickMost = 3;
    std::unordered_map<uint64_t, Place> places;
};
Packs g_packs;
std::atomic<uint64_t> g_pack_hashed{0}, g_pack_hash_ns{0}, g_pack_replaced{0}, g_pack_skipped{0}, g_pack_dropped{0};

void dump_texture(const Texture& t, const PackId& id, unsigned format, uint32_t address) {
    if (g_packs.dumped.contains(id)) return;
    const uint64_t key = (uint64_t(address) << 32 | uint64_t(format) << 24 | uint64_t(t.width) << 12 | t.height) * 0x9E3779B97F4A7C15ull;
    const auto [it, first] = g_packs.places.try_emplace(key, Packs::Place{g_frame, 0});
    if (!first) {
        Packs::Place& p = it->second;
        p.quick = g_frame - p.frame < Packs::kQuick ? p.quick + 1 : 0;
        p.frame = g_frame;
        if (p.quick >= Packs::kQuickMost) {
            if (g_pack_skipped.fetch_add(1, std::memory_order_relaxed) == 0)
                rt::log("texture packs: the %s %ux%u texture at %08X changes every few frames: not dumped while it does", kFormatNames[format],
                        t.width, t.height, address);
            return;
        }
    }
    std::vector<uint8_t> base(t.rgba.begin(), t.rgba.begin() + ptrdiff_t(size_t(t.width) * t.height * 4));
    if (!g_worker.load(std::memory_order_acquire)->dump(g_packs.dump_generation, id, g_packs.dump / pack_name(id, format, t.width, t.height), t.width, t.height, std::move(base))) {
        g_pack_dropped.fetch_add(1, std::memory_order_relaxed);  // (not marked dumped: the next decode tries again)
        return;
    }
    g_packs.dumped.insert(id);
}

void pack_texture(Texture& t, Entry& entry, unsigned format, uint32_t address, const uint8_t* data, size_t bytes, const uint8_t* palette,
                  size_t palette_bytes, unsigned palette_format) {
    const uint64_t t0 = now_ns();
    entry.native_pack = pack_id(format, t.width, t.height, t.levels, data, bytes, palette, palette_bytes, palette_format);
    if (g_packs.files && g_packs.files->foreign)
        entry.foreign_pack = foreign_pack_id(format, t.width, t.height, data, texture_bytes(format, t.width, t.height), palette, palette_bytes);
    g_pack_hashed.fetch_add(1, std::memory_order_relaxed);
    g_pack_hash_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    if (!g_packs.dump.empty() && kFormatNames[format]) dump_texture(t, entry.native_pack, format, address);
    if (!g_packs.files) return;
    const std::array candidates{std::optional{entry.native_pack}, entry.foreign_pack,
                                entry.foreign_pack.transform(foreign_any_palette)};
    for (const auto& id : candidates) {
        if (!id) break;
        const auto file = g_packs.files->find(*id);
        if (file == g_packs.files->end()) continue;
        const PackVariant variant{*id, t.levels, g_packs.texture_limit};
        if (const auto r = g_packs.ready.find(variant); r != g_packs.ready.end()) {
            const auto& with = r->second;
            if (with->rgba.empty()) continue;
            entry.selected_pack = id;
            t.width = with->width, t.height = with->height, t.levels = with->levels, t.lod_shift = with->lod_shift;
            t.replaced = std::shared_ptr<const std::vector<uint8_t>>(with, &with->rgba);
            t.rgba = {};
            g_pack_replaced.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (!g_packs.requested.contains(variant)) {
            auto* worker = g_worker.load(std::memory_order_acquire);
            if (worker->request(g_packs.generation, variant, file->second.path, t.width, t.height))
                g_packs.requested.insert(variant);
            else
                g_packs.deferred_loads = true;
        }
        entry.selected_pack = id;
        entry.waiting = true;
        return;
    }
}

}  // namespace

PackId pack_id(unsigned format, uint32_t width, uint32_t height, uint32_t levels, const uint8_t* data, size_t bytes, const uint8_t* palette,
               size_t palette_bytes, unsigned palette_format) {
    PackId id;
    const uint64_t shape = uint64_t(format) << 56 | uint64_t(levels) << 48 | uint64_t(width) << 24 | height;
    id.texture = pack_hash(data, bytes, shape);
    if (has_palette(format) && palette) id.palette = pack_hash(palette, palette_bytes, 0x50414C00u | palette_format);
    return id;
}

std::string texture_format_name(unsigned format) {
    return format < 16 && kFormatNames[format] ? kFormatNames[format] : "F" + std::to_string(format);
}

std::string pack_name(const PackId& id, unsigned format, uint32_t width, uint32_t height) {
    char name[96];
    if (has_palette(format))
        std::snprintf(name, sizeof name, "%016llx_%s_%ux%u_%016llx.png", static_cast<unsigned long long>(id.texture),
                      texture_format_name(format).c_str(), width, height, static_cast<unsigned long long>(id.palette));
    else
        std::snprintf(name, sizeof name, "%016llx_%s_%ux%u.png", static_cast<unsigned long long>(id.texture), texture_format_name(format).c_str(),
                      width, height);
    return name;
}

bool parse_pack_name(std::string_view name, PackId& id) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    std::string s(name);
    for (char& c : s) c = lower(c);
    if (!s.ends_with(".png")) return false;
    s.resize(s.size() - 4);
    std::vector<std::string_view> parts;
    for (size_t at = 0;;) {
        const size_t end = s.find('_', at);
        parts.emplace_back(std::string_view(s).substr(at, end == std::string::npos ? std::string::npos : end - at));
        if (end == std::string::npos) break;
        at = end + 1;
    }
    const auto hex = [](std::string_view v, uint64_t& out) {
        if (v.size() != 16) return false;
        out = 0;
        for (char c : v) {
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) return false;
            out = out << 4 | unsigned(d);
        }
        return true;
    };
    if (parts.size() != 3 && parts.size() != 4) return false;
    unsigned format = 16;
    for (unsigned f = 0; f < 16; ++f) {
        if (!kFormatNames[f]) continue;
        const std::string_view token = kFormatNames[f];
        if (std::ranges::equal(parts[1], token, [&](char a, char b) { return a == lower(b); })) format = f;
    }
    if (format == 16 || (parts.size() == 4) != has_palette(format)) return false;
    const auto dimension = [](std::string_view text) {
        const char* end = text.data() + text.size();
        unsigned value = 0;
        const auto parsed = std::from_chars(text.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end && value > 0 && value <= 1024;
    };
    const std::string_view size = parts[2];
    const auto x = size.find('x');
    if (x == size.npos || !dimension(size.substr(0, x)) || !dimension(size.substr(x + 1))) return false;
    PackId parsed;
    if (!hex(parts[0], parsed.texture) || (parts.size() == 4 && !hex(parts[3], parsed.palette))) return false;
    id = parsed;
    return true;
}

void set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump) {
    const auto absolute_folder = [](const std::filesystem::path& folder) -> std::filesystem::path {
        if (folder.empty()) return {};
        std::error_code error;
        if (!rt::valid_file_path(folder)) error = std::make_error_code(std::errc::invalid_argument);
        const auto absolute = error ? std::filesystem::path{} : std::filesystem::absolute(folder, error);
        if (error) rt::log("texture packs: cannot resolve %s: %s", utf8(folder).c_str(), error.message().c_str());
        return absolute;
    };
    const auto load_root = absolute_folder(load), dump_root = absolute_folder(dump);
    std::lock_guard l(g_worker_lock);
    PackWorker* w = g_worker.load(std::memory_order_acquire);
    if (!w) {
        if (load_root.empty() && dump_root.empty()) return;  // (nothing yet, nothing wanted)
        try {
            w = new PackWorker;
        } catch (const std::system_error&) {
            rt::log("textures: the system has no thread for texture packs: they are off");
            return;
        }
        g_worker.store(w, std::memory_order_release);
    }
    w->configure(load_root, dump_root);
}

void set_largest_texture(uint32_t pixels) { g_largest_texture.store(pixels, std::memory_order_relaxed); }

void wait_texture_packs() {
    if (PackWorker* w = g_worker.load(std::memory_order_acquire)) w->wait_idle();
}

PackStats texture_pack_stats() {
    PackStats s;
    s.files = PackWorker::g_pack_files.load(std::memory_order_relaxed);
    s.read = PackWorker::g_pack_read.load(std::memory_order_relaxed) != 0, s.others = PackWorker::g_pack_others.load(std::memory_order_relaxed);
    s.unread = PackWorker::g_pack_unread.load(std::memory_order_relaxed), s.not_dumped = PackWorker::g_dump_failures.load(std::memory_order_relaxed);
    s.hashed = g_pack_hashed.load(std::memory_order_relaxed), s.hash_ns = g_pack_hash_ns.load(std::memory_order_relaxed);
    s.replaced = g_pack_replaced.load(std::memory_order_relaxed);
    s.dumped = PackWorker::g_pack_dumped.load(std::memory_order_relaxed), s.kept = PackWorker::g_pack_kept.load(std::memory_order_relaxed);
    s.skipped = g_pack_skipped.load(std::memory_order_relaxed), s.dropped = g_pack_dropped.load(std::memory_order_relaxed);
    return s;
}

namespace {
void packs_take_loaded(PackWorker* w, Frame& frame);

void packs_retry_deferred(PackWorker* w) {
    if (!g_packs.deferred_loads || !g_packs.files || !w->can_request(g_packs.generation)) return;
    g_packs.deferred_loads = false;
    // The original remains cached while the worker is full. Reuse its recorded dimensions and pack ID.
    for (const auto& [key, entry] : g_cache) {
        if (!entry.waiting || !entry.selected_pack) continue;
        const auto& [address, format, width, height, levels, palette] = key;
        const PackVariant variant{*entry.selected_pack, levels, g_packs.texture_limit};
        if (g_packs.requested.contains(variant)) continue;
        const auto file = g_packs.files->find(variant.id);
        if (file == g_packs.files->end()) continue;
        if (!w->request(g_packs.generation, variant, file->second.path, width, height)) {
            g_packs.deferred_loads = true;
            return;
        }
        g_packs.requested.insert(variant);
    }
}

// The same folders read again (the menu's Reload): only the textures whose file is new, edited or
// gone are made again, and those whose replacement was still being read (asked again under the new
// generation); the replacements read and the textures drawn from them stay.
void packs_reread(const PackFiles& now, const std::vector<PackId>& failed_dumps, Frame& frame) {
    std::unordered_set<PackId, PackIdHash> changed;
    size_t gone = 0;
    for (const auto& [id, file] : now)
        if (const auto o = g_packs.files->find(id); o == g_packs.files->end() || !(o->second == file)) changed.insert(id);
    for (const auto& [id, file] : *g_packs.files)
        if (!now.contains(id)) changed.insert(id), ++gone;
    rt::log("texture packs: the folder read again: %zu replacements new or edited, %zu gone", changed.size() - gone, gone);
    g_packs.requested.clear();  // configure cancelled requests for the previous generation
    g_packs.deferred_loads = false;
    std::erase_if(g_packs.ready, [&](const auto& pair) {
        const auto& [variant, replacement] = pair;
        if (replacement->rgba.empty()) changed.insert(variant.id);
        else if (!changed.contains(variant.id)) return false;
        g_packs.ready_bytes -= replacement->rgba.capacity();
        return true;
    });
    std::erase_if(g_packs.order, [](const PackVariant& variant) { return !g_packs.ready.contains(variant); });
    // The next draw decodes failed dumps again. Keep successful dumps and unchanged replacements.
    for (const PackId& id : failed_dumps) {
        g_packs.dumped.erase(id);
        changed.insert(id);
    }
    // A newly added candidate can take priority over a texture already using another name.
    const bool first_foreign = now.foreign && !g_packs.files->foreign;
    for (auto it = g_cache.begin(); it != g_cache.end();) {
        const Entry& entry = it->second;
        if (entry.waiting || changed.contains(entry.native_pack) ||
            (entry.foreign_pack && (changed.contains(*entry.foreign_pack) || changed.contains(foreign_any_palette(*entry.foreign_pack)))) ||
            (first_foreign && !entry.selected_pack)) {
            it = release_texture(it, frame);
        } else {
            ++it;
        }
    }
}

// At a frame's end (the game's thread): a new configuration taken (every texture decoded again, to be
// dumped or replaced as it now says; the same folders again, only what changed: packs_reread), and
// replacements that have arrived put in the cache's way.
void packs_end_frame(Frame& frame) {
    PackWorker* w = g_worker.load(std::memory_order_acquire);
    if (!w) return;
    const auto limit = g_largest_texture.load(std::memory_order_relaxed);
    if (limit != g_packs.texture_limit) {
        g_packs.texture_limit = limit;
        w->set_texture_limit(limit);
        g_packs.requested.clear(), g_packs.ready.clear(), g_packs.order.clear();
        g_packs.ready_bytes = 0;
        g_packs.deferred_loads = false;
        if (g_packs.files && !g_packs.files->empty()) clear_texture_cache(frame);
    }
    PackWorker::Config c;
    if (w->take_config(g_packs.generation, c)) {
        const bool was = g_packs.active;
        if (was && g_packs.files && c.files && c.load == g_packs.load) {
            packs_reread(*c.files, c.failed_dumps, frame);
            if (c.dump_generation != g_packs.dump_generation || c.dump != g_packs.dump) {
                g_packs.dumped.clear(), g_packs.places.clear();
                if (!c.dump.empty()) clear_texture_cache(frame);
            }
            g_packs.generation = c.generation, g_packs.files = std::move(c.files);
            g_packs.dump_generation = c.dump_generation, g_packs.dump = std::move(c.dump);
            g_packs.active = !g_packs.files->empty() || !g_packs.dump.empty();
            if (!g_packs.active) clear_texture_cache(frame);
            packs_take_loaded(w, frame);
            packs_retry_deferred(w);
            return;
        }
        g_packs.generation = c.generation, g_packs.dump_generation = c.dump_generation;
        g_packs.files = std::move(c.files), g_packs.load = std::move(c.load), g_packs.dump = std::move(c.dump);
        g_packs.active = (g_packs.files && !g_packs.files->empty()) || !g_packs.dump.empty();
        g_packs.dumped.clear(), g_packs.requested.clear(), g_packs.ready.clear(), g_packs.order.clear(), g_packs.places.clear();
        g_packs.ready_bytes = 0;
        g_packs.deferred_loads = false;
        if (was || g_packs.active) clear_texture_cache(frame);
    }
    packs_take_loaded(w, frame);
    packs_retry_deferred(w);
}

// Replacements that have arrived put in the cache's way (packs_end_frame).
void packs_take_loaded(PackWorker* w, Frame& frame) {
    auto got = w->take_loaded(g_packs.generation);
    if (got.empty()) return;
    std::unordered_set<PackVariant, PackVariantHash> completed;
    completed.reserve(got.size());
    for (PackWorker::Loaded& d : got) {
        if (d.generation != g_packs.generation || d.variant.limit != g_packs.texture_limit) continue;
        g_packs.requested.erase(d.variant);
        const auto [at, added] = g_packs.ready.try_emplace(d.variant);
        if (!added) continue;
        at->second = std::make_shared<const Replacement>(std::move(d.r));
        g_packs.ready_bytes += at->second->rgba.capacity();
        g_packs.order.push_back(d.variant);
        completed.insert(d.variant);
    }
    if (!completed.empty()) {
        for (auto it = g_cache.begin(); it != g_cache.end();)
            if (it->second.waiting && it->second.selected_pack &&
                completed.contains({*it->second.selected_pack, std::get<4>(it->first), g_packs.texture_limit})) {
                it = release_texture(it, frame);
            } else {
                ++it;
            }
    }
    while (g_packs.ready_bytes > Packs::kReady && g_packs.order.size() > 1) {
        const PackVariant oldest = g_packs.order.front();
        g_packs.order.pop_front();
        if (const auto it = g_packs.ready.find(oldest); it != g_packs.ready.end()) {
            g_packs.ready_bytes -= it->second->rgba.capacity();
            g_packs.ready.erase(it);
        }
    }
}
}  // namespace

static int32_t texture_lookup(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& w, uint32_t& h, uint32_t mode0,
                              uint32_t mode1, uint32_t image0, uint32_t image3, uint32_t tlut);

void load_tlut(uint32_t source, uint32_t tmem_address, uint32_t bytes) {
    if (uint64_t(tmem_address) + bytes > sizeof g_tmem) rt::fatal(nullptr, "a palette load runs past TMEM (%u bytes at %X)", bytes, tmem_address);
    const uint8_t* const src = guest(source, bytes, 8);
    if (!src) return;  // the palette there stays
    std::memcpy(g_tmem + tmem_address, src, bytes);
    for (PaletteHash& value : g_palette_hashes) value.offset = UINT32_MAX;
    forget_memo();
    if (g_dff_use) [[unlikely]] dff_use_memory(source, bytes);
}

int32_t texture_for(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& w, uint32_t& h) {
    const unsigned set = map / 4, i = map % 4;
    const uint32_t mode0 = bp[(set ? 0xA0 : 0x80) + i], mode1 = bp[(set ? 0xA4 : 0x84) + i];
    const uint32_t image0 = bp[(set ? 0xA8 : 0x88) + i], image3 = bp[(set ? 0xB4 : 0x94) + i];
    const uint32_t tlut = bp[(set ? 0xB8 : 0x98) + i];
    const uint32_t regs[5] = {mode0, mode1, image0, image3, tlut};
    Memo& memo = g_memo[map & 7];
    if (memo.valid && std::memcmp(memo.regs, regs, sizeof regs) == 0) {
        w = memo.w, h = memo.h;
        return memo.id;
    }
    const int32_t id = texture_lookup(bp, map, frame, w, h, mode0, mode1, image0, image3, tlut);
    std::memcpy(memo.regs, regs, sizeof regs);
    memo.id = id, memo.w = w, memo.h = h, memo.valid = true;
    return id;
}

static int32_t texture_lookup(const uint32_t*, unsigned map, Frame& frame, uint32_t& w, uint32_t& h, uint32_t mode0, uint32_t mode1,
                       uint32_t image0, uint32_t image3, uint32_t tlut) {
    const uint32_t address = bp_address(image3);
    w = (image0 & 0x3FF) + 1;
    h = ((image0 >> 10) & 0x3FF) + 1;
    const unsigned format = (image0 >> 20) & 15;
    if (address == 0) return -1;

    if (auto c = (g_copies_near & copy_near(address)) ? g_copies.find(address) : g_copies.end(); c != g_copies.end()) {  // an EFB copy, if memory still holds what it did
        if (c->second.width == w && c->second.height == h && c->second.ram == ram_hash(address, w, h, c->second.bits)) {
            c->second.used = g_frame;
            return c->second.id;
        }
    }
    if (format == 7 || (format > 10 && format != 14)) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed))
            rt::log("gpu: texture map %u: format %u (%ux%u at %08X) is no texture format: drawn without it (said once)", map, format, w, h, address);
        return -1;
    }
    // Mip levels: as many as the sampler can reach.
    uint32_t levels = 1;
    if (((mode0 >> 5) & 3) != 0) {
        const uint32_t max_lod = (mode1 >> 8) & 0xFF;
        levels = std::min<uint32_t>((max_lod + 15) / 16 + 1, std::bit_width(std::max(w, h)));  // (3.5: blends levels 3 and 4)
    }
    const uint8_t* palette = nullptr;
    uint32_t palette_bytes = 0;
    uint64_t palette_hash = 0;
    const unsigned tf = (tlut >> 10) & 3;
    if (format >= 8 && format <= 10) {
        const uint32_t offset = (tlut & 0x3FF) << 9;
        const uint32_t entries = format == 8 ? 16 : format == 9 ? 256 : 16384;
        palette_bytes = entries * 2;
        if (offset + palette_bytes > sizeof g_tmem) rt::fatal(nullptr, "a palette runs past TMEM");
        palette = g_tmem + offset;
        PaletteHash& memo = g_palette_hashes[format - 8];
        if (memo.offset != offset) memo = {offset, hash_bytes(palette, palette_bytes)};
        palette_hash = memo.hash ^ tf;
    }
    RecorderStats& st = recorder_stats();
    st.texture_lookups.fetch_add(1, std::memory_order_relaxed);
    const Key key{address, format, w, h, levels, palette_hash};
    NearTexture& near = near_texture(address, image0, levels, palette_hash);
    if (near.serial == g_places_serial && near.key == key && !g_dff_use) {
        // (It was hashed once, so its memory is there.)
        if (near.hash->epoch != g_hash_epoch) hash_again(*near.hash, address, guest(address, near.bytes, map), near.bytes);
        if (near.entry->hash == near.hash->value) {
            near.entry->used = g_frame;
            return near.entry->id;
        }
    }
    const Layout tile = layout(format);
    uint32_t bytes = 0;
    for (uint32_t l = 0, lw = w, lh = h; l < levels; ++l, lw = std::max(1u, lw / 2), lh = std::max(1u, lh / 2))
        bytes += tile.bytes(lw, lh);
    const uint8_t* src = guest(address, bytes, map);
    if (!src) return -1;
    if (g_dff_use) [[unlikely]] dff_use_memory(address, bytes);
    TextureHash& hashed = hash_texture(address, src, bytes);
    const uint64_t hash = hashed.value;
    const auto remember = [&](Entry& e) { near = {key, g_places_serial, &hashed, &e, bytes}; };
    auto it = g_cache.lower_bound(key);
    const bool found = it != g_cache.end() && it->first == key;
    if (found && it->second.hash == hash) {
        it->second.used = g_frame;
        remember(it->second);
        return it->second.id;
    }
    Texture t;
    t.id = g_next_id++;
    t.width = w;
    t.height = h;
    t.levels = levels;
    size_t total = 0;
    for (uint32_t l = 0, lw = w, lh = h; l < levels; ++l, lw = std::max(1u, lw / 2), lh = std::max(1u, lh / 2)) total += size_t(lw) * lh * 4;
    t.rgba.resize(total);
    const uint8_t* const data = src;
    const uint64_t d0 = now_ns();
    size_t at = 0;
    for (uint32_t l = 0, lw = w, lh = h; l < levels; ++l, lw = std::max(1u, lw / 2), lh = std::max(1u, lh / 2)) {
        decode_texture(format, src, lw, lh, palette, tf, t.rgba.data() + at);
        src += tile.bytes(lw, lh);
        at += size_t(lw) * lh * 4;
    }
    st.decode_ns.fetch_add(now_ns() - d0, std::memory_order_relaxed);
    st.textures_decoded.fetch_add(1, std::memory_order_relaxed);
    st.texture_bytes.fetch_add(bytes, std::memory_order_relaxed);
    const int32_t id = t.id;
    Entry entry{id, hash, g_frame};
    if (g_packs.active) [[unlikely]] pack_texture(t, entry, format, address, data, bytes, palette, palette_bytes, tf);
    entry.bytes = t.pixels().size();
    if (found) {
        frame.released.push_back(it->second.id);
        g_cache_bytes -= it->second.bytes;
        it->second = entry;
    } else {
        it = g_cache.emplace_hint(it, key, entry);
    }
    remember(it->second);
    g_cache_bytes += entry.bytes;
    frame.textures.push_back(std::move(t));
    return id;
}

int32_t texture_from_copy(uint32_t address, uint32_t w, uint32_t h, uint32_t format, Frame& frame) {
    forget_memo();
    auto& e = g_copies[address & 0x03FFFFFFu];
    g_copies_near |= copy_near(address & 0x03FFFFFFu);
    if (e.id) frame.released.push_back(e.id);
    e = {g_next_id++, w, h, copy_bits(format), ram_hash(address, w, h, copy_bits(format)), g_frame};
    return e.id;
}

void textures_invalidated() { forget_texture_hashes(), forget_memo(); }

// ---- copies the CPU reads (texture.hpp)
namespace {
constexpr uint32_t cpu_key(uint32_t dest) { return dest & 0x01FFFFFFu; }
struct CpuCopy {
    uint32_t dest;
    uint64_t ticket;
    const uint8_t* rgba;
    uint32_t width, height;
    CpuPixels pixels;
};
// Never destroyed: the guest's threads may wait on them as static destructors run.
std::mutex& g_cpu_lock = *new std::mutex;
std::condition_variable& g_cpu_cv = *new std::condition_variable;
std::unordered_map<uint32_t, uint32_t> g_cpu_outstanding;  // by destination: handed to the renderer, not yet in memory
std::deque<CpuCopy> g_cpu_submitted;                       // in the order submitted
TicketWait g_ticket_wait = nullptr;
void* g_ticket_context = nullptr;
uint64_t g_cpu_waits = 0, g_cpu_wait_ns = 0;
uint64_t g_cpu_progress = 0;  // the renderer's steps: a frame taken, copies handed over or written
uint64_t g_cpu_generation = 0;
unsigned g_cpu_drawing = 0;  // frames being drawn (CpuCopiesDrawing)
unsigned g_ticket_waiters = 0;

// As the console writes a copy in RGBA8's layout (Z24X8's too: X, Z high | Z middle, low):
// a 4x4 tile, alpha and red of each pixel, then green and blue. (Under g_cpu_lock.)
void write_tile(const CpuCopy& c) {
    uint8_t* tile = rt::guest_ptr(0x80000000u | cpu_key(c.dest));
    for (uint32_t y = 0; c.rgba && y < c.height; ++y)  // (null: one the renderer couldn't read back)
        for (uint32_t x = 0; x < c.width; ++x) {
            const uint32_t i = y * 4 + x;
            uint8_t made[4];
            const uint8_t* px = c.rgba + 4 * i;
            if (c.pixels != CpuPixels::rgba) depth_copy_bytes(px, c.pixels, made), px = made;
            tile[2 * i] = px[3], tile[2 * i + 1] = px[0];
            tile[32 + 2 * i] = px[1], tile[32 + 2 * i + 1] = px[2];
        }
    if (auto it = g_cpu_outstanding.find(cpu_key(c.dest)); it != g_cpu_outstanding.end() && --it->second == 0) g_cpu_outstanding.erase(it);
}
void reach(uint64_t ticket) {  // (under g_cpu_lock)
    const size_t before = g_cpu_submitted.size();
    std::erase_if(g_cpu_submitted, [&](const CpuCopy& c) {  // (in order: a destination's copies are written oldest first)
        if (c.ticket > ticket) return false;
        write_tile(c);
        return true;
    });
    if (g_cpu_submitted.size() != before) ++g_cpu_progress, g_cpu_cv.notify_all();
}
}  // namespace

void depth_copy_bytes(const uint8_t* depth, CpuPixels pixels, uint8_t rgba[4]) {
    float z;
    if (pixels == CpuPixels::depth_float) {
        std::memcpy(&z, depth, sizeof z);
    } else {  // (as sampling it gives a shader the number)
        uint32_t n;
        std::memcpy(&n, depth, sizeof n);
        z = float(double(n & 0xFFFFFFu) / 16777215.0);
    }
    const uint32_t bits = z > 0.0f ? uint32_t(std::min(z * 16777216.0f, 16777215.0f)) : 0u;
    rgba[0] = uint8_t(bits >> 16), rgba[1] = uint8_t(bits >> 8), rgba[2] = uint8_t(bits), rgba[3] = 255;
}
void cpu_copies_queued(const Frame& frame) {
    std::lock_guard l(g_cpu_lock);
    for (const Copy& c : frame.copies)
        if (c.to_memory && !c.to_xfb) ++g_cpu_outstanding[cpu_key(c.dest)];
}
void cpu_copy_submitted(uint32_t dest, uint64_t ticket, const uint8_t* rgba, uint32_t width, uint32_t height, CpuPixels pixels) {
    std::lock_guard l(g_cpu_lock);
    g_cpu_submitted.push_back({dest, ticket, rgba, width, height, pixels});
    ++g_cpu_progress;
    g_cpu_cv.notify_all();
}
void cpu_copies_reached(uint64_t ticket) {
    std::lock_guard l(g_cpu_lock);
    reach(ticket);
}
void frame_dropped(const Frame& frame) {
    std::lock_guard l(g_cpu_lock);
    for (const Copy& c : frame.copies)
        if (c.to_memory && !c.to_xfb)
            if (auto it = g_cpu_outstanding.find(cpu_key(c.dest)); it != g_cpu_outstanding.end() && --it->second == 0) g_cpu_outstanding.erase(it);
    ++g_cpu_progress;
    g_cpu_cv.notify_all();
}
void set_ticket_wait(TicketWait wait, void* context) {
    std::unique_lock l(g_cpu_lock);
    g_ticket_wait = wait, g_ticket_context = context;
    if (!wait) {  // the renderer is gone: what it never drew won't come
        ++g_cpu_generation;
        g_cpu_submitted.clear();
        g_cpu_outstanding.clear();
        g_cpu_cv.notify_all();
        // The renderer may destroy the timeline and context once this returns.
        g_cpu_cv.wait(l, [] { return g_ticket_waiters == 0; });
    }
}
void cpu_copies_progress() {
    std::lock_guard l(g_cpu_lock);
    ++g_cpu_progress;
    g_cpu_cv.notify_all();
}
CpuCopiesDrawing::CpuCopiesDrawing() {
    std::lock_guard l(g_cpu_lock);
    ++g_cpu_drawing;
}
CpuCopiesDrawing::~CpuCopiesDrawing() {
    std::lock_guard l(g_cpu_lock);
    --g_cpu_drawing, ++g_cpu_progress;  // (a step: the quiet second begins here)
    g_cpu_cv.notify_all();
}
static std::atomic<bool> g_copies_awaited{true};
void set_copies_awaited(bool on) { g_copies_awaited.store(on, std::memory_order_relaxed); }
bool await_cpu_copy(uint32_t dest) {
    if (!g_copies_awaited.load(std::memory_order_relaxed)) return false;
    std::unique_lock l(g_cpu_lock);
    const uint32_t key = cpu_key(dest);
    if (!g_cpu_outstanding.contains(key)) return true;
    // How long: while the renderer is still on its way to the copy (frames before it, a shader
    // compiled), as long as it draws a frame or keeps going, kQuiet at a time; once the copy is on the GPU, the
    // GPU's time. Never past kMost. (A fixed 250 ms gave up on a slow or busy machine, and the
    // game read what memory held: the sun's glare drawn or hidden wrongly for that frame.)
    constexpr uint64_t kQuiet = 1'000'000'000ull, kMost = 5'000'000'000ull, kStep = 50'000'000ull;
    static constexpr qilin::rt::flight::Stage kCopy{"the main thread and the GPU, for a copy of the picture the game reads", qilin::rt::flight::Kind::wait};
    const qilin::rt::flight::Scope held(kCopy);
    const uint64_t t0 = now_ns();
    const uint64_t generation = g_cpu_generation;
    uint64_t seen = g_cpu_progress, quiet_from = t0;
    bool ok = true;
    while (generation == g_cpu_generation && g_cpu_outstanding.contains(key)) {
        if (!g_copies_awaited.load(std::memory_order_relaxed)) return false;  // (given up meanwhile)
        const uint64_t now = now_ns();
        if (g_cpu_progress != seen) seen = g_cpu_progress, quiet_from = now;
        uint64_t ticket = 0;
        for (const CpuCopy& c : g_cpu_submitted)
            if (cpu_key(c.dest) == key) {
                ticket = c.ticket;
                break;
            }
        const uint64_t deadline = ticket || g_cpu_drawing ? t0 + kMost : std::min(t0 + kMost, quiet_from + kQuiet);
        if (now >= deadline || !g_ticket_wait) {
            ok = false;
            break;
        }
        const uint64_t step = std::min(deadline - now, kStep);
        if (!ticket) {  // the renderer hasn't reached it yet
            g_cpu_cv.wait_for(l, std::chrono::nanoseconds(step));
            continue;
        }
        const TicketWait wait = g_ticket_wait;
        void* context = g_ticket_context;
        ++g_ticket_waiters;
        l.unlock();
        const bool passed = wait(context, ticket, step);
        l.lock();
        if (--g_ticket_waiters == 0) g_cpu_cv.notify_all();
        if (passed && generation == g_cpu_generation) reach(ticket);
    }
    const uint64_t waited = now_ns() - t0;
    ++g_cpu_waits, g_cpu_wait_ns += waited;
    if (!ok) {
        static unsigned said = 0;
        if (++said <= 5)
            rt::log("render: a copy the CPU reads (to %08X) wasn't drawn after %llu ms: the game reads what memory held", dest,
                    static_cast<unsigned long long>(waited / 1'000'000));
    }
    return ok && generation == g_cpu_generation;
}
void cpu_copy_waits(uint64_t& waits, uint64_t& ns) {
    std::lock_guard l(g_cpu_lock);
    waits = g_cpu_waits, ns = g_cpu_wait_ns;
}

// The cache's bound besides time (kCacheEntries, kCacheBytes): past either, the textures least
// recently drawn go until a quarter of the room is free again, never one the frame just ended drew
// (a scene that draws more than that keeps them all, as before).
void bound_cache(Frame& frame) {
    if (g_cache.size() <= kCacheEntries && g_cache_bytes <= kCacheBytes) return;
    std::vector<TextureCache::iterator> old;
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
        if (it->second.used + 1 < g_frame) old.push_back(it);
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a->second.used < b->second.used; });
    for (const auto& it : old) {
        if (g_cache.size() <= kCacheEntries / 4 * 3 && g_cache_bytes <= kCacheBytes / 4 * 3) break;
        release_texture(it, frame);
    }
}

static std::atomic<bool> g_send_again{false};
static std::atomic<uint64_t> g_whole_from{0};
void send_textures_again() {
    g_whole_from.store(UINT64_MAX, std::memory_order_relaxed);
    g_send_again.store(true, std::memory_order_release);
}
uint64_t textures_whole_from() { return g_whole_from.load(std::memory_order_acquire); }

void textures_end_frame(Frame& frame) {
    if (g_send_again.load(std::memory_order_relaxed) && g_send_again.exchange(false, std::memory_order_acquire)) [[unlikely]] {
        clear_texture_cache(frame);
        g_whole_from.store(frame.serial + 1, std::memory_order_release);
    }
    packs_end_frame(frame);
    ++g_frame;
    forget_texture_hashes();
    forget_memo();
    bound_cache(frame);
    constexpr uint64_t kKeep = 600;  // ten seconds unused
    static uint64_t until_sweep = kKeep + 1;
    if (--until_sweep != 0) return;

    // The next possible expiry is set by the oldest surviving entry. A new
    // entry or a cache hit can only move its own deadline later.
    until_sweep = kKeep + 1;
    for (auto it = g_cache.begin(); it != g_cache.end();) {
        const uint64_t age = g_frame - it->second.used;
        if (age > kKeep) {
            it = release_texture(it, frame);
        } else {
            until_sweep = std::min(until_sweep, kKeep + 1 - age);
            ++it;
        }
    }
    // An EFB copy is only on the GPU: its memory never got what the console's copy writes, so once
    // dropped it can't be decoded again (a blank texture, or whatever the memory held before). So,
    // as Dolphin's texture cache, a copy unused that long goes only when its memory no longer holds
    // what it did (the game wrote over it: it can never be found again); otherwise it stays, and is
    // looked at again a sweep later.
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        const uint64_t age = g_frame - it->second.used;
        if (age <= kKeep) {
            until_sweep = std::min(until_sweep, kKeep + 1 - age);
            ++it;
        } else if (it->second.ram != ram_hash(it->first, it->second.width, it->second.height, it->second.bits)) {
            frame.released.push_back(it->second.id);
            it = g_copies.erase(it);
        } else {
            ++it;  // (checked again at the next sweep, at most kKeep + 1 frames on)
        }
    }
}

}  // namespace mkdd::gx
