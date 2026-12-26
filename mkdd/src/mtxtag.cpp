// The game's two position-matrix loaders, natively: the same bytes to the
// write-gather pipe as the originals, and for the recorder who is loading and
// under which view matrix, so a matrix can be found again in the next frame
// and pictures drawn between the two (interp.hpp; docs/enhancements.md has
// why these two functions are every door but the indexed loads).
//
// Both are leaves, read from the retail code (GM4E01 rev 0):
//
//   J3DFifoLoadPosMtxImm(Mtx m, u32 id)   80067A64, 0x84 bytes, 10 callers
//     stb 0x10; sth 11; sth (id * 4) & 0xFFFF; then twelve lwz/stw of m.
//     J3D passes id already times three, so id * 4 is the XF address.
//   GXLoadPosMtxImm(Mtx m, u32 id)        800C20D8, 0x50 bytes, 65 callers
//     stb 0x10; stw (id * 4) | 0x000B0000; then six psq_l/psq_st pairs of m
//     through GQR0 (floats as they are).
//
// What the originals leave in r0 and r4-r6 (and GX's in f0-f5) is not
// reproduced: they are volatile and no caller reads them after the call. The
// paired-single copy would quieten a signalling NaN where this copies the
// bits; a matrix holds none. tools/check/mtxtag_check.py compares the bytes
// both ways when a DOL is given.
//
// Not active until the plan (data/GM4E01/plan.tsv) marks the two ranges
// replaced and main.cpp gives replacements() to rt::provide: until then the
// lifted originals run, nothing is tagged, and pictures between frames are
// not offered (interp::supported()).
#include <atomic>
#include <cstdint>
#include <iterator>
#include <span>
#include <vector>

#include "build.hpp"
#include "gpu.hpp"
#include "interp.hpp"
#include "texture.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd::mtxtag {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// j3dSys (the running build's place; GM4E01's 803ACF90): +0 mViewMtx, the camera being drawn
// (48 bytes); +0x40 the J3DShapePacket being drawn (J3DShapePacket::draw, 80050608).
constexpr uint32_t kViewMatrix = 0, kShapePacket = 0x40;
std::atomic<uint32_t> g_j3d_sys{0};  // set with the replacements (main thread), read by the game's

std::atomic<bool> g_installed{false};

// The karts' wheels: KartCtrl's 32 KartSus from +0xC0, four a kart, and the second pairs some karts
// have from +0x140, two a kart; each begins with the wheel's ExModel (KartDisp::MakeTireDispMatrix,
// 802D320C). KartCtrl::DrwaParts (802A068C) draws them by ExModel::simpleDraw, whose loads of a
// matrix know the ExModel (kSites below).
constexpr uint32_t kWheels = 0xC0, kWheelCount = 32 + 16;
std::atomic<uint32_t> g_kart_ctrl{0};  // the running build's KartCtrl instance, set with the replacements
std::atomic<uint32_t> g_wheels[kWheelCount];  // the wheels' ExModels (note_wheels), 0 where there is none
// One bit for each of the wheels' addresses: nearly every other model is told from them by one look.
std::atomic<uint64_t> g_wheel_bits[8];
uint32_t wheel_bit(uint32_t a) { return (a * 0x9E3779B1u) >> 23; }  // 0 to 511
bool in_ram(uint32_t a) { return a >= 0x80000000u && a < 0x817FF000u && (a & 3u) == 0; }
struct RestoreMatrixContext {
    uint8_t previous;
    ~RestoreMatrixContext() { set_matrix_context(previous); }
};

void J3DFifoLoadPosMtxImm(Cpu& c) {
    // The packet's address is a multiple of four: bits 0 and 1 mark the other kinds of tag.
    const uint32_t sys = g_j3d_sys.load(std::memory_order_relaxed);
    load_position_matrix(c, c.r[3], c.r[4] << 2, rt::peek32(sys + kShapePacket) & ~3u, sys + kViewMatrix);
}
// Call sites of GXLoadPosMtxImm that draw many things of a kind, one call each: which thing it
// is stands in a register the caller keeps across the call (read from each function's code: the
// register is set once, from an argument, and not written again before the call). With it a
// particle or a course object pairs with itself in the frame before; without it only the n-th
// load of the site with the n-th, which fails for all of them when one appears or goes (in the
// demo races: nine particles in ten, and every simple model on one frame in ten).
// Each by its function (a place) and the call's return offset in it (GM4E01's addresses: a
// build whose code differs there would need its own offsets).
struct Site {
    const char* function;
    uint32_t offset;  // the return address's, from the function's start
    uint8_t reg;      // the register that tells
    bool pointer;     // its value is the address of the thing's address (a list iterator)
};
constexpr Site kSites[] = {
    {"JPADrawBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x9C, 31, false},      // 8007D3A0: the particle, r4 kept in r31
    {"JPADrawRotBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0xD8, 31, false},   // 8007D4C0: r31
    {"JPADrawDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x31C, 29, false},     // 8007DDA8: r29
    {"JPADrawRotDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x390, 30, false},  // 8007E1B4: r30
    {"JPADrawDBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x1C8, 30, false},    // 8007E408: r30
    // stParticleDraw::drawParentBillBoard(iterator&) (80200140): the list link the iterator is at
    {"drawParentBillBoard__14stParticleDrawFR29JSUListIterator<10stParticle>", 0xA0, 31, true},
    {"drawParentDirectional__14stParticleDrawFR29JSUListIterator<10stParticle>", 0x648, 31, true},  // 80200870
    {"simpleDraw__7ExModelFUlPA4_fUl", 0x468, 27, false},  // ExModel::simpleDraw (80183758): the model (this), kept in r27
};
constexpr size_t kSiteCount = sizeof kSites / sizeof kSites[0], kSimpleDraw = kSiteCount - 1;
// The sites' return addresses in the running build: set with the replacements.
std::atomic<uint32_t> g_site_lr[kSiteCount];
// One bit for each of them: most calls come from elsewhere, and skip the search.
std::atomic<uint64_t> g_site_bits{0};
uint64_t site_bit(uint32_t lr) { return uint64_t{1} << (lr >> 2 & 63u); }
// TFlareLine::draw's place (below).
std::atomic<uint32_t> g_flare{0};

void GXLoadPosMtxImm(Cpu& c) {
    // Who called: one call site is one kind of thing drawn (a particle system's
    // draw, a 2D pane, the course). Bit 1 says so.
    uint32_t id = 0;
    bool wheel = false;
    if (g_site_bits.load(std::memory_order_relaxed) & site_bit(c.lr))
        for (size_t i = 0; i < kSiteCount; ++i)
            if (g_site_lr[i].load(std::memory_order_relaxed) == c.lr) {
                id = kSites[i].pointer ? rt::read32(c, c.r[kSites[i].reg]) : c.r[kSites[i].reg];
                wheel = i == kSimpleDraw && is_wheel(id);
                break;
            }
    const RestoreMatrixContext restore{set_matrix_context(gx::kContextNone)};
    set_matrix_context(wheel ? gx::kContextWheel : restore.previous);
    load_position_matrix(c, c.r[3], c.r[4] << 2, (c.lr & ~3u) | 2u, g_j3d_sys.load(std::memory_order_relaxed) + kViewMatrix, id);
}

// Race2D's marks that follow a kart: the lifted function runs as it is (the plan's `wrap`),
// and the matrices loaded while it does carry the context (its J2D panes' loads: the caller a
// tag holds is J2D's own, the same for every picture on the screen).
// (Index: the place in kWrappers below, in the same order.)
constexpr const char* kFollowsWorld[] = {"drawPlayerMark__6Race2DFv", "drawAlarm__6Race2DFv", "drawBomb__6Race2DFv"};
template <size_t Index>
void follows_world_wrapper(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at(kFollowsWorld[Index]));
    const RestoreMatrixContext restore{set_matrix_context(gx::kContextFollowsWorld)};
    original(c);
}
// ZCaptureNode::getZValue (8029582C, a leaf: the first pixel's Z from the node's 2x2 Z24X8
// copy, its buffer at this+8; doldecomp's names). Race2D::calcPlayerMark and TFlareLine::calc
// call it in the pass after the one whose drawing made the copy (RaceDrawer::drawSceneFirstStage),
// when the console's GPU has made it long since. Here the copy is answered as soon as the
// renderer has drawn up to it: the decoder is caught up with what the game has sent, and the
// read waits for the copy to reach memory (texture.hpp).
void z_value_wrapper(Cpu& c) {
    const uint32_t buffer = rt::read32(c, c.r[3] + 8);
    sync_decoder();
    gx::await_cpu_copy(buffer & 0x03FFFFFFu);
    static const rt::GuestFn original = rt::wrapped(build::at("getZValue__Q214ZCaptureScreen12ZCaptureNodeFv"));
    original(c);
}

const build::Native kWrappers[] = {
    {"drawPlayerMark__6Race2DFv", follows_world_wrapper<0>, "Race2D::drawPlayerMark"},
    {"drawAlarm__6Race2DFv", follows_world_wrapper<1>, "Race2D::drawAlarm"},
    {"drawBomb__6Race2DFv", follows_world_wrapper<2>, "Race2D::drawBomb"},
    {"getZValue__Q214ZCaptureScreen12ZCaptureNodeFv", z_value_wrapper, "ZCaptureNode::getZValue"},
};

const build::Native kReplacements[] = {
    {"J3DFifoLoadPosMtxImm__FPA4_fUl", J3DFifoLoadPosMtxImm, "J3DFifoLoadPosMtxImm"},
    {"GXLoadPosMtxImm", GXLoadPosMtxImm},
};

}  // namespace

std::span<const rt::Provided> replacements() {
    // The running build's places, for the natives to compare and read (they run later, on the game's threads).
    g_j3d_sys.store(build::at("j3dSys"), std::memory_order_relaxed);
    uint64_t sites = 0;
    for (size_t i = 0; i < kSiteCount; ++i) {
        const uint32_t lr = build::at(kSites[i].function) + kSites[i].offset;
        g_site_lr[i].store(lr, std::memory_order_relaxed);
        sites |= site_bit(lr);
    }
    g_site_bits.store(sites, std::memory_order_relaxed);
    g_flare.store(build::at("draw__10TFlareLineFv"), std::memory_order_relaxed);
    g_kart_ctrl.store(build::at("mCtrl__8KartCtrl"), std::memory_order_relaxed);
    g_installed.store(true, std::memory_order_relaxed);
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}
std::span<const rt::Provided> wrappers() {
    static std::vector<rt::Provided> at;
    return build::resolve(kWrappers, at);
}
bool installed() { return g_installed.load(std::memory_order_relaxed); }

void note_wheels(bool race) {
    const uint32_t place = g_kart_ctrl.load(std::memory_order_relaxed);
    const uint32_t ctrl = race && place ? rt::peek32(place) : 0;  // (never cleared by the game: only a race's is good)
    uint64_t bits[std::size(g_wheel_bits)] = {};
    for (uint32_t i = 0; i < kWheelCount; ++i) {
        const uint32_t wheel = in_ram(ctrl) ? rt::peek32(ctrl + kWheels + 4 * i) : 0;
        const uint32_t model = in_ram(wheel) ? rt::peek32(wheel) : 0;
        g_wheels[i].store(model, std::memory_order_relaxed);
        if (model) bits[wheel_bit(model) >> 6] |= uint64_t{1} << (wheel_bit(model) & 63u);
    }
    for (size_t i = 0; i < std::size(bits); ++i) g_wheel_bits[i].store(bits[i], std::memory_order_relaxed);
}
bool is_wheel(uint32_t ex_model) {
    const uint32_t bit = wheel_bit(ex_model);
    if (!ex_model || !(g_wheel_bits[bit >> 6].load(std::memory_order_relaxed) >> (bit & 63u) & 1u)) return false;
    for (const auto& w : g_wheels)
        if (w.load(std::memory_order_relaxed) == ex_model) return true;
    return false;
}

// The lens flare (TFlareLine::draw, GM4E01's 8026F5B0, 0x350 bytes) loads its own
// matrices: its two calls to GXLoadPosMtxImm return to 8026F668 and 8026F794.
// The marks over karts, the alarm and the bomb marks (Race2D::drawPlayerMark,
// drawAlarm, drawBomb) can't be told this way: they draw through J2DPicture,
// so the caller the tag holds is J2D's own, the same for every picture. Their
// wrappers above give their loads a context instead.
bool follows_world(const gx::Frame&, const gx::Draw& d) {
    if (gx::draw_context(d) == gx::kContextFollowsWorld) return true;
    const uint32_t tag = gx::draw_tag(d);
    uint32_t flare = g_flare.load(std::memory_order_relaxed);
    if (!flare && qilin::running_build()) g_flare.store(flare = build::at("draw__10TFlareLineFv"), std::memory_order_relaxed);
    return (tag & 3u) == 2u && tag - flare < 0x350u;
}

}  // namespace mkdd::mtxtag
