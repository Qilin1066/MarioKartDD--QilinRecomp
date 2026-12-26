// The commands J3D and GX write for the graphics processor, natively: matrices loaded through the
// write-gather pipe, and matrices, colours and texture settings put in a display list.
//
// The originals of the second kind store a byte at a time, and for every byte load the list's
// address, load its position, store the position one further on: each byte waits for the one before.
// Here the whole command goes down at once and the position moves once. The first kind's stores each
// test for the pipe and its room; here one test does for the command.
//
// Everything a caller can see is as the originals leave it: the bytes, the position, the stack
// below r1, every register. Where a command's place overlaps anything the original reads after its
// first store, or the pipe has no room for all of it, or the list is full, nothing is written and
// the lifted original runs.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#include "qilin/rt/native_jsystem.hpp"

namespace qilin::rt {

#if defined(QILIN_NATIVE_VEC)
namespace native {

// A register of whole singles loaded by lfs: both halves the number, a NaN's bits as they are.
QILIN_INLINE void put_loaded(Cpu& c, unsigned f, uint32_t word) { c.ps0[f] = c.ps1[f] = fp::load_single(word); }
QILIN_INLINE void put_cr0(Cpu& c, uint32_t field) { c.cr = (c.cr & 0x0FFFFFFFu) | field << 28; }

// ---- through the pipe
// Room for all of a command, and one byte left as a store into the pipe leaves it. (None of these
// commands begins with the byte 0x40, a display list's, which the pipe looks out for.)
QILIN_INLINE bool pipe_has_room(uint32_t size) { return g_pipe_at && g_pipe_end - g_pipe_at > static_cast<std::ptrdiff_t>(size); }
// An XF register load: the command byte, the count less one, the first register.
QILIN_INLINE uint8_t* load_registers(uint32_t count, uint32_t first) {
    uint8_t* const p = g_pipe_at;
    p[0] = 0x10;
    const uint32_t head = std::byteswap((count - 1) << 16 | first);
    std::memcpy(p + 1, &head, 4);
    return p + 5;
}
constexpr uint32_t kPipeAddress = 0xCC008000u;

// ---- into a display list
struct ListPlace {
    uint32_t object, at;
};
// Where the list the game is writing goes on, if `size` bytes there touch neither what says so nor
// the caller's stack (its frame's `frame` bytes and the two words above).
QILIN_INLINE bool list_place(Cpu& c, Mem m, uint32_t size, uint32_t frame, ListPlace& l) {
    const uint32_t variable = c.r[13] - 25144, low = c.r[1] - frame;
    if (is_slow(variable) || is_slow_n(low, frame + 8)) return false;
    l.object = get32(m, variable);
    if (is_slow_n(l.object, 16)) return false;
    l.at = get32(m, l.object + 8);
    return !is_slow_n(l.at, size) && disjoint(l.at, size, variable, 4) && disjoint(l.at, size, l.object, 16) && disjoint(l.at, size, low, frame + 8) &&
           disjoint(l.object, 16, variable, 4) && disjoint(l.object, 16, low, frame + 8) && disjoint(variable, 4, low, frame + 8);
}
// The position moved, and the three registers the last byte's store goes by.
QILIN_INLINE void list_done(Cpu& c, Mem m, const ListPlace& l, uint32_t size) {
    put32(m, l.object + 8, l.at + size);
    c.r[0] = l.at + size, c.r[3] = l.at + size - 1, c.r[4] = l.object;
}
QILIN_INLINE void put_command(Mem m, uint32_t a, uint32_t word) {  // a BP register: 0x61, its number and value
    m.base[a] = 0x61;
    put32(m, a + 1, word);
}
QILIN_INLINE uint32_t byte_of(uint32_t w, unsigned k) { return w >> (24 - 8 * k) & 0xFFu; }

}  // namespace native

// J3DShape::loadPreDrawSetting(this): the display list with the shape's vertex formats if it isn't the one
// sent last, then the numbers of the matrices its vertices go by, once for the CP and once for the XF.
// (Its byte of 0x40 is a register's number. Stored by itself it looks to the pipe like the start of a
// display list's call, and has it read burst by burst from there on.)
inline bool try_native_pre_draw(Cpu& c) {
    using namespace native;
    constexpr uint32_t kCallList = 0x800C1F38u, kAfterCall = 0x80050EFCu;
    const uint32_t shape = c.r[3], sp = c.r[1], sent = c.r[13] - 26248;
    if (is_slow_n(shape + 44, 28) || is_slow_n(sp - 16, 24) || is_slow(sent) || !pipe_has_room(25)) return false;
    const Mem m{c.mem, c};
    if (!disjoint(shape + 44, 28, sp - 16, 24) || !disjoint(sent, 4, sp - 16, 24) || !disjoint(sent, 4, shape + 44, 28)) return false;
    const uint32_t lr = c.lr, r31 = c.r[31];
    put32(m, sp - 16, sp), put32(m, sp + 4, lr), put32(m, sp - 4, r31);
    if (const uint32_t formats = get32(m, shape + 44); get32(m, sent) != formats) {
        c.r[1] = sp - 16, c.r[31] = shape, c.r[3] = formats, c.r[4] = 192, c.lr = kAfterCall;
        c.hooks->call(c, kCallList);
        put32(m, sent, get32(m, shape + 44));
        c.r[1] = sp, c.r[31] = r31, c.r[3] = shape, c.lr = lr;
    } else {
        put_cr0(c, 2u | (c.xer_so & 1u));  // (after a call: the call's)
    }
    const uint32_t low = get32(m, shape + 64), high = get32(m, shape + 68);
    uint8_t p[25];
    const Mem pipe{p, c};
    p[0] = 0x08, p[1] = 0x30, put32(pipe, 2, low);
    p[6] = 0x08, p[7] = 0x40, put32(pipe, 8, high);
    p[12] = 0x10, put32(pipe, 13, 1u << 16 | 0x1018u), put32(pipe, 17, low), put32(pipe, 21, high);
    if (pipe_has_room(25)) [[likely]] {
        std::memcpy(g_pipe_at, p, 25);
        g_pipe_at += 25;
    } else {  // (the list's call filled it)
        for (const uint8_t b : p) write_slow<1>(c, kPipeAddress, b);
    }
    c.r[0] = lr, c.r[3] = low, c.r[4] = 0x1018, c.r[5] = 1, c.r[6] = 16, c.r[7] = 64, c.r[8] = 0xCC010000u, c.r[9] = 8, c.r[10] = high;
    return true;
}

// GXLoadTexMtxImm(matrix, id, type): eight floats for a type that isn't 0, though 0 and 1 alone say so right.
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_load_tex_mtx(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], id = c.r[4], type = c.r[5], floats = type == 0 ? 12 : 8, size = 4 * floats;
    if (!gqr0_floats(c) || is_slow_n(src, size) || !pipe_has_room(5 + size)) return false;
    const Mem m{c.mem, c};
    const F4 r0 = row(m, src), r1 = row(m, src + 16), r2 = type == 0 ? row(m, src + 32) : r1;
    Ordinary ok;
    ok.last(r0), ok.last(r1), ok.last(r2);
    if (!ok.all()) [[unlikely]] return false;
    const uint32_t first = id < 64 ? id * 4 : (id - 64) * 4 + 1280, count = type == 1 ? 8 : 12;
    // (all of the word: an id too large for a register runs into the count, as the original's does)
    uint8_t* const p = load_registers(count, 0);
    const uint32_t head = std::byteswap(first | (count - 1) << 16);
    std::memcpy(p - 4, &head, 4);
    std::memcpy(p, m.base + src, size);
    g_pipe_at = p + size;
    // f5 or f3 and down, a pair each
    unsigned f = floats / 2;
    for (const F4& r : {r0, r1, r2}) {
        if (f == 0) break;
        leave_one<kRead>(c, f - 1, r), leave_one<kRead>(c, f - 2, high_high(r, r));
        f -= 2;
    }
    c.r[0] = first | (count - 1) << 16, c.r[4] = kPipeAddress, c.r[6] = (count - 1) << 16, c.r[7] = first;
    put_cr0(c, compare_signed(static_cast<int32_t>(type), 0, c.xer_so & 1u));
    return true;
}

// GXLoadNrmMtxImm(matrix, id)
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_load_nrm_mtx(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], first = c.r[4] * 3 + 1024;
    if (!gqr0_floats(c) || is_slow_n(src, 48) || !pipe_has_room(41)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    Ordinary ok;
    ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]);
    if (!ok.all()) [[unlikely]] return false;
    uint8_t* const p = load_registers(9, 0);
    const uint32_t head = std::byteswap(first | 0x80000u);
    std::memcpy(p - 4, &head, 4);
    for (uint32_t k = 0; k < 3; ++k) {
        std::memcpy(p + 12 * k, m.base + src + 16 * k, 12);
        leave_one<kRead>(c, 5 - 2 * k, a.r[k]);
        if ((kRead >> (4 - 2 * k) & 0x100000001ull) != 0) put_loaded(c, 4 - 2 * k, get32(m, src + 16 * k + 8));
    }
    g_pipe_at = p + 36;
    c.r[0] = first | 0x80000u, c.r[4] = kPipeAddress, c.r[5] = first;
    return true;
}

// J3DFifoLoadNrmMtxImm and ...3x3(matrix, id): whole words, whatever they hold. `Row` is the bytes
// from one row to the next. (J3DFifoLoadPosMtxImm is the runtime's: mkdd/src/mtxtag.cpp.)
template <uint32_t Row>
inline bool native_fifo_matrix(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], id = c.r[4] * 3;
    if (is_slow_n(src, 2 * Row + 12) || !pipe_has_room(41)) return false;
    const Mem m{c.mem, c};
    uint8_t* const p = load_registers(9, (id + 1024) & 0xFFFFu);
    for (uint32_t k = 0; k < 3; ++k) std::memcpy(p + 12 * k, m.base + src + Row * k, 12);
    g_pipe_at = p + 36;
    c.r[0] = get32(m, src + 2 * Row + 8), c.r[4] = id, c.r[5] = 8, c.r[6] = 0xCC010000u;
    return true;
}
inline bool try_native_fifo_nrm_mtx(Cpu& c) { return native_fifo_matrix<16>(c); }
inline bool try_native_fifo_nrm_mtx33(Cpu& c) { return native_fifo_matrix<12>(c); }

// J3DFifoLoadNrmMtxToTexMtx and ...3x3(matrix, id): a normal matrix as a texture matrix, its fourth column 0.
template <uint32_t Row>
inline bool native_fifo_nrm_to_tex(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], sp = c.r[1], frame = sp - 32;
    if (is_slow_n(src, 2 * Row + 12) || is_slow_n(frame, 32) || is_slow(c.r[2] - 31100) || !pipe_has_room(53)) return false;
    if (!disjoint(src, 2 * Row + 12, frame, 32)) return false;
    const Mem m{c.mem, c};
    const uint32_t zero = get32(m, c.r[2] - 31100), be = std::byteswap(zero);
    uint8_t* const p = load_registers(12, c.r[4] * 4 & 0xFFFFu);
    for (uint32_t k = 0; k < 3; ++k) {
        std::memcpy(p + 16 * k, m.base + src + Row * k, 12);
        std::memcpy(p + 16 * k + 12, &be, 4);
        put32(m, frame + 16 - 4 * k, zero);
    }
    g_pipe_at = p + 48;
    put32(m, frame, sp);
    put_loaded(c, 0, zero);
    c.r[0] = zero, c.r[5] = 11, c.r[6] = 0xCC010000u;
    return true;
}
inline bool try_native_fifo_nrm_to_tex(Cpu& c) { return native_fifo_nrm_to_tex<16>(c); }
inline bool try_native_fifo_nrm_to_tex33(Cpu& c) { return native_fifo_nrm_to_tex<12>(c); }

// J3DGDLoadTexMtxImm(matrix, id, type) and J3DGDLoadPostTexMtxImm(matrix, id)
template <bool Post>
inline bool native_list_tex_mtx(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], sp = c.r[1], frame = sp - 64, type = Post ? 0u : c.r[5];
    const uint32_t floats = type == 0 ? 12 : 8, size = 4 * floats, count = type == 1 ? 8 : 12;
    const Mem m{c.mem, c};
    ListPlace l;
    if (!list_place(c, m, 5 + size, 64, l) || is_slow_n(src, size)) return false;
    if (!disjoint(src, size, l.at, 5 + size) || !disjoint(src, size, l.object, 16) || !disjoint(src, size, frame, 64)) return false;
    const uint32_t first = (Post ? (c.r[4] - 64) * 4 + 1280 : c.r[4] * 4) & 0xFFFFu;
    m.base[l.at] = 0x10;
    put32(m, l.at + 1, (count - 1) << 16 | first);
    std::memcpy(m.base + l.at + 5, m.base + src, size);
    // The floats went by way of the stack, the first one highest.
    put32(m, frame, sp);
    uint32_t w[12] = {};
    for (uint32_t k = 0; k < floats; ++k) put32(m, frame + 52 - 4 * k, w[k] = get32(m, src + 4 * k));
    const uint32_t last = w[floats - 1];
    put_loaded(c, 0, last);
    c.xer_ca = 0;
    if constexpr (Post) {
        list_done(c, m, l, 5 + size);
        c.r[5] = last & 0xFFu, c.r[6] = byte_of(last, 2), c.r[7] = byte_of(last, 1);
        c.r[8] = byte_of(w[10], 1), c.r[9] = byte_of(w[10], 0), c.r[10] = 16;
        return true;
    }
    c.r[11] = l.at, c.r[12] = 16, c.r[9] = byte_of(w[7], 1), c.r[10] = w[7];
    if (type == 0) {
        list_done(c, m, l, 5 + size);
        c.r[5] = last & 0xFFu, c.r[6] = byte_of(last, 2), c.r[7] = byte_of(last, 1), c.r[8] = w[10];
    } else {
        list_done(c, m, l, 5 + size);
        c.r[3] = src, c.r[4] = l.at + 4 + size, c.r[5] = l.object, c.r[6] = last & 0xFFu, c.r[7] = byte_of(last, 2), c.r[8] = l.object;
    }
    put_cr0(c, compare_signed(static_cast<int32_t>(type), 0, c.xer_so & 1u));
    return true;
}
inline bool try_native_list_tex_mtx(Cpu& c) { return native_list_tex_mtx<false>(c); }
inline bool try_native_list_post_tex_mtx(Cpu& c) { return native_list_tex_mtx<true>(c); }

namespace native {
// The frame of the two colour writers: r29 to r31 and the return address, and room in the list for
// `size` bytes by the list's own end (a fuller one calls the SDK's overflow).
QILIN_INLINE bool colour_place(Cpu& c, Mem m, uint32_t size, ListPlace& l) {
    if (is_slow_n(c.r[4], 8) || !disjoint(c.r[4], 8, c.r[1] - 32, 40) || !list_place(c, m, size, 32, l)) return false;
    return l.at + size <= get32(m, l.object + 12);
}
QILIN_INLINE void colour_done(Cpu& c, Mem m, const ListPlace& l, uint32_t size) {
    const uint32_t sp = c.r[1];
    put32(m, sp - 32, sp), put32(m, sp + 4, c.lr);
    for (uint32_t k = 0; k < 3; ++k) put32(m, sp - 12 + 4 * k, c.r[29 + k]);
    put_cr0(c, compare_unsigned(l.at + size, get32(m, l.object + 12), c.xer_so & 1u));
    list_done(c, m, l, size);
    c.r[0] = c.lr;
}
}  // namespace native

// J3DGDSetTevColorS10(register, colour): the two halves, the second three times over (the console's
// GPU may drop the first of them).
inline bool try_native_list_tev_colour(Cpu& c) {
    using namespace native;
    const Mem m{c.mem, c};
    ListPlace l;
    if (!colour_place(c, m, 20, l)) return false;
    const uint32_t colour = c.r[4], id = c.r[3] * 2;
    const auto part = [&](uint32_t k) { return read16_plain(m, colour + 2 * k) & 0x7FFu; };
    const uint32_t ra = part(0) | part(3) << 12 | (id + 224) << 24, bg = part(2) | part(1) << 12 | (id + 225) << 24;
    colour_done(c, m, l, 20);
    put_command(m, l.at, ra);
    for (uint32_t k = 1; k < 4; ++k) put_command(m, l.at + 5 * k, bg);
    c.r[5] = byte_of(bg, 2), c.r[6] = byte_of(bg, 3), c.r[7] = c.r[8] = c.r[9] = l.object;
    c.r[10] = byte_of(ra, 3), c.r[11] = byte_of(ra, 2), c.r[12] = byte_of(ra, 1);
    return true;
}

// J3DGDSetTevKColor(register, colour)
inline bool try_native_list_tev_k_colour(Cpu& c) {
    using namespace native;
    const Mem m{c.mem, c};
    ListPlace l;
    if (!colour_place(c, m, 10, l)) return false;
    const uint32_t colour = c.r[4], id = c.r[3] * 2;
    const auto part = [&](uint32_t k) { return uint32_t{m.base[colour + k]}; };
    const uint32_t ra = part(0) | part(3) << 12 | 0x800000u | (id + 224) << 24, bg = part(2) | part(1) << 12 | 0x800000u | (id + 225) << 24;
    colour_done(c, m, l, 10);
    put_command(m, l.at, ra), put_command(m, l.at + 5, bg);
    for (uint32_t k = 0; k < 4; ++k) c.r[8 - k] = byte_of(bg, k), c.r[12 - k] = byte_of(ra, k);
    return true;
}

namespace native {
// The three texture registers that are one command: the register's number is a byte of a table at
// `table` from r13. False, and nothing done, where the original must.
QILIN_INLINE bool texture_place(Cpu& c, Mem m, uint32_t table, ListPlace& l, uint32_t& number) {
    const uint32_t entry = c.r[13] + table + c.r[3];
    if (is_slow(entry) || !list_place(c, m, 5, 0, l) || !disjoint(entry, 1, l.object, 16) || !disjoint(entry, 1, l.at, 5)) return false;
    number = m.base[entry];
    return true;
}
QILIN_INLINE void texture_done(Cpu& c, Mem m, const ListPlace& l, uint32_t word) {
    put_command(m, l.at, word);
    list_done(c, m, l, 5);
    for (uint32_t k = 0; k < 4; ++k) c.r[8 - k] = byte_of(word, k);
}
}  // namespace native

// J3DGDSetTexLookupMode(map, wrap s, wrap t, min filter, mag filter, bias clamp, edge LOD, anisotropy;
// min LOD, max LOD, LOD bias)
inline bool try_native_list_tex_lookup(Cpu& c) {
    using namespace native;
    const Mem m{c.mem, c};
    const uint32_t sp = c.r[1], frame = sp - 48, map = c.r[3], tables = c.r[13] - 32644;
    float low, high, bias;
    ListPlace l;
    if (!argument(c.ps0[1], low) || !argument(c.ps0[2], high) || !argument(c.ps0[3], bias) || !list_place(c, m, 10, 48, l)) return false;
    // The tables of the mode registers' numbers, of the filters, and of the LOD registers' numbers
    const uint32_t mode_entry = tables + map, filter_entry = tables + 40 + c.r[6], lod_entry = tables + 8 + map;
    if (is_slow(mode_entry) || is_slow(filter_entry) || is_slow(lod_entry) || is_slow_n(c.r[2] - 31112, 8)) return false;
    if (!disjoint(lod_entry, 1, l.object, 16) || !disjoint(lod_entry, 1, l.at, 10) || !disjoint(lod_entry, 1, frame, 48)) return false;
    const float bias_scale = fp::ffrom(get32(m, c.r[2] - 31112)), lod_scale = fp::ffrom(get32(m, c.r[2] - 31108));
    const float b = bias_scale * bias, h = lod_scale * high, w = lod_scale * low;
    if (!fp::ordinary(b) || !fp::ordinary(h) || !fp::ordinary(w) || !fp::ordinary(lod_scale)) [[unlikely]] return false;
    const double bias_whole = fp::to_int(static_cast<double>(b), true), high_whole = fp::to_int(static_cast<double>(h), true),
                 low_whole = fp::to_int(static_cast<double>(w), true);
    const auto whole = [](double d) { return static_cast<uint32_t>(fp::bits(d)); };
    const uint32_t bias_byte = whole(bias_whole) & 0xFFu;
    const uint32_t mode = c.r[4] | c.r[5] << 2 | (c.r[7] == 1 ? 1u : 0u) << 4 | uint32_t{m.base[filter_entry]} << 5 | ((c.r[9] & 0xFFu) == 0 ? 1u : 0u) << 8 |
                          bias_byte << 9 | c.r[10] << 19 | (c.r[8] & 0xFFu) << 21 | uint32_t{m.base[mode_entry]} << 24;
    const uint32_t lod = (whole(low_whole) & 0xFFu) | (whole(high_whole) & 0xFFu) << 8 | uint32_t{m.base[lod_entry]} << 24;
    put32(m, frame, sp), put32(m, frame + 40, c.r[30]), put32(m, frame + 44, c.r[31]);
    write64_stack(m, frame + 8, fp::bits(bias_whole)), write64_stack(m, frame + 16, fp::bits(low_whole)), write64_stack(m, frame + 24, fp::bits(high_whole));
    put_command(m, l.at, mode), put_command(m, l.at + 5, lod);
    list_done(c, m, l, 10);
    c.xer_ca = c.r[7] <= 1 ? 1 : 0;
    c.r[5] = byte_of(lod, 3), c.r[6] = byte_of(lod, 2), c.r[7] = byte_of(lod, 1), c.r[8] = lod;
    c.r[9] = byte_of(mode, 3), c.r[10] = l.object, c.r[11] = byte_of(mode, 2), c.r[12] = bias_byte;
    c.ps0[0] = high_whole, c.ps1[0] = static_cast<double>(h);
    c.ps0[1] = low_whole, c.ps1[1] = static_cast<double>(w);
    put_one(c, 4, lod_scale, lod_scale);
    return true;
}
#else
QILIN_NO_NATIVE(try_native_pre_draw)
QILIN_NO_NATIVE(try_native_load_tex_mtx)
QILIN_NO_NATIVE(try_native_load_nrm_mtx)
QILIN_NO_NATIVE(try_native_fifo_nrm_mtx)
QILIN_NO_NATIVE(try_native_fifo_nrm_mtx33)
QILIN_NO_NATIVE(try_native_fifo_nrm_to_tex)
QILIN_NO_NATIVE(try_native_fifo_nrm_to_tex33)
QILIN_NO_NATIVE(try_native_list_tex_mtx)
QILIN_NO_NATIVE(try_native_list_post_tex_mtx)
QILIN_NO_NATIVE(try_native_list_tev_colour)
QILIN_NO_NATIVE(try_native_list_tev_k_colour)
QILIN_NO_NATIVE(try_native_list_tex_lookup)
#endif

}  // namespace qilin::rt
