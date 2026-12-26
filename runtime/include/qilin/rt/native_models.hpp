// The course objects' models, natively (GM4E01's names): ExModel::setCurrentViewNo with the
// ShapePktControl::ctrlPacket it calls for every shape of every model, which shows or hides the
// shape's packet by whether the control's bit for the view is set. Each step follows a pointer into
// memory the frame hasn't touched yet, so nearly all of its time is waiting for that; here the
// pointers some shapes ahead are fetched while the shapes before them are done, and a packet that
// already says the right thing is not written.
//
// Most models have a handful of shapes, too few to look ahead in. But the objects are the same ones in
// the same order for each view and from frame to frame, so what the last walk touched says what this one
// will (ahead.hpp): the lines some steps on are asked for, whatever object, model or packet they belong to.
//
// The same reads in the same order otherwise, those of the lists again for every shape: a packet
// written could, for all this routine knows, be one of them.
#pragma once

#include <cstdint>

#include "qilin/rt/ahead.hpp"
#include "qilin/rt/cpu.hpp"
#include "qilin/rt/native_memory.hpp"

namespace qilin::rt {

// (this, view)
inline bool try_native_set_current_view(Cpu& c) {
    const uint32_t self = c.r[3], view = c.r[4], sp = c.r[1];
    if (is_slow_n(sp - 32, 40) || poll_due()) return false;
    const Mem m{c.mem, c};
    const uint32_t bit = (view & 32u) ? 0 : 1u << (view & 31u);
    put32(m, sp - 32, sp), put32(m, sp + 4, c.lr);
    for (uint32_t r = 26; r < 32; ++r) put32(m, sp - 24 + 4 * (r - 26), c.r[r]);
    constexpr uint32_t kShape = 60, kControl = 12;
    g_trail.visit(m, self + 4);
    const auto poll = [&] {
        c.r[1] = sp - 32;
        c.hooks->poll(c);
        c.r[1] = sp;
    };
    uint32_t i = 0, count;
    for (;; ++i) {
        count = read16(m, self + 4);
        if (i >= count) break;
        if (i != 0 && poll_due()) [[unlikely]] poll();
        const uint32_t models = read32(m, self + 12) + 4 * i;
        g_trail.visit(m, models);
        const uint32_t model = read32(m, models);
        if (model == 0) continue;
        const uint32_t files = read32(m, self + 8) + 4 * i;
        g_trail.visit(m, files);
        const uint32_t file = read32(m, files);
        g_trail.visit(m, file + 124);
        const uint32_t shapes = read16(m, file + 124);
        if (shapes == 0) continue;
        g_trail.visit(m, model + 196);
        for (uint32_t j = 0; j < shapes; ++j) {
            if (j != 0 && poll_due()) [[unlikely]] poll();
            const uint32_t list = read32(m, model + 196);
            g_trail.visit(m, list + kShape * j + kControl);
            const uint32_t control = read32(m, list + kShape * j + kControl);
            g_trail.visit(m, control + 4);
            const uint32_t views = read16(m, control + 8), packet = read32(m, control + 4), flags = read32(m, packet + 16);
            g_trail.visit(m, packet + 16);
            const uint32_t now = (views & bit) ? flags | 16u : flags & ~16u;
            if (now != flags || is_slow(packet + 16)) write32(m, packet + 16, now);
            c.r[5] = views;
        }
    }
    c.r[0] = c.lr = get32(m, sp + 4);
    for (uint32_t r = 26; r < 32; ++r) c.r[r] = get32(m, sp - 24 + 4 * (r - 26));
    c.r[3] = i;
    c.cr = (c.cr & 0x0FFFFFFFu) | (((i > count ? 4u : 2u) | (c.xer_so & 1u)) << 28);
    return true;
}

}  // namespace qilin::rt
