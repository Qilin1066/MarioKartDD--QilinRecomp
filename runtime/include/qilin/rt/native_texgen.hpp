// Reflections and projected textures, natively (GM4E01's names): J3DDifferedTexMtx::loadExecute,
// which for every matrix a shape's vertices go by works out and loads the matrix of each texture
// coordinate. For one reflection the original asks the material twice through virtual functions, makes
// the texture's matrix, multiplies it with the effect's, inverts the view's (the same one for the
// whole view), multiplies with that and with the vertices' matrix, and loads the result: ten calls,
// four matrices to the stack and back.
//
// Here all of a shape's are worked out first and written after, so that where one isn't ordinary
// (native_math.hpp) nothing has happened yet and the original does them all; and the view's inverse
// is kept. The registers are left as the original's; what it leaves on the stack
// below r1 is not: on the console an interrupt could write there at any moment, so nothing reads it.
#pragma once

#include <cstdint>
#include <cstring>

#include "qilin/rt/native_lists.hpp"
#include "qilin/rt/native_math.hpp"

namespace qilin::rt {

// Where a build has what the routine uses: r13's offsets of the material's block and of the shape's
// matrices, J3DSys, the block's two functions as its virtual table has them, the sines and cosines,
// PSMTXConcat's (0, 1), the two matrices that turn -1 to 1 into 0 to 1, and r2's offsets of 0, 1 and a half.
struct TexGenPlaces {
    uint32_t block_r13, matrices_r13, system, get_coord, get_matrix, sines, unit, centre, centre_projected, zero_r2, one_r2, half_r2;
};
inline constexpr TexGenPlaces kTexGenGm4e01{0u - 26176u, 0u - 26172u, 0x803ACF90u, 0x800740D4u, 0x800740F8u, 0x803A4F00u, 0x803C9568u,
                                            0x80340EC8u, 0x80340EF8u, 0u - 31376u, 0u - 31372u, 0u - 31368u};

// J3DMaterial::calcCurrentMtx(this): which matrix each of the eight texture coordinates goes by, packed
// into two words. The original asks the material's block for each through a virtual function.
inline bool try_native_current_matrices(Cpu& c, const TexGenPlaces& at) {
    const uint32_t material = c.r[3], sp = c.r[1], frame = sp - 48;
    if (is_slow_n(material + 40, 32) || is_slow_n(frame, 56)) return false;
    const Mem m{c.mem, c};
    const uint32_t block = get32(m, material + 40);
    if (is_slow_n(block, 56)) return false;
    const uint32_t functions = get32(m, block);
    if (is_slow(functions + 72) || get32(m, functions + 72) != at.get_coord) return false;
    const bool later = (get32(m, at.system + 52) & 0x40000000u) != 0;  // (as in try_native_load_texgens)
    uint32_t id[8];
    for (uint32_t i = 0; i < 8; ++i) id[i] = m.base[block + 8 + 6 * i + (later ? 5 : 2)];
    if (material - frame + 71 < 56 + 71 || block - frame + 55 < 56 + 55 || functions + 72 - frame + 3 < 56 + 3) return false;  // (not on the stack)

    put32(m, frame, sp), put32(m, sp + 4, c.lr);
    for (uint32_t r = 24; r < 32; ++r) put32(m, frame + 16 + 4 * (r - 24), c.r[r]);
    const uint32_t low = id[0] << 6 | id[1] << 12 | id[2] << 18 | id[3] << 24, high = id[4] | id[5] << 6 | id[6] << 12 | id[7] << 18;
    put32(m, material + 64, low), put32(m, material + 68, high);
    c.r[0] = c.lr, c.r[3] = id[6] << 12, c.r[4] = id[7] << 18, c.r[5] = low, c.r[12] = c.ctr = at.get_coord;
    c.r[6] = later ? id[2] << 18 : id[3] << 24;
    if (later) c.r[7] = id[3] << 24;
    c.cr = (c.cr & 0x0FFFFFFFu) | ((later ? 4u : 2u) | (c.xer_so & 1u)) << 28;
    return true;
}

#if defined(QILIN_NATIVE_VEC)
namespace native {

QILIN_INLINE Rows product(const Rows& a, const Rows& b, F4 unit, Ordinary& ok) {
    return {{product_row(a.r[0], b, unit, ok), product_row(a.r[1], b, unit, ok), product_row(a.r[2], b, unit, ok)}};
}
QILIN_INLINE void note(Ordinary& ok, const Rows& a) { ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]); }
QILIN_INLINE Rows without_translation(const Rows& a, float zero) {
    const F4 z = set4(zero);
    Rows r;
    for (unsigned k = 0; k < 3; ++k) r.r[k] = low_low(a.r[k], evens(high_low(a.r[k], z), z));
    return r;
}

// J3DGetTextureMtx and its three relatives: a texture's scale, turn and shift about a centre as a
// matrix, the shift in the third column or (`old`) the fourth; the arithmetic in the original's order.
QILIN_INLINE Rows texture_matrix(Mem m, uint32_t texture, uint32_t sines, bool maya, bool old, float zero, float one, float half) {
    const auto at = [&](uint32_t a) { return float_at(m, a); };
    const uint32_t srt = texture + 16, turn = sines + ((read16_plain(m, srt + 8) >> 5) << 3);
    const float scale_x = at(srt), scale_y = at(srt + 4), shift_x = at(srt + 12), shift_y = at(srt + 16), sine = at(turn), cosine = at(turn + 4);
    float a00, a01, a10, a11, x, y;
    if (!maya) {
        const float centre_x = at(texture + 4), centre_y = at(texture + 8);
        const float xs = fp::mul_s(scale_x, sine);
        a00 = fp::mul_s(scale_x, cosine), a10 = fp::mul_s(scale_y, sine), a11 = fp::mul_s(scale_y, cosine);
        a01 = fp::neg_s(xs);
        const float to_x = fp::madd_s(fp::neg_s(a00), centre_x, fp::mul_s(xs, centre_y), false);
        const float to_y = fp::madd_s(fp::neg_s(a10), centre_x, fp::mul_s(a11, centre_y), true);
        x = fp::add_s(shift_x, fp::add_s(centre_x, to_x)), y = fp::add_s(shift_y, fp::add_s(centre_y, to_y));
    } else {
        const float down = fp::add_s(fp::sub_s(shift_y, half), scale_y), across = fp::sub_s(shift_x, half);
        a00 = fp::mul_s(scale_x, cosine), a01 = fp::mul_s(scale_y, sine);
        a10 = fp::mul_s(fp::neg_s(scale_x), sine), a11 = fp::mul_s(scale_y, cosine);
        x = fp::add_s(half, fp::madd_s(across, cosine, fp::mul_s(sine, down), true));
        y = fp::add_s(half, fp::madd_s(fp::neg_s(across), sine, fp::mul_s(cosine, down), true));
    }
    return old ? Rows{{make4(a00, a01, zero, x), make4(a10, a11, zero, y), make4(zero, zero, one, zero)}}
               : Rows{{make4(a00, a01, x, zero), make4(a10, a11, y, zero), make4(zero, zero, one, zero)}};
}

// The view's matrix turned back, kept while the view's bytes stay the same.
struct KeptInverse {
    uint8_t of[48];
    float inverse[12];
    bool any = false;
};
QILIN_INLINE bool view_inverse(Mem m, uint32_t view, Rows& r) {
    static thread_local KeptInverse kept;
    if (!kept.any || std::memcmp(kept.of, m.base + view, 48) != 0) {
        Inverse v;
        if (!invert(m, view, v)) return false;
        std::memcpy(kept.of, m.base + view, 48);
        for (unsigned k = 0; k < 3; ++k) store4(kept.inverse + 4 * k, v.r.r[k]);
        kept.any = true;
    }
    r = {{load4(kept.inverse), load4(kept.inverse + 4), load4(kept.inverse + 8)}};
    return true;
}
}  // namespace native

// (the vertices' matrix, model to view)
template <uint64_t kRead = ~uint64_t{0}>
inline bool try_native_load_texgens(Cpu& c, const TexGenPlaces& at) {
    using namespace native;
    const uint32_t position = c.r[3], frame = c.r[1] - 224, variables = c.r[13], constants = c.r[2];
    if (!gqr0_floats(c) || !fused_here() || poll_due() || is_slow_n(position, 48) || is_slow(variables + at.block_r13) || is_slow(variables + at.matrices_r13)) return false;
    const Mem m{c.mem, c};
    const uint32_t block = get32(m, variables + at.block_r13), matrices = get32(m, variables + at.matrices_r13);
    if (is_slow_n(block, 88) || is_slow_n(matrices, 12)) return false;
    const uint32_t functions = get32(m, block), count = read16_plain(m, matrices + 8);
    if (is_slow_n(functions, 84) || get32(m, functions + 72) != at.get_coord || get32(m, functions + 80) != at.get_matrix || count - 1u >= 8u) return false;
    if (is_slow(c.r[1] + 4)) return false;
    put32(m, c.r[1] + 4, c.lr);  // (in the caller's frame, and before anything is read from memory: the original's first store)
    const uint32_t own = get32(m, matrices), effects = get32(m, matrices + 4);
    // (J3DSys's flag: the matrices for the hardware to multiply with the position's, and with the
    // projected coordinates' own registers.)
    const bool later = (get32(m, at.system + 52) & 0x40000000u) != 0;

    Rows ready[8];
    uint32_t place[8], floats[8], size = 0, last = 0, skipped = 0;  // `place`: where the original has it
    uint32_t kinds[8], last_product = 0, item = 0;
    bool loaded = false, skipped_last = false, multiplied = false;
    Rows left{}, right{}, result{};  // the last product
    Ordinary ok;
    const F4 unit = row(m, at.unit - 8);
    const float zero = float_at(m, constants + at.zero_r2), one = float_at(m, constants + at.one_r2), half = float_at(m, constants + at.half_r2);
    Rows vertices{}, inverse{};
    bool have_vertices = false, have_inverse = false;
    const auto times = [&](const Rows& a, const Rows& b) {
        left = a, right = b, result = product(a, b, unit, ok);
        last_product = item, multiplied = true;
        return result;
    };
    for (uint32_t i = 0; i < count; ++i) {
        item = i, floats[i] = 0;
        skipped_last = m.base[block + 8 + 6 * i] > 1;
        if (skipped_last) {
            skipped = i;
            continue;
        }
        const uint32_t texture = get32(m, block + 56 + 4 * i);
        if (is_slow_n(texture, 36)) return false;
        const uint32_t flags = m.base[texture + 1], how = flags & 63u;
        kinds[i] = later ? 0 : m.base[texture];  // (GXTexMtxType: 0 three rows, 1 two)
        if (kinds[i] > 1) return false;
        const auto by_vertices = [&](const Rows& a) {
            if (!have_vertices) vertices = rows(m, position), have_vertices = true;
            return times(a, vertices);
        };
        const auto need_inverse = [&] { return have_inverse || (have_inverse = view_inverse(m, at.system, inverse)); };
        const auto own_matrix = [&](Rows& a) {
            const uint32_t from = own + 48 * i;
            if (is_slow_n(from, 48)) return false;
            a = rows(m, from);
            return true;
        };
        place[i] = frame + 136;
        Rows& r = ready[i];
        if (how == 5 || how == 10 || how == 11) {
            const uint32_t effect = effects + 64 * i;
            if (is_slow_n(effect, 64) || !need_inverse()) return false;
            Rows s = texture_matrix(m, texture, at.sines, (flags & 0x80u) != 0, how == 5, zero, one, half);
            note(ok, s);
            if (how != 5) s = times(s, rows(m, how == 11 ? at.centre : at.centre_projected));
            const F4 e0 = row(m, effect), e1 = row(m, effect + 16), e2 = row(m, effect + 32), e3 = row(m, effect + 48);
            Rows projected;
            for (unsigned k = 0; k < 3; ++k) {
                const F4 a = s.r[k], p = mul(e0, lane<0>(a)), q = fma(e1, lane<1>(a), p), t = fma(e2, lane<2>(a), q);
                projected.r[k] = fma(e3, lane<3>(a), t);
                ok.mid(p), ok.mid(q), ok.mid(t), ok.last(projected.r[k]);
            }
            r = times(projected, inverse);
            if (!later) r = by_vertices(r);
            r = without_translation(r, zero);
        } else if (later) {
            if (!own_matrix(r)) return false;
            if (how == 2 || how == 8) {
                if (!need_inverse()) return false;
                r = times(r, inverse);
            } else {
                place[i] = own + 48 * i;
            }
        } else if (how == 3 || how == 9) {
            if (!own_matrix(r)) return false;
            r = by_vertices(r);
        } else if (how == 1 || how == 6 || how == 7) {
            if (!own_matrix(r)) return false;
            const Rows turned = without_translation(rows(m, position), zero);
            r = times(r, turned);
        } else {
            if (!own_matrix(r)) return false;
            place[i] = own + 48 * i;
        }
        note(ok, r);
        floats[i] = kinds[i] == 0 ? 12 : 8;
        size += 5 + 4 * floats[i];
        last = i, loaded = true;
    }
    if (!ok.all() || !pipe_has_room(size)) [[unlikely]] return false;

    // GXLoadTexMtxImm for each
    for (uint32_t i = 0; i < count; ++i) {
        if (floats[i] == 0) continue;
        uint8_t* const p = load_registers(floats[i], later ? 1280 + 12 * i : 120 + 12 * i);
        const Mem pipe{p, c};
        for (uint32_t k = 0; k < floats[i] / 4; ++k) put_row(pipe, 16 * k, ready[i].r[k]);
        g_pipe_at = p + 4 * floats[i];
    }
    if (multiplied) leave_concat<kRead>(c, left, right, result, float_at(m, at.unit + 4));
    if (loaded) {
        // What GXLoadTexMtxImm leaves: f5 (two rows: f3) and down, a pair each. Above a load of two rows,
        // f5 and f4 are those of the last of three, if one came after the last product.
        const auto leave = [&](uint32_t i, unsigned from) {
            for (unsigned k = 0; k < floats[i] / 4; ++k) {
                leave_one<kRead>(c, from - 2 * k, ready[i].r[k]);
                leave_one<kRead>(c, from - 2 * k - 1, high_high(ready[i].r[k], ready[i].r[k]));
            }
        };
        if (floats[last] == 8) {
            for (uint32_t i = last; i-- > (multiplied ? last_product : 0);)
                if (floats[i] == 12) {
                    leave(i, 5);
                    break;
                }
        }
        leave(last, floats[last] / 2 - 1);
        c.r[3] = place[last], c.r[4] = kPipeAddress, c.r[5] = kinds[last];
        c.r[6] = (floats[last] - 1) << 16, c.r[7] = later ? 1280 + 12 * last : 120 + 12 * last;
    }
    if (skipped_last) c.r[3] = block + 8 + 6 * skipped, c.r[4] = skipped;
    c.r[0] = c.lr, c.r[12] = c.ctr = skipped_last ? at.get_coord : at.get_matrix;
    put_cr0(c, 2u | (c.xer_so & 1u));
    return true;
}
#else
QILIN_NO_NATIVE(try_native_load_texgens)
#endif

}  // namespace qilin::rt
