// The course's collision, natively (GM4E01's names): CrsData::GroundC::checkPosition, asked for
// every triangle near every wheel. Nearly all of them are turned away by the first thing it does,
// four comparisons of the point with the triangle's bounds (which corner bounds which side is in
// the triangle); before that the original saves eighteen registers and copies the corners by three
// calls. Here the comparisons come first. A triangle turned away leaves everything as the original
// would, its stack included; any other goes to the original from the start, nothing written yet.
#pragma once

#include <cstdint>

#include "qilin/rt/native_math.hpp"

namespace qilin::rt {

#if defined(QILIN_NATIVE_VEC)
// (this, plane, point, _, corners)
inline bool try_native_check_position(Cpu& c) {
    using namespace native;
    const uint32_t self = c.r[3], point = c.r[5], corners = c.r[7], sp = c.r[1], frame = sp - 256;
    if (!gqr0_floats(c) || poll_due() || is_slow_n(self, 36) || is_slow_n(point, 12) || is_slow_n(frame - 32, 296)) return false;
    const Mem m{c.mem, c};
    const auto outside = [&](uint32_t a, uint32_t size) { return a - (frame - 32) >= 296 && (frame - 32) - a >= size; };
    if (is_slow(c.r[13] - 23608) || !outside(self, 36) || !outside(point, 12)) return false;
    // A mirrored or turned course places the corners first: the original's.
    const uint32_t holder = get32(m, c.r[13] - 23608);
    if (is_slow(holder + 68)) return false;
    const uint32_t course = get32(m, holder + 68);
    if (is_slow(course + 1244)) return false;
    const uint32_t data = get32(m, course + 1244);
    if (is_slow(data + 4)) return false;
    const uint32_t placing = get32(m, data + 4);
    if (is_slow(placing + 4) || m.base[placing + 4] != 0) return false;

    const uint32_t bounds = m.base[self + 24];
    uint32_t at[4];
    for (uint32_t k = 0; k < 3; ++k) {
        at[k] = corners + 12 * get32(m, self + 4 * k);
        if (is_slow_n(at[k], 12) || !outside(at[k], 12)) return false;
    }
    const uint32_t low_x = bounds & 3u, low_z = bounds >> 2 & 3u, high_x = bounds >> 4 & 3u, high_z = bounds >> 6;
    if (low_x == 3 || low_z == 3 || high_x == 3 || high_z == 3) return false;
    const auto word = [&](uint32_t a) { return float_at(m, a); };
    const float x = word(point), z = word(point + 8);
    float with = x, by;
    bool under = true;
    if (x < (by = word(at[low_x]))) {
    } else if (x > (by = word(at[high_x]))) under = false;
    else if (with = z; z < (by = word(at[low_z] + 8))) {
    } else if (z > (by = word(at[high_z] + 8))) under = false;
    else return false;

    // The registers it saves: f27 to f31 as doubles and again as pairs of singles, whose second halves come back.
    float first_half[5], second_half[5];
    bool exact = true;
    for (unsigned k = 0; k < 5; ++k) {
        exact &= argument(c.ps0[27 + k], first_half[k]);
        exact &= argument(c.ps1[27 + k], second_half[k]);
    }
    const F4 v0 = vec(m, at[0], 0.0f), v1 = vec(m, at[1], 0.0f), v2 = vec(m, at[2], 0.0f);
    Ordinary ok;
    ok.last(v0), ok.last(v1), ok.last(v2), ok.last(make4(with, by, first_half[4], second_half[4]));
    ok.last(load4(first_half)), ok.last(load4(second_half));
    if (!exact || !ok.all()) return false;
    const uint32_t extra = m.base[self + 32] >> 4;
    put32(m, frame, sp), put32(m, sp + 4, c.lr);
    for (uint32_t k = 0; k < 5; ++k) {
        const uint32_t save = frame + 176 + 16 * k;
        write64_stack(m, save, fp::bits(c.ps0[27 + k]));
        put_word(m, save + 8, first_half[k]), put_word(m, save + 12, second_half[k]);
    }
    for (uint32_t r = 19; r < 32; ++r) put32(m, frame + 124 + 4 * (r - 19), c.r[r]);
    if (extra) {
        put32(m, frame + 88, 0x43300000u), put32(m, frame + 92, extra);
        const float scale = fp::ffrom(read32(m, c.r[2] - 23916));
        put_one(c, 2, scale, scale);
    }
    put_pair(m, frame + 48, v0), put_word(m, frame + 56, first(lane<2>(v0)));
    put_pair(m, frame + 60, v1), put_word(m, frame + 68, first(lane<2>(v1)));
    put_pair(m, frame + 72, v2), put_word(m, frame + 80, first(lane<2>(v2)));
    // ... and the frame of the last of the three calls
    put32(m, frame - 32, frame), put32(m, frame + 4, 0x8017DE94u);
    put32(m, frame - 12, 0), put32(m, frame - 8, high_z), put32(m, frame - 4, course);
    c.r[0] = c.lr, c.r[3] = 0, c.r[4] = frame + 72, c.r[5] = frame + 48;
    put_one(c, 0, by, by), put_one(c, 1, with, with);
    c.cr = (c.cr & 0x0FFFFFFFu) | (under ? 8u : 4u) << 28;
    return true;
}

// CrsData::GridC::searchGround(this, plane, point, _, _, lists, triangles, corners; on the stack which
// kinds of ground count): the first triangle of a cell's list that the point is over. The original
// calls checkPosition for each; what that does with one the point is outside of is gone when it does
// the next. So those are passed over here on their bounds alone, and only the others are asked for in
// full, and the last one asked for if it was passed over: its registers and stack are what stays.
inline bool try_native_search_ground(Cpu& c) {
    using namespace native;
    constexpr uint32_t kCheckPosition = 0x8017DDD4u, kAfterCheck = 0x8017DB34u;  // GM4E01
    const uint32_t self = c.r[3], plane = c.r[4], point = c.r[5], sixth = c.r[6], triangles = c.r[9], corners = c.r[10];
    const uint32_t sp = c.r[1], frame = sp - 64, below = frame - 256 - 32, stack = sp + 16 - below;
    if (!gqr0_floats(c) || poll_due() || is_slow_n(self, 8) || is_slow_n(point, 12) || is_slow_n(below, stack)) return false;
    const Mem m{c.mem, c};
    const auto outside = [&](uint32_t a, uint32_t size) { return a - below >= stack && below - a >= size; };
    if (!outside(self, 8) || !outside(point, 12)) return false;

    put32(m, frame, sp), put32(m, sp + 4, c.lr);
    for (uint32_t r = 20; r < 32; ++r) put32(m, frame + 16 + 4 * (r - 20), c.r[r]);
    const uint32_t mode = get32(m, sp + 8), only_solid = m.base[sp + 15];
    uint32_t list = c.r[8] + 2 * get32(m, self + 4);
    c.r[1] = frame, c.r[23] = 0, c.r[24] = self, c.r[25] = plane, c.r[26] = point, c.r[27] = sixth;
    c.r[28] = triangles, c.r[29] = corners, c.r[30] = mode, c.r[31] = only_solid;

    // The point, and whether triangles can be passed over at all: not on a mirrored or turned course.
    float x = 0.0f, z = 0.0f;
    bool passing = false;
    const auto usual = [](uint32_t word) { return (word << 1) - 1u >= 0x00FFFFFFu; };  // (no subnormal number)
    const auto look = [&] {
        passing = false;
        if (is_slow(c.r[13] - 23608)) return;
        const uint32_t holder = get32(m, c.r[13] - 23608);
        if (is_slow(holder + 68)) return;
        const uint32_t course = get32(m, holder + 68);
        if (is_slow(course + 1244)) return;
        const uint32_t data = get32(m, course + 1244);
        if (is_slow(data + 4)) return;
        const uint32_t placing = get32(m, data + 4);
        if (is_slow(placing + 4) || m.base[placing + 4] != 0) return;
        const uint32_t px = get32(m, point), pz = get32(m, point + 8);
        x = fp::ffrom(px), z = fp::ffrom(pz);
        passing = usual(px) && usual(pz);
    };
    look();
    const auto passed_over = [&](uint32_t triangle) {
        if (is_slow_n(triangle, 36) || !outside(triangle, 36)) return false;
        const uint32_t bounds = m.base[triangle + 24];
        if ((bounds & bounds >> 1 & 0x55u) != 0) return false;  // (a fourth corner)
        uint32_t at[4];
        for (uint32_t k = 0; k < 3; ++k) {
            at[k] = corners + 12 * get32(m, triangle + 4 * k);
            if (is_slow_n(at[k], 12) || !outside(at[k], 12)) return false;
        }
        const uint32_t low_x = get32(m, at[bounds & 3u]), low_z = get32(m, at[bounds >> 2 & 3u] + 8);
        const uint32_t high_x = get32(m, at[bounds >> 4 & 3u]), high_z = get32(m, at[bounds >> 6] + 8);
        if (!usual(low_x) || !usual(low_z) || !usual(high_x) || !usual(high_z)) return false;
        // (All four at once: which side it is off can't be foreseen.)
        const auto apart = [](float a, float b) { return static_cast<unsigned>(a < b); };
        if ((apart(x, fp::ffrom(low_x)) | apart(fp::ffrom(high_x), x) | apart(z, fp::ffrom(low_z)) | apart(fp::ffrom(high_z), z)) == 0) return false;
        if (const uint32_t extra = m.base[triangle + 32] >> 4) {  // (the ground's thickness, which it works out first)
            const float scale = fp::ffrom(read32(m, c.r[2] - 23916));
            put32(m, frame - 256 + 88, 0x43300000u), put32(m, frame - 256 + 92, extra);
            put_one(c, 2, scale, scale);
        }
        return true;
    };
    const auto check = [&](uint32_t triangle, uint32_t i, uint32_t place) {
        c.r[3] = c.r[20] = triangle, c.r[4] = plane, c.r[5] = point, c.r[6] = sixth, c.r[7] = corners;
        c.r[21] = i, c.r[22] = place, c.lr = kAfterCheck;
        c.hooks->call(c, kCheckPosition);
        return (c.r[3] & 0xFFu) != 0;
    };

    uint32_t found = 0, left = 0, left_i = 0, left_place = 0;  // `left`: passed over, and nothing asked since
    bool any_left = false;
    uint32_t field = 0;
    for (uint32_t i = 0;; ++i, list += 2) {
        const uint32_t count = read8(m, self);
        if (i >= count) {
            field = i == count ? 2u : 4u;
            break;
        }
        const uint32_t triangle = triangles + 36 * read16(m, list);
        if (only_solid && read8(m, triangle + 22) == 10) continue;
        if (mode == 1 || mode == 2) {
            if ((read8(m, triangle + 22) == 2) != (mode == 2)) continue;
        }
        if (passing && passed_over(triangle)) {
            left = triangle, left_i = i, left_place = list, any_left = true;
            continue;
        }
        any_left = false;
        if (check(triangle, i, list)) {
            found = triangle, field = 4;
            break;
        }
        look();
    }
    if (any_left) check(left, left_i, left_place);

    for (uint32_t r = 20; r < 32; ++r) c.r[r] = get32(m, frame + 16 + 4 * (r - 20));
    c.r[3] = found, c.r[1] = sp;
    c.r[0] = c.lr = get32(m, sp + 4);
    c.cr = (c.cr & 0x0FFFFFFFu) | (field | (c.xer_so & 1u)) << 28;
    return true;
}

#else
QILIN_NO_NATIVE(try_native_check_position)
QILIN_NO_NATIVE(try_native_search_ground)
#endif

}  // namespace qilin::rt
