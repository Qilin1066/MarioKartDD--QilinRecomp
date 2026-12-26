// The movie decoder's rows, natively: the SDK's __THPDecompressiMCURowNxN (THPDec.c), which
// decodes one row of macroblocks: Huffman codes, dequantisation, the inverse DCT, and the pixels
// into the frame's three tiled 8-bit textures. The lifted original keeps its paired singles two
// lanes wide and its bit reader one table and one shift at a time; here a block's eight rows, then
// its eight columns, go through the transform together, and short codes with their values come from
// one table.
//
// The same arithmetic: every sum, product and fused product of the original is done on the same
// operands and rounded as it rounds them, and the rows take the same shortcuts for zero
// coefficients (the shortcuts round differently from the full transform, so they are not
// optional). Two things differ and can't be seen: the sign of a zero, and an intermediate below
// the smallest normal single, which the console makes zero. Both only ever go into sums, the last
// of which adds the DC bias to every pixel, long before the pixel is cut to an integer.
//
// What the original leaves behind (registers, the locked cache, the static work area) is what its
// last macroblock left there, so the last row of every picture is not taken here: the lifted
// original runs it, and leaves all of that itself. Between two rows only the caller
// (__THPDecompressYUV) runs, which reads nothing but its own saved registers. A row counts as
// "not the last" by that caller's loop, known by its return address.
#pragma once

#include <array>
#include <cmath>

#include "qilin/rt/native_memory.hpp"
#include "qilin/rt/native_vec.hpp"

namespace qilin::rt {

// Where one build has the decoder's data and its caller.
struct ThpPlaces {
    uint32_t info_r13;        // the frame's THPFileInfo pointer, off r13
    uint32_t dc_tables[3];    // the Huffman tables of Y, U and V, pointers off r13: DC,
    uint32_t ac_tables[3];    // ... and AC
    uint32_t constants_r2;    // five floats off r2: the transform's four and the bias
    uint32_t natural_order;   // the zigzag table (80 bytes)
    uint32_t return_address;  // of the call in __THPDecompressYUV's loop, r31 the row (16 a time), r30 the height
};
inline constexpr ThpPlaces kThpGm4e01{.info_r13 = 0u - 24240u,
                                      .dc_tables = {0u - 24512u, 0u - 24480u, 0u - 24448u},
                                      .ac_tables = {0u - 24416u, 0u - 24384u, 0u - 24352u},
                                      .constants_r2 = 0u - 29368u,
                                      .natural_order = 0x803297A0u,
                                      .return_address = 0x800F1904u};

#if defined(QILIN_NATIVE_VEC)
namespace native_thp_detail {
using namespace native;

// A code of up to kBits bits, with the value bits behind it where they fit too. Else what the
// long way needs: total 0.
struct AcEntry {
    int16_t value;
    uint8_t run;    // coefficients skipped before this one; kEnd: the block ends; kSkip: sixteen zeros
    uint8_t total;  // bits used
};
inline constexpr unsigned kBits = 11;
inline constexpr uint8_t kEnd = 0xFF, kSkip = 0xFE;

// A guest table (224 bytes, __THPHuffmanTab): +64 the symbols' address, +68 each length's largest
// code, +140 each length's first symbol less its first code.
struct Table {
    std::array<uint8_t, 224> guest{};
    std::array<uint8_t, 256> symbols{};
    bool valid = false;
    std::array<AcEntry, 1u << kBits> fast{};
    int32_t largest[19]{}, offset[19]{};
};
struct Tables {
    Table table[4];
    std::array<uint8_t, 80> order{};       // the guest's zigzag table
    std::array<uint8_t, 80> transposed{};  // where a coefficient goes: column by column
    bool order_valid = false;
};

QILIN_INLINE int32_t extend(uint32_t raw, unsigned bits) {  // the value of a coefficient's bits
    return static_cast<int32_t>(raw) + ((raw >> (bits - 1)) & 1u ? 0 : 1 - (1 << bits));
}
// The symbol of the code at the top of `peek` (32 bits, the first at bit 31), and its length; false for
// anything a well-formed table doesn't give.
inline bool symbol(const Table& t, uint32_t peek, unsigned& length, unsigned& sym, unsigned from = 1) {
    for (unsigned n = from; n <= 16; ++n) {
        const int32_t code = static_cast<int32_t>(peek >> (32 - n));
        if (code <= t.largest[n]) {
            const int32_t at = code + t.offset[n];
            if (at < 0 || at > 255) return false;
            length = n;
            sym = t.symbols[static_cast<size_t>(at)];
            return true;
        }
    }
    return false;
}
// The table at guest address a, made ready unless it is already: the same table serves every frame
// of a movie as a rule.
inline bool prepare(Cpu& c, Table& t, uint32_t a) {
    if (!native_memory_detail::cached_ram(a, 224)) return false;
    const uint32_t symbols = get32({c.mem, c}, a + 64);
    if (!native_memory_detail::cached_ram(symbols, 256)) return false;
    if (t.valid && std::memcmp(t.guest.data(), c.mem + a, 224) == 0 && std::memcmp(t.symbols.data(), c.mem + symbols, 256) == 0) return true;
    std::memcpy(t.guest.data(), c.mem + a, 224);
    std::memcpy(t.symbols.data(), c.mem + symbols, 256);
    t.valid = true;
    for (unsigned n = 1; n <= 17; ++n) {
        t.largest[n] = static_cast<int32_t>(get32({c.mem, c}, a + 68 + 4 * n));
        t.offset[n] = static_cast<int32_t>(get32({c.mem, c}, a + 140 + 4 * n));
    }
    for (uint32_t i = 0; i < t.fast.size(); ++i) {
        AcEntry& e = t.fast[i];
        e = {};
        const uint32_t peek = i << (32 - kBits);
        unsigned length = 0, sym = 0;
        if (!symbol(t, peek, length, sym) || length > kBits) continue;
        // The original looks its first five bits up in the table's own quick part (768 on): the same
        // answer when the frame's header made both from one description, which is checked here.
        const unsigned size = sym & 15, run = sym >> 4;
        if (size == 0) {
            e = {0, run == 15 ? kSkip : kEnd, static_cast<uint8_t>(length)};
        } else if (length + size <= kBits) {
            const uint32_t raw = (peek << length) >> (32 - size);
            e = {static_cast<int16_t>(extend(raw, size)), static_cast<uint8_t>(run), static_cast<uint8_t>(length + size)};
        }
    }
    // (the quick part: 32 symbols, then 32 lengths; 255 where the code is longer than five bits)
    for (uint32_t i = 0; i < 32; ++i) {
        unsigned length = 0, sym = 0;
        const bool found = symbol(t, i << 27, length, sym) && length <= 5;
        const unsigned quick = t.guest[i], quick_length = t.guest[32 + i];
        if (found ? (sym != 255 && (quick != sym || quick_length != length)) : quick != 255) t.valid = false;
        if (found && sym == 255 && quick != 255) t.valid = false;
    }
    return t.valid;
}
inline bool prepare_order(Cpu& c, Tables& t, uint32_t a) {
    if (t.order_valid && std::memcmp(t.order.data(), c.mem + a, 80) == 0) return true;
    std::memcpy(t.order.data(), c.mem + a, 80);
    t.order_valid = true;
    for (size_t i = 0; i < 80; ++i) {
        const unsigned n = t.order[i];
        if (n > 63) return t.order_valid = false;
        t.transposed[i] = static_cast<uint8_t>((n & 7) << 3 | n >> 3);
    }
    return true;
}

// The stream is whole words from the start of the scan (__THPPrepBitStream takes the stuffing out
// and aligns it): a position in bits, from the guest address it began at.
struct Bits {
    const uint8_t* mem;
    uint64_t at;  // guest address * 8 + bit
    QILIN_INLINE uint64_t peek() const {  // 57 bits or more, the next one on top
        uint64_t v;
        std::memcpy(&v, mem + (at >> 3), 8);
        return std::byteswap(v) << (at & 7);
    }
};

// One block's coefficients, column by column (coefficient k of row r at 8 * k + r), and which rows
// have what: the transform's shortcuts go by it.
struct Block {
    alignas(32) int16_t c[64];
    uint64_t set;  // bit 8 * k + r: written, so not zero
};
inline bool decode(const Table& dc, const Table& ac, const Tables& t, Bits& bits, int16_t& predicted, Block& b) {
    std::memset(b.c, 0, sizeof b.c);
    b.set = 0;
    uint64_t v = bits.peek();
    unsigned length = 0, size = 0;
    if (!symbol(dc, static_cast<uint32_t>(v >> 32), length, size) || size > 11) return false;
    if (size) predicted = static_cast<int16_t>(predicted + extend(static_cast<uint32_t>((v << length) >> (64 - size)), size));
    bits.at += length + size;
    b.c[0] = predicted;
    for (unsigned k = 1; k < 64; ++k) {
        v = bits.peek();
        const AcEntry& e = ac.fast[static_cast<size_t>(v >> (64 - kBits))];
        int32_t value;
        if (e.total) [[likely]] {
            bits.at += e.total;
            if (e.run >= kSkip) {
                if (e.run == kEnd) break;
                k += 15;
                continue;
            }
            k += e.run;
            value = e.value;
        } else {
            unsigned sym = 0;
            if (!symbol(ac, static_cast<uint32_t>(v >> 32), length, sym)) return false;
            size = sym & 15;
            bits.at += length + size;
            if (size == 0) {
                if (sym >> 4 != 15) break;
                k += 15;
                continue;
            }
            k += sym >> 4;
            value = extend(static_cast<uint32_t>((v << length) >> (64 - size)), size);
        }
        const unsigned place = t.transposed[k];
        b.c[place] = static_cast<int16_t>(value);
        b.set |= uint64_t{1} << place;
    }
    return true;
}

struct Constants {
    float c27, c28, c29, c30, bias;  // (by the registers that hold them)
};

// The rows of a block, all at once: x[k] is coefficient k of the eight rows, times its quantiser where
// the original rounds that product (0 to 3); 4 to 7 it takes into the first sums unrounded.
QILIN_INLINE void rows_all(const Block& b, const float* q, const F8 (&x)[4], const Constants& k, F8 (&w)[8]) {
    const F8 c4 = load8_s16(b.c + 32), c5 = load8_s16(b.c + 40), c6 = load8_s16(b.c + 48), c7 = load8_s16(b.c + 56);
    const F8 q4 = load8(q + 32), q5 = load8(q + 40), q6 = load8(q + 48), q7 = load8(q + 56);
    const F8 k27 = set8(k.c27), k28 = set8(k.c28);
    // The even coefficients
    const F8 s04 = fma(c4, q4, x[0]), d04 = fnma(c4, q4, x[0]);
    const F8 s26 = fma(c6, q6, x[2]), d26 = fnma(c6, q6, x[2]);
    const F8 e0 = add(s04, s26), e3 = sub(s04, s26);
    const F8 t = fms(d26, k27, s26);
    const F8 e1 = add(d04, t), e2 = sub(d04, t);
    // The odd ones
    const F8 s35 = fma(c5, q5, x[3]), d35 = fnma(c5, q5, x[3]);
    const F8 s17 = fma(c7, q7, x[1]), d17 = fnma(c7, q7, x[1]);
    const F8 o0 = add(s35, s17), h = sub(s35, s17);
    const F8 z = mul(sub(d17, d35), k28);
    const F8 o1 = sub(fnma(d35, set8(k.c30), z), o0);
    const F8 o2 = fma(h, k27, o1);
    const F8 o3 = sub(fms(d17, set8(k.c29), z), o2);
    w[0] = add(e0, o0), w[1] = add(e1, o1), w[2] = sub(e2, o2), w[3] = sub(e3, o3);
    w[5] = add(e2, o2), w[4] = add(e3, o3), w[7] = sub(e0, o0), w[6] = sub(e1, o1);
}
// Rows with nothing from coefficient 4 on.
QILIN_INLINE void rows_four(const F8 (&x)[4], const Constants& k, F8 (&w)[8]) {
    const F8 k27 = set8(k.c27);
    const F8 s02 = add(x[0], x[2]), d02 = sub(x[0], x[2]);
    const F8 e1 = fma(x[2], k27, d02), e2 = fnma(x[2], k27, s02);
    const F8 s13 = add(x[1], x[3]), d13 = sub(x[1], x[3]);
    const F8 z = mul(d13, set8(k.c28));
    const F8 o1 = sub(fnma(x[3], set8(k.c30), z), s13);
    const F8 o2 = fms(d13, k27, o1);
    const F8 o3 = sub(fnma(x[1], set8(k.c29), z), o2);
    w[0] = add(s02, s13), w[1] = add(e1, o1), w[2] = add(e2, o2), w[3] = add(d02, o3);
    w[5] = sub(e2, o2), w[4] = sub(d02, o3), w[7] = sub(s02, s13), w[6] = sub(e1, o1);
}
// Rows with nothing from coefficient 2 on.
QILIN_INLINE void rows_two(const F8 (&x)[4], const Constants& k, F8 (&w)[8]) {
    const F8 a = fms(x[1], set8(k.c28), x[1]);
    const F8 b = fms(x[1], set8(k.c27), a);
    const F8 c = fnma(x[1], set8(k.c28 - k.c29), b);
    w[0] = add(x[0], x[1]), w[1] = add(x[0], a), w[2] = add(x[0], b), w[3] = add(x[0], c);
    w[4] = sub(x[0], c), w[5] = sub(x[0], b), w[6] = sub(x[0], a), w[7] = sub(x[0], x[1]);
}

// One block's pixels at p, four rows of eight, and the other four `down` bytes on.
inline void transform(const Block& b, const float* q, const Constants& k, uint8_t* p, size_t down) {
    if (b.set == 0) {  // the DC alone: every pixel is it
        const float v = (static_cast<float>(b.c[0]) * q[0] + k.bias) * 0.125f;
        const uint8_t pixel = v <= 0.0f ? uint8_t{0} : v >= 255.0f ? uint8_t{255} : static_cast<uint8_t>(static_cast<int32_t>(v));
        std::memset(p, pixel, 32);
        std::memset(p + down, pixel, 32);
        return;
    }
    F8 x[4], w[8];
    x[0] = mul(load8_s16(b.c), load8(q)), x[1] = mul(load8_s16(b.c + 8), load8(q + 8));
    const uint32_t high = static_cast<uint32_t>(b.set >> 32);
    const unsigned to7 = (high | high >> 8 | high >> 16 | high >> 24) & 0xFFu;
    const uint32_t low = static_cast<uint32_t>(b.set);
    const unsigned to3 = (low >> 16 | low >> 24) & 0xFFu & ~to7, to1 = (low >> 8) & 0xFFu & ~(to3 | to7);
    if (to7 | to3) {
        x[2] = mul(load8_s16(b.c + 16), load8(q + 16)), x[3] = mul(load8_s16(b.c + 24), load8(q + 24));
        if (to7) {
            rows_all(b, q, x, k, w);
            if (to3) {
                F8 u[8];
                rows_four(x, k, u);
                for (int i = 0; i < 8; ++i) w[i] = choose8(to3, u[i], w[i]);
            }
        } else {
            rows_four(x, k, w);
        }
        if (to1) {
            F8 u[8];
            rows_two(x, k, u);
            for (int i = 0; i < 8; ++i) w[i] = choose8(to1, u[i], w[i]);
        }
    } else {
        rows_two(x, k, w);
    }
    transpose8(w);
    // The columns: w[r] is row r.
    const F8 k27 = set8(k.c27), bias = set8(k.bias), eighth = set8(0.125f);
    const F8 s04 = add(add(w[0], w[4]), bias), d04 = add(sub(w[0], w[4]), bias);
    const F8 s26 = add(w[2], w[6]), t = fms(sub(w[2], w[6]), k27, s26);
    const F8 e0 = add(s04, s26), e3 = sub(s04, s26), e1 = add(d04, t), e2 = sub(d04, t);
    const F8 s53 = add(w[5], w[3]), d53 = sub(w[5], w[3]);
    const F8 s17 = add(w[1], w[7]), d17 = sub(w[1], w[7]);
    const F8 o0 = add(s17, s53), z = mul(add(d53, d17), set8(k.c28));
    const F8 o1 = sub(fma(d53, set8(k.c30), z), o0);
    const F8 o2 = fms(sub(s17, s53), k27, o1);
    const F8 o3 = add(fms(d17, set8(k.c29), z), o2);
    store_bytes(p, mul(add(e0, o0), eighth), mul(add(e1, o1), eighth), mul(add(e2, o2), eighth), mul(sub(e3, o3), eighth));
    store_bytes(p + down, mul(add(e3, o3), eighth), mul(sub(e2, o2), eighth), mul(sub(e1, o1), eighth), mul(sub(e0, o0), eighth));
}

inline bool plain_float(float f) { return f == 0.0f || (std::fabs(f) > 0x1p-20f && std::fabs(f) < 0x1p20f); }

}  // namespace native_thp_detail

// The row at the frame's current position; false, with nothing changed but the row's own pixels
// (which the original writes over), where the original has to do it.
inline bool try_native_thp_row(Cpu& c, const ThpPlaces& at) {
    using namespace native_thp_detail;
    if (c.lr != at.return_address || (c.r[31] & 0xFFFFu) + 16u >= c.r[30] || !fused_here()) return false;
    const Mem m{c.mem, c};
    const uint32_t info = get32(m, c.r[13] + at.info_r13);
    if (!native_memory_detail::cached_ram(info, 1724)) return false;
    const uint32_t width = read16_plain(m, info + 1682), count = read16_plain(m, info + 1686);
    if (width == 0 || width > 640 || (width & 15u) || count != width / 16) return false;
    // GQR0 floats; GQR5 loads the coefficients (s16), GQR6 stores the pixels (u8, an eighth).
    if ((c.gqr[0] & 0x00070007u) || (c.gqr[5] >> 16) != 7u || (c.gqr[6] & 0xFFFFu) != 0x3D04u) return false;
    const uint32_t y = get32(m, info + 1712), u = get32(m, info + 1716), v = get32(m, info + 1720);
    if (!native_memory_detail::cached_ram(y, width * 16) || !native_memory_detail::cached_ram(u, width * 4) || !native_memory_detail::cached_ram(v, width * 4) ||
        ((y | u | v) & 31u))
        return false;

    static thread_local Tables tables;
    uint32_t bound[4]{};  // which guest table each of `tables` holds for this row
    unsigned tables_used = 0;
    const auto table = [&](uint32_t pointer) -> const Table* {
        const uint32_t a = get32(m, c.r[13] + pointer);
        for (unsigned i = 0; i < tables_used; ++i)
            if (bound[i] == a) return &tables.table[i];
        if (tables_used == 4 || !prepare(c, tables.table[tables_used], a)) return nullptr;
        bound[tables_used] = a;
        return &tables.table[tables_used++];
    };
    if (!prepare_order(c, tables, at.natural_order)) return false;
    const Table* dc[3];
    const Table* ac[3];
    alignas(32) float quantiser[3][64];
    int16_t predicted[3];
    for (unsigned i = 0; i < 3; ++i) {
        dc[i] = table(at.dc_tables[i]), ac[i] = table(at.ac_tables[i]);
        if (!dc[i] || !ac[i]) return false;
        const uint32_t part = info + 1664 + 6 * i, q = info + 256 * read8(m, part);
        if (q + 256 > info + 768) return false;
        for (uint32_t n = 0; n < 64; ++n) {
            const float f = fp::ffrom(get32(m, q + 4 * n));
            if (!plain_float(f)) return false;
            quantiser[i][(n & 7) << 3 | n >> 3] = f;
        }
        predicted[i] = static_cast<int16_t>(read16_plain(m, part + 4));
    }
    Constants k;
    const uint32_t floats = c.r[2] + at.constants_r2;
    k.c27 = fp::ffrom(get32(m, floats)), k.c28 = fp::ffrom(get32(m, floats + 4)), k.c29 = fp::ffrom(get32(m, floats + 8));
    k.c30 = fp::ffrom(get32(m, floats + 12)), k.bias = fp::ffrom(get32(m, floats + 16));
    if (!plain_float(k.c27) || !plain_float(k.c28) || !plain_float(k.c29) || !plain_float(k.c30) || !plain_float(k.bias)) return false;

    const uint32_t word = get32(m, info + 1692), used = get32(m, info + 1700);  // the word being read, and its next bit, 1 to 33
    if (used - 1u > 32u || (word & 3u) || !native_memory_detail::cached_ram(word, 4)) return false;
    Bits bits{c.mem, uint64_t{word} * 8 + used - 1};
    const uint64_t end = uint64_t{0x81800000u - 4096u} * 8;
    const bool restarts = read8(m, info + 1705) != 0;
    const uint32_t interval = read16_plain(m, info + 1706);
    uint32_t left = read16_plain(m, info + 1708);

    Block block;
    uint8_t* const pixels[3] = {c.mem + y, c.mem + u, c.mem + v};
    for (uint32_t i = 0; i < count; ++i) {
        if (bits.at >= end) return false;
        for (unsigned n = 0; n < 4; ++n) {
            if (!decode(*dc[0], *ac[0], tables, bits, predicted[0], block)) return false;
            transform(block, quantiser[0], k, pixels[0] + 64 * i + 32 * (n & 1) + size_t{width} * 8 * (n >> 1), size_t{width} * 4);
        }
        for (unsigned n = 1; n < 3; ++n) {
            if (!decode(*dc[n], *ac[n], tables, bits, predicted[n], block)) return false;
            transform(block, quantiser[n], k, pixels[n] + 32 * i, size_t{width} * 2);
        }
        if (restarts && (left = (left - 1) & 0xFFFFu) == 0) {
            left = interval;
            bits.at = (bits.at + 7) & ~uint64_t{7};
            predicted[0] = predicted[1] = predicted[2] = 0;
        }
    }

    // The reader's state: the word that holds the next bit. (The original may keep the word before,
    // used up: the same place in the stream.)
    const uint32_t next = static_cast<uint32_t>(bits.at >> 5) << 2;
    put32(m, info + 1692, next);
    put32(m, info + 1696, get32(m, next));
    put32(m, info + 1700, static_cast<uint32_t>(bits.at & 31) + 1);
    for (uint32_t i = 0; i < 3; ++i) write16_plain(m, info + 1668 + 6 * i, static_cast<uint16_t>(predicted[i]));
    if (restarts) write16_plain(m, info + 1708, left);
    put32(m, info + 1712, y + width * 16);
    put32(m, info + 1716, u + width * 4);
    put32(m, info + 1720, v + width * 4);
    return true;
}
#else
inline bool try_native_thp_row(Cpu&, const ThpPlaces&) { return false; }
#endif

}  // namespace qilin::rt
