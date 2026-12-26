// CRC-32 (zip's, gzip's, .7z's, NKit's) and CRC-64 (.xz's) of a disc image as it is unpacked or checked: 1.4 GB, which
// one table and a byte at a time takes seconds over on a phone. Eight bytes at a time by eight tables; CRC-32 by
// ARM's own instruction where the build may use it (Macs').
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#if defined(__ARM_FEATURE_CRC32) && defined(__aarch64__)
#include <arm_acle.h>
#endif

namespace qilin::disc {

// The first table is the usual one, a byte's; table k is that byte's with k zeros after it.
template <class T>
std::array<std::array<T, 256>, 8> crc_tables(T polynomial) {
    std::array<std::array<T, 256>, 8> t{};
    for (size_t i = 0; i < 256; ++i) {
        T v = static_cast<T>(i);
        for (int k = 0; k < 8; ++k) v = (v & 1u) ? polynomial ^ v >> 1 : v >> 1;
        t[0][i] = v;
    }
    for (size_t k = 1; k < 8; ++k)
        for (size_t i = 0; i < 256; ++i) t[k][i] = t[k - 1][i] >> 8 ^ t[0][static_cast<size_t>(t[k - 1][i] & 0xFFu)];
    return t;
}

// The CRC-32 of what `crc` is of (0: nothing yet) followed by `bytes`.
inline uint32_t crc32_tables(uint32_t crc, std::span<const uint8_t> bytes) {
    static const auto t = crc_tables<uint32_t>(0xEDB88320u);
    const uint8_t* p = bytes.data();
    size_t n = bytes.size();
    crc = ~crc;
    if constexpr (std::endian::native == std::endian::little) {
        for (; n >= 8; p += 8, n -= 8) {
            uint32_t a, b;
            std::memcpy(&a, p, 4), std::memcpy(&b, p + 4, 4);
            a ^= crc;
            crc = t[7][a & 0xFFu] ^ t[6][a >> 8 & 0xFFu] ^ t[5][a >> 16 & 0xFFu] ^ t[4][a >> 24] ^
                  t[3][b & 0xFFu] ^ t[2][b >> 8 & 0xFFu] ^ t[1][b >> 16 & 0xFFu] ^ t[0][b >> 24];
        }
    }
    for (; n; ++p, --n) crc = t[0][(crc ^ *p) & 0xFFu] ^ crc >> 8;
    return ~crc;
}
inline uint32_t crc32_more(uint32_t crc, std::span<const uint8_t> bytes) {
#if defined(__ARM_FEATURE_CRC32) && defined(__aarch64__)
    const uint8_t* p = bytes.data();
    size_t n = bytes.size();
    crc = ~crc;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        crc = __crc32d(crc, v);
    }
    for (; n; ++p, --n) crc = __crc32b(crc, *p);
    return ~crc;
#else
    return crc32_tables(crc, bytes);
#endif
}

// The same for CRC-64 (ECMA-182, as .xz has it).
inline uint64_t crc64_more(uint64_t crc, std::span<const uint8_t> bytes) {
    static const auto t = crc_tables<uint64_t>(0xC96C5795D7870F42u);
    const uint8_t* p = bytes.data();
    size_t n = bytes.size();
    crc = ~crc;
    if constexpr (std::endian::native == std::endian::little) {
        for (; n >= 8; p += 8, n -= 8) {
            uint64_t v;
            std::memcpy(&v, p, 8);
            v ^= crc;
            crc = 0;
            for (unsigned k = 0; k < 8; ++k) crc ^= t[7 - k][static_cast<size_t>(v >> 8 * k & 0xFFu)];
        }
    }
    for (; n; ++p, --n) crc = t[0][static_cast<size_t>((crc ^ *p) & 0xFFu)] ^ crc >> 8;
    return ~crc;
}

}  // namespace qilin::disc
