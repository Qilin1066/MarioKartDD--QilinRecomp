// Every operation of dsp_simd.hpp on the values its versions could differ at, one after the other into
// a list: made once with this processor's instructions (dsp_test.cpp) and once in plain C++
// (dsp_fast_plain.cpp), the two lists are the same.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "dsp_simd.hpp"

namespace {

std::vector<uint16_t> simd_results() {
    using namespace mkdd::simd;
    std::vector<uint16_t> out;
    const auto put = [&](I16 v) {
        const size_t at = out.size();
        out.resize(at + 8);
        store(out.data() + at, v);
    };
    const auto put32 = [&](I32 v) { put(as16(v)); };
    // The ends of the range and what is next to them, then anything.
    uint16_t in[64] = {0x8000, 0x8000, 0x8000, 0x7FFF, 0x7FFF, 0x7FFF, 0xFFFF, 0, 0x8001, 1, 0xFFFF, 0xFFFF, 0, 0x8000, 0x0100, 0x00FF};
    uint32_t x = 7;
    for (unsigned i = 16; i < 64; ++i) x = x * 1664525u + 1013904223u, in[i] = static_cast<uint16_t>(x >> 16);
    for (unsigned i = 0; i + 8 <= 64; i += 4)
        for (unsigned j = 0; j + 8 <= 64; ++j) {
            const I16 a = load(in + i), b = load(in + j);
            const I32 c = as32(a), d = as32(b);
            put(load4x2(in + i, in + j)), put(add(a, b)), put(add_sat(a, b)), put(mul_low(a, b)), put(mul_high(a, b));
            put(equal(a, b)), put(and_not(a, b)), put(bit_and(a, b)), put(zip_low(a, b)), put(zip_high(a, b));
            put32(add(c, d)), put32(sub(c, d)), put32(equal(c, d)), put32(and_not(c, d)), put32(bit_and(c, d)), put32(bit_or(c, d));
            put32(mul_add(a, b)), put32(even(c, d)), put32(odd(c, d)), put(pack_sat(c, d)), put(pack_low(c, d));
            put(pack_sat(sar<16>(c), sar<15>(d)));
        }
    for (unsigned i = 0; i + 8 <= 64; ++i) {
        const I16 a = load(in + i);
        const I32 c = as32(a);
        put(shl<1>(a)), put(shl<8>(a)), put(shl<15>(a)), put(shr<1>(a)), put(shr<8>(a)), put(shr<15>(a)), put(swap_bytes(a));
        put32(shl<1>(c)), put32(shl<16>(c)), put32(shl<31>(c)), put32(shr<1>(c)), put32(shr<16>(c)), put32(shr<31>(c));
        put32(sar<1>(c)), put32(sar<16>(c)), put32(sar<31>(c));
        put(splat16(in[i])), put32(splat32(in[i] * 0x10001u)), put32(set32(in[i], in[i + 1] * 65537u, in[i + 2], in[i + 3] * 257u));
        uint8_t bytes[17] = {};
        store_bytes(bytes + 1, a);
        put(load_bytes(bytes + 1));
    }
    return out;
}

}  // namespace
