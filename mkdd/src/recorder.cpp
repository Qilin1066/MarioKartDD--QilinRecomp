// The guest's side of drawing (recorder.hpp).
//
// As the command processor decodes a primitive, its vertices are read here
// (direct or through the CP's arrays, in the vertex attribute table's
// formats), the XF and BP state it draws with is snapshotted, and its
// textures are decoded from guest memory as they are at that command. EFB
// copies are recorded in order with the draws, and the copy to the external
// frame buffer ends a frame, which goes to the renderer.
//
// Formats, scales and the fixed-function rules are the hardware's, as
// Dolphin documents them (VideoCommon: VertexLoader*.cpp, CPMemory.h,
// XFMemory.h, BPMemory.h, RenderState.cpp). Facts only; the code is ours.
// The lights, viewport, scissor, depth range and fog are from YAGCD, libogc and
// Nintendo's patents instead (docs/prior-art.md).
#include "recorder.hpp"
#include "early_show.hpp"
#include "memory_watch.hpp"
#include "same_bytes.hpp"
#include "latency.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include "qilin/rt/flight.hpp"
#include "qilin/rt/fine_condition.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "gx.hpp"
#include "hud.hpp"
#include "kept_geometry.hpp"
#include "qilin/rt/system.hpp"
#include "texture.hpp"

namespace mkdd::gx {
namespace rt = qilin::rt;

namespace {

RecorderStats g_stats;
std::unique_ptr<Frame> g_frame = std::make_unique<Frame>();
// How the picture being recorded holds its bits across the EFB's format changes (record_pixel_format):
// 0 RGB8's, 1 RGBA6's; 0xFF until the frame's first change says (each frame starts from what it has).
uint32_t g_held_format = 0xFFu;

// The switches read for every primitive, read once at start-up (a function's own static is a guard to
// check each time it runs).
bool env_set(const char* name) {
    const char* e = std::getenv(name);
    return e && *e && *e != '0';
}
const bool g_check_decode = env_set("MKDD_CHECK_DECODE");  // the fast decoders and incremental states checked
const bool g_force_full = env_set("MKDD_FULL_VERTICES");   // always the full vertex layout (tests both)
const bool g_join_on = [] { const char* e = std::getenv("MKDD_JOIN"); return !(e && *e == '0'); }();  // MKDD_JOIN=0: a draw a primitive

// Every shape seen, by its words, and by id for the renderer's threads.
struct ShapeHash {
    size_t operator()(const ShapeWords& w) const {
        uint64_t h = 0x9E3779B97F4A7C15ull;
        for (uint32_t x : w) h = (h ^ x) * 0x100000001B3ull;
        return size_t(h ^ (h >> 29));
    }
};
std::unordered_map<ShapeWords, uint32_t, ShapeHash> g_shape_ids;  // the guest thread's
std::mutex g_shapes_lock;
std::deque<ShapeWords> g_shapes;  // by id
uint32_t g_state = 0;
int32_t g_tev_regs[4][4] = {}, g_konst[4][4] = {};
float g_last_normal[3] = {0, 0, 1}, g_last_tangent[3] = {}, g_last_binormal[3] = {};

// ---- vertices

float as_float(uint32_t v) { return std::bit_cast<float>(v); }
// (A load and a byte swap: MSVC doesn't see one in shifts and ors, and these read every vertex.)
uint16_t be16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}
uint32_t be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}

// Forced inline: one per vertex attribute (MSVC spells it differently).
#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_RECORDER_INLINE __forceinline
#else
#define QILIN_RECORDER_INLINE [[gnu::always_inline]] inline
#endif
// Kept out of the per-primitive path (its stack frame, its unwinding set-up, its locals' probes).
#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_RECORDER_OUT_OF_LINE __declspec(noinline)
#else
#define QILIN_RECORDER_OUT_OF_LINE [[gnu::noinline]]
#endif

unsigned component_size(unsigned fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : 4; }
QILIN_RECORDER_INLINE float component(const uint8_t* p, unsigned fmt, float scale, bool scale_bytes) {
    switch (fmt) {
        case 0: return scale_bytes ? p[0] * scale : p[0];
        case 1: return scale_bytes ? static_cast<int8_t>(p[0]) * scale : static_cast<int8_t>(p[0]);
        case 2: return be16(p) * scale;
        case 3: return static_cast<int16_t>(be16(p)) * scale;
        default: return as_float(be32(p));
    }
}
QILIN_RECORDER_INLINE float normal_component(const uint8_t* p, unsigned fmt) {
    // Fixed scales: the fraction is the type's. (Times the power of two's inverse: the same float as the
    // division, which MSVC keeps as a division.)
    switch (fmt) {
        case 0: return float(p[0]) * (1.0f / 128.0f);
        case 1: return float(static_cast<int8_t>(p[0])) * (1.0f / 64.0f);
        case 2: return float(be16(p)) * (1.0f / 32768.0f);
        case 3: return float(static_cast<int16_t>(be16(p))) * (1.0f / 16384.0f);
        default: return as_float(be32(p));
    }
}

// MKDD_DFF: the span of each vertex array the primitive being recorded reads.
uint32_t g_use_lo[16], g_use_hi[16];
void note_array(unsigned array, uint32_t offset, uint32_t bytes) {
    g_use_lo[array] = std::min(g_use_lo[array], offset);
    g_use_hi[array] = std::max(g_use_hi[array], offset + bytes);
}

// Whether this is the first time: what a game asks for that isn't there is told once, not every frame.
bool first_time(std::atomic<bool>& said) { return !said.load(std::memory_order_relaxed) && !said.exchange(true, std::memory_order_relaxed); }

// An element outside MEM1 reads as zeros. The console's GPU reads whatever its bus answers there and goes
// on: a pointer left over from a scene that is gone ended the game here.
const uint8_t* array_data(const Registers& r, unsigned array, uint32_t index, uint32_t bytes, uint32_t offset = 0) {
    const uint32_t base = r.cp[0xA0 + array], stride = r.cp[0xB0 + array];
    const uint32_t element = index * stride + offset;
    const uint32_t a = (base + element) & 0x03FFFFFFu;
    if (in_memory(a, bytes)) {
        if (g_dff_use) [[unlikely]] note_array(array, element, bytes);
        return rt::guest_ptr(0x80000000u | a);
    }
    static std::atomic<bool> said{false};
    if (first_time(said))
        rt::log("gpu: vertex array %u: element %u (%u bytes at %08X) is outside MEM1: read as zeros (said once)", array, index, bytes, base + element);
    alignas(16) static const uint8_t zeros[64] = {};
    return zeros;
}

void read_color(const uint8_t* p, unsigned fmt, uint8_t* out) {
    switch (fmt) {
        case 0: {  // RGB565
            const unsigned v = be16(p);
            out[0] = uint8_t((((v >> 11) & 31) << 3) | (((v >> 11) & 31) >> 2));
            out[1] = uint8_t((((v >> 5) & 63) << 2) | (((v >> 5) & 63) >> 4));
            out[2] = uint8_t(((v & 31) << 3) | ((v & 31) >> 2));
            out[3] = 255;
            break;
        }
        case 1: case 2: out[0] = p[0], out[1] = p[1], out[2] = p[2], out[3] = 255; break;  // RGB888, RGB888x
        case 3: {  // RGBA4444
            const unsigned v = be16(p);
            for (int i = 0; i < 4; ++i) out[i] = uint8_t(((v >> (12 - 4 * i)) & 15) * 17);
            break;
        }
        case 4: {  // RGBA6666
            const uint32_t v = (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
            for (int i = 0; i < 4; ++i) {
                const unsigned c = (v >> (18 - 6 * i)) & 63;
                out[i] = uint8_t((c << 2) | (c >> 4));
            }
            break;
        }
        default: out[0] = p[0], out[1] = p[1], out[2] = p[2], out[3] = p[3]; break;  // RGBA8888
    }
}
unsigned color_size(unsigned fmt) { return fmt == 0 || fmt == 3 ? 2 : fmt == 1 || fmt == 4 ? 3 : 4; }

// An indexed array, resolved once per primitive: a lookup is then a compare
// and a multiply-add (array_data checks and translates every element).
struct Array {
    const uint8_t* host = nullptr;
    uint32_t stride = 0, last = 0;  // the highest index whose element lies in memory
    bool any = false;               // false: no element does (array_data reports it)
};

struct Format {
    uint32_t vcd_lo, vcd_hi, a, b, c;
    unsigned pos_fmt, pos_n, nrm_fmt, col_fmt[2], tc_fmt[8], tc_n[8];
    float pos_scale, tc_scale[8];
    bool nbt, nbt3, dequant;
    Array arrays[12];  // 0 position, 1 normal, 2-3 colours, 4-11 texture coordinates
};

// The array's elements of `bytes` each, as far as they stay inside MEM1.
Array resolve_array(const Registers& r, unsigned array, uint32_t bytes) {
    Array a;
    const uint32_t base = r.cp[0xA0 + array] & 0x03FFFFFFu, stride = r.cp[0xB0 + array];
    const uint32_t end = kMem1Size;
    if (!in_memory(base, bytes)) return a;
    a.host = rt::guest_ptr(0x80000000u | base);
    a.stride = stride;
    a.last = stride == 0 ? 0xFFFFFFFFu : (end - base - bytes) / stride;
    a.any = true;
    return a;
}
void resolve_arrays(const Registers& r, Format& f);
Format format_of(const Registers& r, unsigned vat) {
    Format f{};
    f.vcd_lo = r.cp[0x50];
    f.vcd_hi = r.cp[0x60];
    f.a = r.cp[0x70 + vat];
    f.b = r.cp[0x80 + vat];
    f.c = r.cp[0x90 + vat];
    f.pos_n = (f.a & 1) ? 3 : 2;
    f.pos_fmt = (f.a >> 1) & 7;
    f.pos_scale = 1.0f / float(1u << ((f.a >> 4) & 31));
    f.nbt = (f.a >> 9) & 1;
    f.nrm_fmt = (f.a >> 10) & 7;
    f.col_fmt[0] = (f.a >> 14) & 7;
    f.col_fmt[1] = (f.a >> 18) & 7;
    f.dequant = (f.a >> 30) & 1;
    f.nbt3 = (f.a >> 31) & 1;
    const unsigned n[8] = {(f.a >> 21) & 1, f.b & 1, (f.b >> 9) & 1, (f.b >> 18) & 1, (f.b >> 27) & 1, (f.c >> 5) & 1, (f.c >> 14) & 1, (f.c >> 23) & 1};
    const unsigned fm[8] = {(f.a >> 22) & 7, (f.b >> 1) & 7, (f.b >> 10) & 7, (f.b >> 19) & 7, (f.b >> 28) & 7, (f.c >> 6) & 7, (f.c >> 15) & 7, (f.c >> 24) & 7};
    const unsigned fr[8] = {(f.a >> 25) & 31, (f.b >> 4) & 31, (f.b >> 13) & 31, (f.b >> 22) & 31, f.c & 31, (f.c >> 9) & 31, (f.c >> 18) & 31, (f.c >> 27) & 31};
    for (int i = 0; i < 8; ++i) {
        f.tc_n[i] = n[i] ? 2 : 1;
        f.tc_fmt[i] = fm[i];
        f.tc_scale[i] = 1.0f / float(1u << fr[i]);
    }
    resolve_arrays(r, f);
    return f;
}
// The indexed arrays the format reads, with the bytes an element takes (the others none): again on
// their own when only the arrays' registers change (cp_arrays_changed).
void resolve_arrays(const Registers& r, Format& f) {
    for (Array& a : f.arrays) a = Array{};
    const auto indexed = [](unsigned how) { return how >= 2; };
    if (indexed((f.vcd_lo >> 9) & 3)) f.arrays[0] = resolve_array(r, 0, component_size(f.pos_fmt) * f.pos_n);
    if (indexed((f.vcd_lo >> 11) & 3) && !(f.nbt && f.nbt3))
        f.arrays[1] = resolve_array(r, 1, component_size(f.nrm_fmt) * (f.nbt ? 9 : 3));
    for (unsigned c = 0; c < 2; ++c)
        if (indexed((f.vcd_lo >> (13 + 2 * c)) & 3)) f.arrays[2 + c] = resolve_array(r, 2 + c, color_size(f.col_fmt[c]));
    for (unsigned t = 0; t < 8; ++t)
        if (indexed((f.vcd_hi >> (2 * t)) & 3)) f.arrays[4 + t] = resolve_array(r, 4 + t, component_size(f.tc_fmt[t]) * f.tc_n[t]);
}

// Read one vertex; returns the bytes it took.
size_t read_vertex(const Registers& r, const Format& f, const uint8_t* p, Vertex& v, uint32_t& has) {
    const uint8_t* const start = p;
    std::memset(&v, 0, sizeof v);
    has = 0;
    uint8_t mtx[9];
    const uint32_t ia = r.cp[0x30], ib = r.cp[0x40];
    mtx[0] = uint8_t(ia & 63);
    for (int i = 0; i < 4; ++i) mtx[1 + i] = uint8_t((ia >> (6 + 6 * i)) & 63);
    for (int i = 0; i < 4; ++i) mtx[5 + i] = uint8_t((ib >> (6 * i)) & 63);
    if (f.vcd_lo & 1) {
        mtx[0] = *p++ & 63;
        has |= kHasPosMatrix;
    }
    for (int i = 0; i < 8; ++i)
        if (f.vcd_lo & (2u << i)) {
            mtx[1 + i] = *p++ & 63;
            has |= kHasTexMatrix0 << i;
        }
    // Direct data is here; indexed data is in an array.
    const auto source = [&](unsigned how, unsigned array, uint32_t bytes) -> const uint8_t* {
        if (how == 1) {
            const uint8_t* d = p;
            p += bytes;
            return d;
        }
        uint32_t index;
        if (how == 2) index = *p++;
        else index = be16(p), p += 2;
        const Array& a = f.arrays[array];
        if (a.any && index <= a.last) [[likely]] {
            if (g_dff_use) [[unlikely]] note_array(array, index * a.stride, bytes);
            return a.host + size_t(index) * a.stride;
        }
        return array_data(r, array, index, bytes);  // reports it
    };
    // Position.
    {
        const unsigned how = (f.vcd_lo >> 9) & 3;
        if (how) {  // (none: all at the origin, so its triangles are empty; plan_of tells)
            const unsigned cs = component_size(f.pos_fmt);
            const uint8_t* d = source(how, 0, cs * f.pos_n);
            for (unsigned k = 0; k < f.pos_n; ++k) v.pos[k] = component(d + k * cs, f.pos_fmt, f.pos_scale, f.dequant);
        }
    }
    // Normal, and with NBT the tangent and binormal.
    {
        const unsigned how = (f.vcd_lo >> 11) & 3;
        if (how) {
            const unsigned cs = component_size(f.nrm_fmt);
            float* dst[3] = {v.normal, v.tangent, v.binormal};
            const unsigned vectors = f.nbt ? 3 : 1;
            if (how != 1 && f.nbt && f.nbt3) {  // an index for each vector
                for (unsigned k = 0; k < 3; ++k) {
                    const uint32_t index = how == 2 ? *p : be16(p);
                    p += how == 2 ? 1 : 2;
                    // Each index reads only its own three components. Other vectors may lie past MEM1.
                    const uint8_t* d = array_data(r, 1, index, 3 * cs, 3 * k * cs);
                    for (unsigned j = 0; j < 3; ++j) dst[k][j] = normal_component(d + j * cs, f.nrm_fmt);
                }
            } else {
                const uint8_t* d = source(how, 1, cs * 3 * vectors);
                for (unsigned k = 0; k < vectors; ++k)
                    for (unsigned j = 0; j < 3; ++j) dst[k][j] = normal_component(d + (3 * k + j) * cs, f.nrm_fmt);
            }
            has |= kHasNormal | (f.nbt ? kHasTangent | kHasBinormal : 0);
            std::memcpy(g_last_normal, v.normal, 12);
            if (f.nbt) std::memcpy(g_last_tangent, v.tangent, 12), std::memcpy(g_last_binormal, v.binormal, 12);
        }
        if (!(has & kHasNormal)) std::memcpy(v.normal, g_last_normal, 12);
        if (!(has & kHasTangent)) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
    }
    // Colours: with only one, both channels get it; with none, white.
    uint8_t col[2][4] = {{255, 255, 255, 255}, {255, 255, 255, 255}};
    for (unsigned c = 0; c < 2; ++c) {
        const unsigned how = (f.vcd_lo >> (13 + 2 * c)) & 3;
        if (!how) continue;
        read_color(source(how, 2 + c, color_size(f.col_fmt[c])), f.col_fmt[c], col[c]);
        has |= kHasColor0 << c;
    }
    if ((has & kHasColor0) && !(has & kHasColor1)) std::memcpy(col[1], col[0], 4);
    if (!(has & kHasColor0) && (has & kHasColor1)) std::memcpy(col[0], col[1], 4);
    std::memcpy(v.color0, col[0], 4);
    std::memcpy(v.color1, col[1], 4);
    // Texture coordinates.
    for (unsigned t = 0; t < 8; ++t) {
        const unsigned how = (f.vcd_hi >> (2 * t)) & 3;
        if (!how) continue;
        const unsigned cs = component_size(f.tc_fmt[t]);
        const uint8_t* d = source(how, 4 + t, cs * f.tc_n[t]);
        for (unsigned k = 0; k < f.tc_n[t]; ++k) v.uv[t][k] = component(d + k * cs, f.tc_fmt[t], f.tc_scale[t], f.dequant);
        has |= kHasUv0 << t;
    }
    v.matrices[0] = mtx[0] | (uint32_t(mtx[1]) << 8) | (uint32_t(mtx[2]) << 16) | (uint32_t(mtx[3]) << 24);
    v.matrices[1] = mtx[4] | (uint32_t(mtx[5]) << 8) | (uint32_t(mtx[6]) << 16) | (uint32_t(mtx[7]) << 24);
    v.matrices[2] = mtx[8];
    return size_t(p - start);
}

// A vertex format compiled to steps, once per primitive: a vertex then runs
// only the attributes its format has, with formats, sizes and the default
// matrix indices worked out (read_vertex's rules; it remains for the one
// layout this doesn't take, NBT with an index per vector).
struct Step {
    enum Kind : uint8_t { kPosMtx, kTexMtx, kPos, kNormal, kColor, kUv } kind;
    uint8_t how, fmt, n, slot, cs;  // n: components (or normal vectors); slot: matrix, colour or UV number
    float scale;
};
struct Fused;
struct Plan {
    Step steps[24];
    unsigned count = 0;
    uint8_t mtx[9];
    uint32_t has = 0;  // what the attributes give
    bool usable = true;
    // A decoder specialised to this layout where it is one of the game's common ones (decode_fused); else null.
    size_t (*fused_small)(const Registers&, const Format&, const Plan&, const uint8_t*, uint32_t, SmallVertex*) = nullptr;
    size_t (*fused_tiny)(const Registers&, const Format&, const Plan&, const uint8_t*, uint32_t, TinyVertex*) = nullptr;
    size_t (*fused_full)(const Registers&, const Format&, const Plan&, const uint8_t*, uint32_t, Vertex*) = nullptr;
    const Fused* layout = nullptr;  // its entry in kFused (its decoders with and without index checks; pick_fused)
};
void choose_fused(Plan& pl, const Format& f);
void pick_fused(Plan& pl, const Format& f);
void set_default_matrices(Plan& pl, const Registers& r) {
    const uint32_t ia = r.cp[0x30], ib = r.cp[0x40];
    pl.mtx[0] = uint8_t(ia & 63);
    for (int i = 0; i < 4; ++i) pl.mtx[1 + i] = uint8_t((ia >> (6 + 6 * i)) & 63);
    for (int i = 0; i < 4; ++i) pl.mtx[5 + i] = uint8_t((ib >> (6 * i)) & 63);
}
Plan plan_of(const Registers& r, const Format& f) {
    Plan pl;
    set_default_matrices(pl, r);
    const auto add = [&](Step st) { pl.steps[pl.count++] = st; };
    if (f.vcd_lo & 1) add({Step::kPosMtx, 0, 0, 0, 0, 0, 0}), pl.has |= kHasPosMatrix;
    for (uint8_t i = 0; i < 8; ++i)
        if (f.vcd_lo & (2u << i)) add({Step::kTexMtx, 0, 0, 0, i, 0, 0}), pl.has |= kHasTexMatrix0 << i;
    const unsigned pos_how = (f.vcd_lo >> 9) & 3;
    if (pos_how == 0) {  // the general reader steps over such vertices
        static std::atomic<bool> said{false};
        if (first_time(said)) rt::log("gpu: vertices without a position (VCD %08X %08X): nothing to draw (said once)", f.vcd_lo, f.vcd_hi);
        pl.usable = false;
        return pl;
    }
    add({Step::kPos, uint8_t(pos_how), uint8_t(f.pos_fmt), uint8_t(f.pos_n), 0, uint8_t(component_size(f.pos_fmt)), f.pos_scale});
    if (const unsigned how = (f.vcd_lo >> 11) & 3) {
        if (how != 1 && f.nbt && f.nbt3) pl.usable = false;
        add({Step::kNormal, uint8_t(how), uint8_t(f.nrm_fmt), uint8_t(f.nbt ? 3 : 1), 0, uint8_t(component_size(f.nrm_fmt)), 0});
        pl.has |= kHasNormal | (f.nbt ? kHasTangent | kHasBinormal : 0);
    }
    for (uint8_t c = 0; c < 2; ++c)
        if (const unsigned how = (f.vcd_lo >> (13 + 2 * c)) & 3) {
            add({Step::kColor, uint8_t(how), uint8_t(f.col_fmt[c]), 0, c, uint8_t(color_size(f.col_fmt[c])), 0});
            pl.has |= kHasColor0 << c;
        }
    for (uint8_t t = 0; t < 8; ++t)
        if (const unsigned how = (f.vcd_hi >> (2 * t)) & 3) {
            add({Step::kUv, uint8_t(how), uint8_t(f.tc_fmt[t]), uint8_t(f.tc_n[t]), t, uint8_t(component_size(f.tc_fmt[t])), f.tc_scale[t]});
            pl.has |= kHasUv0 << t;
        }
    choose_fused(pl, f);
    return pl;
}

// One vertex by its plan, straight into the frame's layout (Vertex, or
// SmallVertex when the format has no tangents and at most four texture
// coordinates); returns the bytes it took.
template <class V>
size_t decode_vertex(const Registers& r, const Format& f, const Plan& pl, const uint8_t* p, V& v) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    const uint8_t* const start = p;
    uint8_t mtx[9];
    std::memcpy(mtx, pl.mtx, 9);
    std::memset(v.uv, 0, sizeof v.uv);
    v.pos[2] = 0;
    uint8_t col[2][4] = {{255, 255, 255, 255}, {255, 255, 255, 255}};
    const auto fetch = [&](unsigned how, unsigned array, uint32_t bytes) -> const uint8_t* {
        if (how == 1) {
            const uint8_t* d = p;
            p += bytes;
            return d;
        }
        uint32_t index;
        if (how == 2) index = *p++;
        else index = be16(p), p += 2;
        const Array& a = f.arrays[array];
        if (a.any && index <= a.last) [[likely]] {
            if (g_dff_use) [[unlikely]] note_array(array, index * a.stride, bytes);
            return a.host + size_t(index) * a.stride;
        }
        return array_data(r, array, index, bytes);  // reports it
    };
    bool normal = false;
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        switch (st.kind) {
            case Step::kPosMtx: mtx[0] = *p++ & 63; break;
            case Step::kTexMtx: mtx[1 + st.slot] = *p++ & 63; break;
            case Step::kPos: {
                const uint8_t* d = fetch(st.how, 0, st.cs * st.n);
                if (st.fmt == 4) {  // float, the common case
                    for (unsigned k = 0; k < st.n; ++k) v.pos[k] = as_float(be32(d + 4 * k));
                } else {
                    for (unsigned k = 0; k < st.n; ++k) v.pos[k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                }
                break;
            }
            case Step::kNormal: {
                const uint8_t* d = fetch(st.how, 1, st.cs * 3 * st.n);
                float nbt[3][3];
                if (st.fmt == 4) {  // float
                    for (unsigned k = 0; k < st.n; ++k)
                        for (unsigned j = 0; j < 3; ++j) nbt[k][j] = as_float(be32(d + 4 * (3 * k + j)));
                } else {
                    for (unsigned k = 0; k < st.n; ++k)
                        for (unsigned j = 0; j < 3; ++j) nbt[k][j] = normal_component(d + (3 * k + j) * st.cs, st.fmt);
                }
                std::memcpy(v.normal, nbt[0], 12);
                normal = true;
                std::memcpy(g_last_normal, nbt[0], 12);
                if (st.n == 3) {
                    std::memcpy(g_last_tangent, nbt[1], 12), std::memcpy(g_last_binormal, nbt[2], 12);
                    if constexpr (kFull) std::memcpy(v.tangent, nbt[1], 12), std::memcpy(v.binormal, nbt[2], 12);
                }
                break;
            }
            case Step::kColor: read_color(fetch(st.how, 2 + st.slot, st.cs), st.fmt, col[st.slot]); break;
            case Step::kUv: {
                const uint8_t* d = fetch(st.how, 4 + st.slot, st.cs * st.n);
                if constexpr (!kFull) {
                    if (st.slot >= std::extent_v<decltype(V::uv)>) [[unlikely]]
                        rt::fatal(nullptr, "texture coordinate %u in the compact vertex layout", unsigned(st.slot));
                }
                if (st.fmt == 4) {  // float
                    for (unsigned k = 0; k < st.n; ++k) v.uv[st.slot][k] = as_float(be32(d + 4 * k));
                } else {
                    for (unsigned k = 0; k < st.n; ++k) v.uv[st.slot][k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                }
                break;
            }
        }
    }
    if (!normal) std::memcpy(v.normal, g_last_normal, 12);
    if constexpr (kFull)
        if (!(pl.has & kHasTangent)) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
    if ((pl.has & kHasColor0) && !(pl.has & kHasColor1)) std::memcpy(col[1], col[0], 4);
    if (!(pl.has & kHasColor0) && (pl.has & kHasColor1)) std::memcpy(col[0], col[1], 4);
    std::memcpy(v.color0, col[0], 4);
    std::memcpy(v.color1, col[1], 4);
    v.matrices[0] = mtx[0] | (uint32_t(mtx[1]) << 8) | (uint32_t(mtx[2]) << 16) | (uint32_t(mtx[3]) << 24);
    v.matrices[1] = mtx[4] | (uint32_t(mtx[5]) << 8) | (uint32_t(mtx[6]) << 16) | (uint32_t(mtx[7]) << 24);
    v.matrices[2] = mtx[8];
    return size_t(p - start);
}

// Each of `count` vertices' element of an attribute (`size` bytes a vertex,
// the attribute at `off`): inline (How 1) or by an 8- or 16-bit index (2, 3)
// into array `a`, given to body(i, element). The way of fetching is a template
// argument so each loop has none of the others' branches.
template <unsigned How, class Body>
void each_at(const Registers& r, const Array& a, unsigned array, uint32_t bytes, const uint8_t* data, unsigned size, unsigned off,
             uint32_t count, Body& body) {
    const bool dff = g_dff_use;
    const uint8_t* const host = a.host;
    const uint32_t stride = a.stride, last = a.any ? a.last : 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = data + size_t(i) * size + off;
        if constexpr (How == 1) {
            body(i, p);
        } else {
            const uint32_t index = How == 2 ? p[0] : be16(p);
            if (a.any && index <= last) [[likely]] {
                if (dff) [[unlikely]] note_array(array, index * stride, bytes);
                body(i, host + size_t(index) * stride);
            } else {
                body(i, array_data(r, array, index, bytes));  // reports it
            }
        }
    }
}
template <class Body>
void each_element(unsigned how, const Registers& r, const Array& a, unsigned array, uint32_t bytes, const uint8_t* data, unsigned size,
                  unsigned off, uint32_t count, Body& body) {
    switch (how) {
        case 1: each_at<1>(r, a, array, bytes, data, size, off, count, body); break;
        case 2: each_at<2>(r, a, array, bytes, data, size, off, count, body); break;
        default: each_at<3>(r, a, array, bytes, data, size, off, count, body); break;
    }
}

// A primitive's vertices by its plan, an attribute at a time across all of
// them (decode_vertex's results, the same bytes): each inner loop has one
// format and one way of fetching, rather than a switch per attribute per
// vertex. Every vertex of a primitive has the same size, so each attribute
// sits at the same offset in each. Returns the bytes the vertices took.
template <class V>
size_t decode_columns(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    // Each step's offset in a vertex, and the vertex's size.
    unsigned at[24], size = 0;
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        at[i] = size;
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx) size += 1;
        else if (st.how == 2) size += 1;
        else if (st.how == 3) size += 2;
        else size += st.kind == Step::kPos ? st.cs * st.n : st.kind == Step::kNormal ? st.cs * 3u * st.n
                     : st.kind == Step::kColor ? st.cs : st.cs * st.n;
    }
    // The defaults for what the format doesn't give.
    uint32_t m0 = 0, m1 = 0;
    for (int k = 0; k < 4; ++k) m0 |= uint32_t(pl.mtx[k]) << (8 * k), m1 |= uint32_t(pl.mtx[4 + k]) << (8 * k);
    for (uint32_t i = 0; i < count; ++i) {
        V& v = out[i];
        std::memset(v.uv, 0, sizeof v.uv);
        v.pos[0] = v.pos[1] = v.pos[2] = 0;  // (every byte of a vertex is written: the frame's vectors don't zero them)
        std::memcpy(v.normal, g_last_normal, 12);
        if constexpr (kFull) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
        std::memset(v.color0, 255, 4), std::memset(v.color1, 255, 4);
        v.matrices[0] = m0, v.matrices[1] = m1, v.matrices[2] = pl.mtx[8];
    }
    for (unsigned s = 0; s < pl.count; ++s) {
        const Step& st = pl.steps[s];
        const unsigned off = at[s];
        // Each vertex's element of the step's array, inline or by index, given to `body`.
        const auto each = [&](unsigned array, uint32_t bytes, auto&& body) {
            each_element(st.how, r, f.arrays[array], array, bytes, data, size, off, count, body);
        };
        switch (st.kind) {
            case Step::kPosMtx:
                for (uint32_t i = 0; i < count; ++i)
                    out[i].matrices[0] = (out[i].matrices[0] & ~0xFFu) | (data[size_t(i) * size + off] & 63u);
                break;
            case Step::kTexMtx: {
                const unsigned slot = 1u + st.slot, word = slot / 4, shift = 8 * (slot % 4);
                for (uint32_t i = 0; i < count; ++i)
                    out[i].matrices[word] = (out[i].matrices[word] & ~(0xFFu << shift)) | ((data[size_t(i) * size + off] & 63u) << shift);
                break;
            }
            case Step::kPos: {
                const uint32_t bytes = st.cs * st.n;
                if (st.fmt == 4 && st.n == 3) {
                    each(0, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].pos[0] = as_float(be32(d)), out[i].pos[1] = as_float(be32(d + 4)), out[i].pos[2] = as_float(be32(d + 8));
                    });
                } else {
                    each(0, bytes, [&](uint32_t i, const uint8_t* d) {
                        for (unsigned k = 0; k < st.n; ++k) out[i].pos[k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                    });
                }
                break;
            }
            case Step::kNormal: {
                const uint32_t bytes = st.cs * 3u * st.n;
                if (st.n == 1) {
                    if (st.fmt == 4) {
                        each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                            for (unsigned j = 0; j < 3; ++j) out[i].normal[j] = as_float(be32(d + 4 * j));
                        });
                    } else {
                        each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                            for (unsigned j = 0; j < 3; ++j) out[i].normal[j] = normal_component(d + j * st.cs, st.fmt);
                        });
                    }
                } else {  // normal, tangent, binormal
                    each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                        float nbt[3][3];
                        for (unsigned k = 0; k < 3; ++k)
                            for (unsigned j = 0; j < 3; ++j) nbt[k][j] = normal_component(d + (3 * k + j) * st.cs, st.fmt);
                        std::memcpy(out[i].normal, nbt[0], 12);
                        if constexpr (kFull) std::memcpy(out[i].tangent, nbt[1], 12), std::memcpy(out[i].binormal, nbt[2], 12);
                        if (i + 1 == count) std::memcpy(g_last_tangent, nbt[1], 12), std::memcpy(g_last_binormal, nbt[2], 12);
                    });
                }
                std::memcpy(g_last_normal, out[count - 1].normal, 12);
                break;
            }
            case Step::kColor:
                each(2u + st.slot, st.cs, [&](uint32_t i, const uint8_t* d) { read_color(d, st.fmt, st.slot ? out[i].color1 : out[i].color0); });
                break;
            case Step::kUv: {
                if constexpr (!kFull) {
                    if (st.slot >= std::extent_v<decltype(V::uv)>) [[unlikely]]
                        rt::fatal(nullptr, "texture coordinate %u in the compact vertex layout", unsigned(st.slot));
                }
                const uint32_t bytes = st.cs * st.n;
                const unsigned a = 4u + st.slot, slot = st.slot;
                const float scale = st.scale;
                if (st.fmt == 4 && st.n == 2) {
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].uv[slot][0] = as_float(be32(d)), out[i].uv[slot][1] = as_float(be32(d + 4));
                    });
                } else if (st.fmt == 3 && st.n == 2) {  // signed 16-bit pairs: the game's models
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].uv[slot][0] = float(int16_t(be16(d))) * scale;
                        out[i].uv[slot][1] = float(int16_t(be16(d + 2))) * scale;
                    });
                } else {
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        for (unsigned k = 0; k < st.n; ++k) out[i].uv[slot][k] = component(d + k * st.cs, st.fmt, scale, f.dequant);
                    });
                }
                break;
            }
        }
    }
    // One colour given: both are it (decode_vertex's rule).
    const bool c0 = pl.has & kHasColor0, c1 = pl.has & kHasColor1;
    if (c0 != c1)
        for (uint32_t i = 0; i < count; ++i)
            c0 ? std::memcpy(out[i].color1, out[i].color0, 4) : std::memcpy(out[i].color0, out[i].color1, 4);
    return size_t(size) * count;
}

// The game's models come in a handful of layouts, every attribute by a 16-bit
// index (a race frame: 30,000 primitives of 4.6 vertices, nine in ten in six
// layouts). For those, a decoder compiled for the layout: one pass a vertex,
// each attribute at a constant offset with a constant format, and every byte
// of the vertex written once (decode_columns' results, the same bytes).
enum Code : uint8_t { kCPosMtx, kCTexMtx0, kCTexMtx1, kCPosF3, kCNrmS16, kCNrmF, kCColRGBA8, kCUv0S16, kCUv1S16 };
constexpr unsigned code_bytes(Code c) { return c == kCPosMtx || c == kCTexMtx0 || c == kCTexMtx1 ? 1 : 2; }
template <Code... C>
constexpr std::array<unsigned, sizeof...(C)> code_offsets() {
    std::array<unsigned, sizeof...(C)> at{};
    unsigned o = 0, i = 0;
    ((at[i++] = o, o += code_bytes(C)), ...);
    return at;
}
// kWide: every array the layout reads holds as many elements as its 16-bit index can number
// (pick_fused), so no index needs checking.
template <bool kWide>
struct FusedIn {
    const Registers& r;
    const Format& f;
    // The element an index in the vertex points at (array_data reports one outside memory).
    QILIN_RECORDER_INLINE const uint8_t* element(unsigned array, uint32_t bytes, const uint8_t* p) const {
        const Array& a = f.arrays[array];
        const uint32_t index = be16(p);
        if constexpr (kWide) return a.host + size_t(index) * a.stride;
        if (a.any && index <= a.last) [[likely]] return a.host + size_t(index) * a.stride;
        return array_data(r, array, index, bytes);
    }
};
// (`in` is unused by a matrix index's step: maybe_unused, as GCC may count a use only in a discarded branch as none.)
template <Code C, unsigned At, class In, class V>
QILIN_RECORDER_INLINE void fused_step([[maybe_unused]] const In& in, const uint8_t* p, V& v) {
    if constexpr (C == kCPosMtx) {
        v.matrices[0] = (v.matrices[0] & ~0xFFu) | (p[At] & 63u);
    } else if constexpr (C == kCTexMtx0) {
        v.matrices[0] = (v.matrices[0] & ~0xFF00u) | ((p[At] & 63u) << 8);
    } else if constexpr (C == kCTexMtx1) {
        v.matrices[0] = (v.matrices[0] & ~0xFF0000u) | ((p[At] & 63u) << 16);
    } else if constexpr (C == kCPosF3) {
        const uint8_t* d = in.element(0, 12, p + At);
        v.pos[0] = as_float(be32(d)), v.pos[1] = as_float(be32(d + 4)), v.pos[2] = as_float(be32(d + 8));
    } else if constexpr (C == kCNrmS16) {
        const uint8_t* d = in.element(1, 6, p + At);
        for (unsigned j = 0; j < 3; ++j) v.normal[j] = float(static_cast<int16_t>(be16(d + 2 * j))) * (1.0f / 16384.0f);
    } else if constexpr (C == kCNrmF) {
        const uint8_t* d = in.element(1, 12, p + At);
        for (unsigned j = 0; j < 3; ++j) v.normal[j] = as_float(be32(d + 4 * j));
    } else if constexpr (C == kCColRGBA8) {  // the only colour: both channels are it
        const uint8_t* d = in.element(2, 4, p + At);
        std::memcpy(v.color0, d, 4), std::memcpy(v.color1, d, 4);
    } else {
        constexpr unsigned slot = C == kCUv0S16 ? 0 : 1;
        const uint8_t* d = in.element(4 + slot, 4, p + At);
        const float scale = in.f.tc_scale[slot];
        v.uv[slot][0] = float(int16_t(be16(d))) * scale;
        v.uv[slot][1] = float(int16_t(be16(d + 2))) * scale;
    }
}
// A vertex's steps, forced inline (as a lambda over the index sequence, MSVC called it for every vertex).
template <class V, class In, Code... C, size_t... I>
QILIN_RECORDER_INLINE void fused_vertex(const In& in, const uint8_t* p, V& v, std::index_sequence<I...>) {
    static constexpr auto kAt = code_offsets<C...>();
    (fused_step<C, kAt[I]>(in, p, v), ...);
}
template <class V, bool kWide, Code... C>
size_t decode_fused(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    constexpr unsigned kSize = (code_bytes(C) + ...);
    constexpr bool kNormal = ((C == kCNrmS16 || C == kCNrmF) || ...), kColor = ((C == kCColRGBA8) || ...);
    uint32_t m0 = 0, m1 = 0;
    for (int k = 0; k < 4; ++k) m0 |= uint32_t(pl.mtx[k]) << (8 * k), m1 |= uint32_t(pl.mtx[4 + k]) << (8 * k);
    const uint32_t m2 = pl.mtx[8];
    const FusedIn<kWide> in{r, f};
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* const p = data + size_t(i) * kSize;
        V& v = out[i];
        if constexpr (!kNormal) std::memcpy(v.normal, g_last_normal, 12);
        if constexpr (kFull) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
        if constexpr (!kColor) std::memset(v.color0, 255, 4), std::memset(v.color1, 255, 4);
        std::memset(v.uv, 0, sizeof v.uv);
        v.matrices[0] = m0, v.matrices[1] = m1, v.matrices[2] = m2;
        fused_vertex<V, FusedIn<kWide>, C...>(in, p, v, std::make_index_sequence<sizeof...(C)>{});
    }
    if constexpr (kNormal) std::memcpy(g_last_normal, out[count - 1].normal, 12);
    return size_t(kSize) * count;
}
struct Fused {
    Code codes[6];
    unsigned n;
    decltype(Plan::fused_small) small, small_wide;
    decltype(Plan::fused_tiny) tiny, tiny_wide;
    decltype(Plan::fused_full) full, full_wide;
};
template <Code... C>
constexpr Fused fused() {
    return {{C...}, sizeof...(C), &decode_fused<SmallVertex, false, C...>, &decode_fused<SmallVertex, true, C...>,
            &decode_fused<TinyVertex, false, C...>, &decode_fused<TinyVertex, true, C...>,
            &decode_fused<Vertex, false, C...>, &decode_fused<Vertex, true, C...>};
}
// The layouts, as counted in race frames (one view and four) and the menus.
constexpr Fused kFused[] = {
    fused<kCPosF3, kCColRGBA8, kCUv0S16>(),
    fused<kCPosF3, kCNrmS16, kCUv0S16>(),
    fused<kCPosF3, kCColRGBA8, kCUv0S16, kCUv1S16>(),
    fused<kCPosF3, kCNrmF>(),
    fused<kCPosMtx, kCTexMtx0, kCPosF3, kCNrmS16, kCUv0S16>(),
    fused<kCPosF3, kCNrmS16>(),
    fused<kCPosF3, kCNrmF, kCUv0S16>(),
    fused<kCPosMtx, kCPosF3, kCNrmS16, kCUv0S16>(),
    fused<kCPosF3, kCUv0S16>(),
    fused<kCPosMtx, kCTexMtx1, kCPosF3, kCNrmS16, kCUv0S16>(),  // (an eighth of a race frame's primitives)
};
void choose_fused(Plan& pl, const Format& f) {
    if (!pl.usable || pl.count > 6) return;
    Code codes[6];
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        const bool idx16 = st.how == 3;
        switch (st.kind) {
            case Step::kPosMtx: codes[i] = kCPosMtx; break;
            case Step::kTexMtx: if (st.slot > 1) return; codes[i] = st.slot ? kCTexMtx1 : kCTexMtx0; break;
            case Step::kPos: if (!idx16 || st.fmt != 4 || st.n != 3) return; codes[i] = kCPosF3; break;
            case Step::kNormal:
                if (!idx16 || st.n != 1 || (st.fmt != 3 && st.fmt != 4)) return;
                codes[i] = st.fmt == 3 ? kCNrmS16 : kCNrmF;
                break;
            case Step::kColor:
                if (!idx16 || st.fmt != 5 || st.slot != 0) return;
                codes[i] = kCColRGBA8;
                break;
            case Step::kUv:
                if (!idx16 || st.fmt != 3 || st.n != 2 || st.slot > 1) return;
                codes[i] = st.slot ? kCUv1S16 : kCUv0S16;
                break;
        }
    }
    for (const Fused& k : kFused)
        if (k.n == pl.count && std::equal(codes, codes + pl.count, k.codes)) {
            pl.layout = &k;
            pick_fused(pl, f);
            return;
        }
}
// The layout's decoders without index checks where every array its indices read is that wide (each
// index then lies in memory: array_data is never needed), else the checked ones. Worked out when the
// arrays are resolved, from the CP registers they are kept for (checking each index was two compares
// and two branches an attribute of every vertex).
void pick_fused(Plan& pl, const Format& f) {
    const Fused* k = pl.layout;
    if (!k) return;
    bool wide = true;
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx) continue;
        const unsigned array = st.kind == Step::kPos ? 0u : st.kind == Step::kNormal ? 1u : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
        const Array& a = f.arrays[array];
        wide = wide && a.any && a.last >= 65535u;  // (every attribute of a kFused layout has a 16-bit index)
    }
    pl.fused_small = wide ? k->small_wide : k->small, pl.fused_tiny = wide ? k->tiny_wide : k->tiny;
    pl.fused_full = wide ? k->full_wide : k->full;
}
template <class V>
size_t decode_best(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    if (!g_dff_use) [[likely]] {  // (the capture notes the elements read: decode_columns does)
        if constexpr (std::is_same_v<V, SmallVertex>) {
            if (pl.fused_small) return pl.fused_small(r, f, pl, data, count, out);
        } else if constexpr (std::is_same_v<V, TinyVertex>) {
            if (pl.fused_tiny) return pl.fused_tiny(r, f, pl, data, count, out);
        } else {
            if (pl.fused_full) return pl.fused_full(r, f, pl, data, count, out);
        }
    }
    return decode_columns(r, f, pl, data, count, out);
}

// decode_best, and with MKDD_CHECK_DECODE=1 checked against
// decode_vertex vertex by vertex (byte for byte, the last normals too): a
// fatal error at the first difference. For tests and after changing either.
template <class V>
QILIN_RECORDER_OUT_OF_LINE size_t decode_and_check(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out);
// (The check out of line: its vector had every primitive's decode set up for unwinding.)
template <class V>
size_t decode_checked(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    if (!g_check_decode) [[likely]] return decode_best(r, f, pl, data, count, out);
    return decode_and_check(r, f, pl, data, count, out);
}
template <class V>
size_t decode_and_check(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    float last[3][3];
    std::memcpy(last[0], g_last_normal, 12), std::memcpy(last[1], g_last_tangent, 12), std::memcpy(last[2], g_last_binormal, 12);
    const size_t used = decode_best(r, f, pl, data, count, out);
    float after[3][3];
    std::memcpy(after[0], g_last_normal, 12), std::memcpy(after[1], g_last_tangent, 12), std::memcpy(after[2], g_last_binormal, 12);
    std::memcpy(g_last_normal, last[0], 12), std::memcpy(g_last_tangent, last[1], 12), std::memcpy(g_last_binormal, last[2], 12);
    std::vector<V> ref(count);
    size_t ref_used = 0;
    for (uint32_t i = 0; i < count; ++i) ref_used += decode_vertex(r, f, pl, data + ref_used, ref[i]);
    if (ref_used != used) rt::fatal(nullptr, "MKDD_CHECK_DECODE: %llu bytes by columns, %llu by vertex",
                                    static_cast<unsigned long long>(used), static_cast<unsigned long long>(ref_used));
    for (uint32_t i = 0; i < count; ++i)
        if (std::memcmp(&ref[i], &out[i], sizeof(V)) != 0)
            rt::fatal(nullptr, "MKDD_CHECK_DECODE: vertex %u of %u differs", i, count);
    if (std::memcmp(after[0], g_last_normal, 12) || std::memcmp(after[1], g_last_tangent, 12) || std::memcmp(after[2], g_last_binormal, 12))
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: the last normals differ");
    return used;
}

// ---- state

// The parts of a State, by what they're made from: a new state copies the one
// before and redoes only the parts whose registers changed since (most draws
// change a matrix or two, not 5 KB of state): recorder.hpp's StatePart, g_parts.
// The load each matrix slot holds (the frame's loads), and the view last given.
uint32_t g_slot_load[kMatrixSlots] = {kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad};
uint16_t g_view = kNoView;
uint32_t g_view_number = 0;  // gpu.cpp's for it, 0: none
// An indirect matrix's scale (GXSetIndTexMtx: its exponent plus 17), six bits: two at bits 22-23
// of each of its three registers, the low two in the first.
int ind_mtx_scale(uint32_t A, uint32_t B, uint32_t C) {
    return int(((A >> 22) & 3) | (((B >> 22) & 3) << 2) | (((C >> 22) & 3) << 4));
}
// Each indirect stage set-up the run draws with, logged the first time (up to 16): which TEV stage,
// its indirect stage, format, bias, bump alpha, matrix (static 0-2, or S/T dynamic), the matrix's
// scale as a power of two, wrap, add-previous and the LOD from the unmodified coordinate.
void log_indirect(const Registers& r) {
    static uint64_t seen[16];
    static unsigned n_seen = 0;
    const uint32_t gen = r.bp[0x00];
    if (n_seen >= 16 || ((gen >> 16) & 7) == 0) return;
    const unsigned stages = ((gen >> 10) & 15) + 1;
    for (unsigned st = 0; st < stages && n_seen < 16; ++st) {
        const uint32_t ind = r.bp[0x10 + st] & 0x1FFFFF;
        if (ind == 0) continue;
        const unsigned mid = (ind >> 9) & 15, m = mid & 3;
        const int scale = m ? ind_mtx_scale(r.bp[0x03 + 3 * m], r.bp[0x04 + 3 * m], r.bp[0x05 + 3 * m]) : 17;
        const uint64_t key = uint64_t(ind) | uint64_t(st) << 21 | uint64_t(scale) << 25;
        if (std::find(seen, seen + n_seen, key) != seen + n_seen) continue;
        seen[n_seen++] = key;
        static const char* const kMatrices[16] = {"none", "0", "1", "2", "?", "S0", "S1", "S2", "?", "T0", "T1", "T2", "?", "?", "?", "?"};
        rt::log("gx: indirect: TEV stage %u from indirect stage %u: format %u, bias %u, bump alpha %u, matrix %s, scale 2^%d, "
                "wrap %u/%u, add %u, LOD unmodified %u",
                st, ind & 3, (ind >> 2) & 3, (ind >> 4) & 7, (ind >> 7) & 3, kMatrices[mid], scale - 17, (ind >> 13) & 7,
                (ind >> 16) & 7, (ind >> 20) & 1, (ind >> 19) & 1);
    }
}
void build_lights(const uint32_t* xf, State& s);
void build_xf_regs(const uint32_t* xf, State& s);
void build_bp(const Registers& r, State& s);

void build_state(const Registers& r, State& s, uint32_t parts) {
    if (parts == kPartAll) std::memset(&s, 0, sizeof s);
    const uint32_t* xf = r.xf;
    if (parts & kPartPos)
        for (int i = 0; i < 256; ++i) s.posmtx[i / 4][i % 4] = as_float(xf[i]);
    if (parts & kPartNormal)
        for (int i = 0; i < 32; ++i)
            for (int j = 0; j < 3; ++j) s.nrmmtx[i][j] = as_float(xf[0x400 + 3 * i + j]);
    if (parts & kPartPost)
        for (int i = 0; i < 256; ++i) s.postmtx[i / 4][i % 4] = as_float(xf[0x500 + i]);
    if (parts & kPartLights) build_lights(xf, s);
    if (parts & kPartXfRegs) build_xf_regs(xf, s);
    if (parts & (kPartBp | kPartXfRegs)) build_bp(r, s);
}

// The blocks of a State (States::kBlock bytes each) that rebuilding `parts` may change.
static_assert(offsetof(State, posmtx) == 0 && offsetof(State, nrmmtx) < offsetof(State, postmtx) &&
              offsetof(State, postmtx) < offsetof(State, lights) && offsetof(State, lights) < offsetof(State, projection) &&
              offsetof(State, projection) < offsetof(State, pixel_center) && offsetof(State, xf) < offsetof(State, bp) &&
              offsetof(State, bp) < offsetof(State, texdims) && offsetof(State, fog_range) < sizeof(State),
              "blocks_of takes the parts' members to lie in this order");
constexpr uint32_t blocks_in(size_t from, size_t to) {  // the blocks bytes [from, to) lie in
    uint32_t m = 0;
    for (size_t b = from / States::kBlock; b * States::kBlock < to; ++b) m |= 1u << b;
    return m;
}
constexpr uint32_t blocks_of(uint32_t parts) {
    uint32_t m = 0;
    if (parts & kPartPos) m |= blocks_in(offsetof(State, posmtx), offsetof(State, nrmmtx));
    if (parts & kPartNormal) m |= blocks_in(offsetof(State, nrmmtx), offsetof(State, postmtx));
    if (parts & kPartPost) m |= blocks_in(offsetof(State, postmtx), offsetof(State, lights));
    if (parts & kPartLights) m |= blocks_in(offsetof(State, lights), offsetof(State, projection));
    if (parts & kPartXfRegs) m |= blocks_in(offsetof(State, projection), offsetof(State, bp));
    if (parts & (kPartBp | kPartXfRegs)) m |= blocks_in(offsetof(State, bp), sizeof(State));
    return m;
}
static_assert(blocks_of(kPartAll) == (1u << States::kBlocks) - 1 && blocks_of(kPartPos) == 0xFu && blocks_in(0, 0) == 0);
// The state as last built: each new one is made from it, then kept in the frame's blocks.
State g_built{};
// Within the parts, what was written since the last state: XF words [lo, hi) of the position, normal and texture
// matrices, and BP registers by bit. A state then copies those alone (most draws load a matrix or two
// and change a few colours).
struct Written {
    uint32_t lo, hi;  // from the part's first word
    bool any() const { return lo < hi; }
    void add(uint32_t from, uint32_t to) { lo = std::min(lo, from), hi = std::max(hi, to); }
};
constexpr Written kNothing{~0u, 0};
Written g_pos{0, 0x100}, g_normals{0, 0x60}, g_post{0, 0x100};
void forget_written() {
    g_pos = g_normals = g_post = kNothing;
    g_bp_dirty[0] = g_bp_dirty[1] = g_bp_dirty[2] = g_bp_dirty[3] = 0;
}
uint32_t g_draw_shape = kNoLoad;
unsigned g_texture_maps = 0;
bool g_texture_maps_known = false;
// The draw last begun, and which of its parts the registers have been written for since: the next one
// takes the others as they are (three draws in four change neither viewport nor blending nor textures).
enum DrawPart : unsigned { kDrawView = 1, kDrawPipeline = 2, kDrawTextures = 4, kDrawAll = 7 };
Draw g_last_draw{};
bool g_last_alpha_target = false;
unsigned g_draw_stale = kDrawAll;
uint64_t g_draw_textures = 0;  // g_textures_serial when its textures were looked up
enum BpDerived : unsigned {
    kDerivedTexture = 1, kDerivedTev = 2, kDerivedIndirect = 4,
    kDerivedFog = 8, kDerivedFogViewport = 16, kDerivedZBias = 32, kAllDerived = 63,
};
constexpr uint64_t register_bits(unsigned first, unsigned last) {
    return ((uint64_t{1} << (last - first + 1)) - 1) << (first & 63);
}
void build_bp_derived(const Registers& r, State& s, unsigned changed = kAllDerived);
void build_whole(const Registers& r, State& s) {
    build_state(r, s, kPartAll);
    g_draw_shape = kNoLoad;
    g_texture_maps_known = false;
    g_draw_stale = kDrawAll;
    forget_written();
}
// build_state(r, s, parts) on the state last built, copying only what was written; returns the blocks it may have changed.
uint32_t build_changed(const Registers& r, State& s, uint32_t parts) {
    uint32_t blocks = blocks_of(parts & (kPartLights | kPartXfRegs));
    // (Floats by their bits. In whole rows, of a size the compiler knows.)
    const auto rows = [&](const Written& w, float (*to)[4], uint32_t from, size_t offset) {
        const uint32_t first = w.lo / 4, last = (w.hi + 3) / 4;
        for (uint32_t i = first; i < last; ++i) std::memcpy(to[i], r.xf + from + 4 * i, 16);
        blocks |= blocks_in(offset + 16 * size_t{first}, offset + 16 * size_t{last});
    };
    if (g_pos.any()) rows(g_pos, s.posmtx, 0, offsetof(State, posmtx));
    if (g_post.any()) rows(g_post, s.postmtx, 0x500, offsetof(State, postmtx));
    if (g_normals.any()) {
        const uint32_t first = g_normals.lo / 3, last = (g_normals.hi + 2) / 3;
        for (uint32_t i = first; i < last; ++i) std::memcpy(s.nrmmtx[i], r.xf + 0x400 + 3 * i, 12);
        blocks |= blocks_in(offsetof(State, nrmmtx) + 16 * size_t{first}, offsetof(State, nrmmtx) + 16 * size_t{last});
    }
    if (parts & kPartLights) build_lights(r.xf, s);
    if (parts & kPartXfRegs) build_xf_regs(r.xf, s), g_draw_stale |= kDrawView | kDrawPipeline;
    if (parts & kPartBp) {
        // Only the BP inputs to shape_of(), as opposed to colours or draw state.
        constexpr uint64_t kShapeLow = register_bits(0x10, 0x1F) | register_bits(0x25, 0x2F);
        constexpr uint64_t kShapeHigh = register_bits(0xC0, 0xDF) | register_bits(0xF6, 0xFD);
        const auto shape_field_changed = [&](unsigned reg, uint32_t bits) {
            return ((r.bp[reg] ^ s.bp[reg / 4][reg % 4]) & bits) != 0;
        };
        if ((g_bp_dirty[0] & kShapeLow) || (g_bp_dirty[3] & kShapeHigh) ||
            ((g_bp_dirty[0] & 1) && shape_field_changed(0x00, 0x73C00u)) ||
            ((g_bp_dirty[3] & register_bits(0xF3, 0xF3)) && shape_field_changed(0xF3, 0xFF0000u)) ||
            ((g_bp_dirty[3] & register_bits(0xF5, 0xF5)) && shape_field_changed(0xF5, 0xFu))) g_draw_shape = kNoLoad;
        constexpr uint64_t kPipelineLow = register_bits(0x00, 0x00) | register_bits(0x22, 0x22), kPipelineMiddle = register_bits(0x40, 0x43),
                           kPipelineHigh = register_bits(0xF3, 0xF3) | register_bits(0xF5, 0xF5);
        if ((g_bp_dirty[0] & kPipelineLow) | (g_bp_dirty[1] & kPipelineMiddle) | (g_bp_dirty[3] & kPipelineHigh)) g_draw_stale |= kDrawPipeline;
        if ((g_bp_dirty[0] & register_bits(0x20, 0x21)) | (g_bp_dirty[1] & register_bits(0x59, 0x59))) g_draw_stale |= kDrawView;
        if ((g_bp_dirty[0] & (register_bits(0x27, 0x2F) | register_bits(0x00, 0x00))) | g_bp_dirty[2]) g_draw_stale |= kDrawTextures;
        constexpr uint64_t kTextureMapRegs = (uint64_t{0x1FF} << 0x27) | 1;  // BP 0x27?0x2F and 0x00
        if (g_bp_dirty[0] & kTextureMapRegs) g_texture_maps_known = false;
        for (unsigned w = 0; w < 4; ++w)
            for (uint64_t m = g_bp_dirty[w]; m; m &= m - 1) {
                const unsigned reg = 64 * w + unsigned(std::countr_zero(m));
                s.bp[reg / 4][reg % 4] = r.bp[reg];
                blocks |= 1u << ((offsetof(State, bp) + 4 * reg) / States::kBlock);
            }
    }
    if (parts & (kPartBp | kPartXfRegs)) {
        // (The write mask, 0xFE, changes without a BP write's notice: set by its own write, cleared by the next.)
        if (uint32_t& mask = s.bp[0xFE / 4][0xFE % 4]; mask != r.bp[0xFE])
            mask = r.bp[0xFE], blocks |= blocks_in(offsetof(State, bp) + 4 * 0xFE, offsetof(State, bp) + 4 * 0xFF);
        unsigned derived = (parts & kPartXfRegs) ? kDerivedFogViewport : 0u;
        if (g_bp_dirty[0] & register_bits(0x30, 0x3F) ||
            g_bp_dirty[2] & (register_bits(0x88, 0x8B) | register_bits(0xA8, 0xAB))) derived |= kDerivedTexture;
        if (g_bp_dirty[3] & register_bits(0xE0, 0xE7)) derived |= kDerivedTev;
        if (g_bp_dirty[0] & register_bits(0x06, 0x0E)) derived |= kDerivedIndirect;
        if (g_bp_dirty[3] & register_bits(0xE9, 0xF2)) derived |= kDerivedFog;
        if (g_bp_dirty[3] & register_bits(0xE8, 0xE8)) derived |= kDerivedFogViewport;
        if (g_bp_dirty[3] & register_bits(0xF4, 0xF4)) derived |= kDerivedZBias;
        if (derived) build_bp_derived(r, s, derived);
        // (What each writes. All three blocks were compared for any BP write: two times in three nothing there had changed.)
        if (derived & kDerivedTexture) blocks |= blocks_in(offsetof(State, texdims), offsetof(State, tev_regs));
        if (derived & kDerivedTev) blocks |= blocks_in(offsetof(State, tev_regs), offsetof(State, indmtx));
        if (derived & kDerivedIndirect) blocks |= blocks_in(offsetof(State, indmtx), offsetof(State, misc));
        if (derived & (kDerivedFog | kDerivedFogViewport | kDerivedZBias)) blocks |= blocks_in(offsetof(State, misc), sizeof(State));
    }
    forget_written();
    return blocks;
}

// The eight lights (XF 0x600, 16 words each): word 3 the colour, 4-6 the angle's coefficients, 7-9
// the distance's, 10-12 the position, 13-15 the direction, or for specular the half-angle vector.
void build_lights(const uint32_t* xf, State& s) {
    for (unsigned l = 0; l < 8; ++l) {
        const uint32_t* const words = xf + 0x600 + 16 * l;
        State::Light& to = s.lights[l];
        for (unsigned k = 0; k < 4; ++k) to.color[k] = float(uint8_t(words[3] >> (24 - 8 * k)));  // R highest
        for (unsigned k = 0; k < 3; ++k) {
            to.cosatt[k] = as_float(words[4 + k]);
            to.distatt[k] = as_float(words[7 + k]);
            to.pos[k] = as_float(words[10 + k]);
        }
        // The shader divides by k0 + k1 d + k2 d^2: with all three left at 0 that is 0 at every distance.
        // Such a light doesn't fade, so k0 becomes a number too small to dim anything (one 255th over it
        // is past gx.vert's BRIGHTEST), whose square, for where the three are brought to length one,
        // is still well inside a float's range.
        if (to.distatt[0] == 0 && to.distatt[1] == 0 && to.distatt[2] == 0) to.distatt[0] = 0x1p-40f;
        // The direction at length one; what can't be had so (a zero vector's) is 0 (observed).
        const double x = as_float(words[13]), y = as_float(words[14]), z = as_float(words[15]);
        const double length = std::sqrt(x * x + y * y + z * z);
        const double unit[3] = {x / length, y / length, z / length};
        for (unsigned k = 0; k < 3; ++k) to.dir[k] = std::isfinite(unit[k]) ? float(unit[k]) : 0.0f;
    }
}

void build_xf_regs(const uint32_t* xf, State& s) {
    // Projection.
    float p[6];
    std::memcpy(p, xf + 0x1020, sizeof p);  // (by their bits: words read through a float pointer, a compiler may take them for unset)
    float m[16] = {};
    if (xf[0x1026] == 0) {  // perspective
        m[0] = p[0], m[2] = p[1], m[5] = p[2], m[6] = p[3], m[10] = p[4], m[11] = p[5], m[14] = -1.0f;
    } else {
        m[0] = p[0], m[3] = p[1], m[5] = p[2], m[7] = p[3], m[10] = p[4], m[11] = p[5], m[15] = 1.0f;
    }
    std::memcpy(s.projection, m, sizeof m);
    // What the vertex shader does besides the host's viewport, from GXSetViewport's registers (libogc):
    // half the width and height, and the depth range and its far end in 24 bits.
    const float half_width = as_float(xf[0x101A]), half_height = as_float(xf[0x101B]);
    const float range = as_float(xf[0x101C]), far_depth = as_float(xf[0x101F]);
    // The console samples 7/12 into a pixel and the host 6/12, so the picture moves by 1/12, in clip
    // units. (Observed. libogc and US 7,184,059 have the sample in the pixel's middle.) The sign is the
    // half size's, and tells the shader to mirror; the move itself is the same way for either.
    constexpr float kLate = 1.0f / 12.0f;
    s.pixel_center[0] = kLate / half_width;
    s.pixel_center[1] = kLate / half_height;
    // The depth's scale and offset: none where the host's viewport can hold the range. Elsewhere (and
    // for what isn't a number) that viewport is the whole of the depth, turned round for a negative
    // range, and these place the range in it (observed).
    constexpr float kDeepest = 16777215.0f;
    if (range >= 0.0f && range <= far_depth && far_depth <= kDeepest) {
        s.pixel_center[2] = 1.0f;
        s.pixel_center[3] = 0.0f;
    } else {
        const float end = far_depth / kDeepest;
        s.pixel_center[2] = std::fabs(range) / kDeepest;
        s.pixel_center[3] = range < 0.0f ? end : 1.0f - end;
    }
    for (int c = 0; c < 2; ++c)
        for (int k = 0; k < 4; ++k) {
            s.materials[c][k] = int32_t((xf[0x100A + c] >> (24 - 8 * k)) & 255);
            s.materials[2 + c][k] = int32_t((xf[0x100C + c] >> (24 - 8 * k)) & 255);
        }
    s.xf[0][0] = xf[0x1009] & 3;
    s.xf[0][1] = xf[0x100E];
    s.xf[0][2] = xf[0x100F];
    s.xf[0][3] = xf[0x1010];
    s.xf[1][0] = xf[0x1011];
    s.xf[1][1] = xf[0x1012] & 1;
    s.xf[1][2] = std::min(xf[0x103F] & 15, 8u);  // (the field has four bits; there are eight texgens and the shader's arrays hold eight)
    for (int i = 0; i < 8; ++i) s.xf[2 + i / 4][i % 4] = xf[0x1040 + i];
    for (int i = 0; i < 8; ++i) s.xf[4 + i / 4][i % 4] = xf[0x1050 + i];
}

void build_bp(const Registers& r, State& s) {
    for (int i = 0; i < 256; ++i) s.bp[i / 4][i % 4] = r.bp[i];
    build_bp_derived(r, s);
}
// The fog's range adjustment (GX_SetFogRangeAdj): its centre column, in EFB pixels. The register's is
// 342 more, as all of the console's screen positions are; the scissor box's offset is taken to be the
// usual 342 too.
void build_fog_viewport(const Registers& r, State& s) {
    s.fog[0][2] = float(int32_t(r.bp[0xE8] & 0x3FF) - 342);
    s.fog[0][3] = 0.0f;
    if (static bool said = false; !said && ((r.bp[0xE8] >> 10) & 1) && ((r.bp[0xF1] >> 21) & 7)) {
        said = true;
        const auto& t = s.fog_range;
        rt::log("gx: range fog on: centre %g, factors %g %g %g %g %g %g %g %g %g %g", double(s.fog[0][2]), double(t[0][0]), double(t[0][1]),
                double(t[0][2]), double(t[0][3]), double(t[1][0]), double(t[1][1]), double(t[1][2]), double(t[1][3]), double(t[2][0]), double(t[2][1]));
    }
}

// What the shaders take from BP registers worked out (and the range adjustment's centre).
void build_bp_derived(const Registers& r, State& s, unsigned changed) {
    if (changed & kDerivedTexture) {
        for (unsigned m2 = 0; m2 < 8; ++m2) {
            const uint32_t image0 = r.bp[(m2 < 4 ? 0x88 : 0xA8) + m2 % 4];
            s.texdims[m2][0] = int32_t((image0 & 0x3FF) + 1);
            s.texdims[m2][1] = int32_t(((image0 >> 10) & 0x3FF) + 1);
            s.texdims[m2][2] = int32_t((r.bp[0x30 + 2 * m2] & 0xFFFF) + 1);
            s.texdims[m2][3] = int32_t((r.bp[0x31 + 2 * m2] & 0xFFFF) + 1);
        }
    }
    if (changed & kDerivedTev) {
        std::memcpy(s.tev_regs, g_tev_regs, sizeof g_tev_regs);
        std::memcpy(s.konst, g_konst, sizeof g_konst);
    }
    if (changed & kDerivedIndirect) {
        log_indirect(r);
        // Indirect matrices: 11-bit signed S0.10 entries; the scale is 2^(scale - 17).
        for (int i = 0; i < 3; ++i) {
            const uint32_t A = r.bp[0x06 + 3 * i], B = r.bp[0x07 + 3 * i], C = r.bp[0x08 + 3 * i];
            const auto s11 = [](uint32_t v) { return int32_t(v << 21) >> 21; };
            // Six bits, two from each register: GXSetIndTexMtx's exponent runs from -17 to 46.
            const int scale = ind_mtx_scale(A, B, C);
            s.indmtx[2 * i][0] = s11(A), s.indmtx[2 * i][1] = s11(B), s.indmtx[2 * i][2] = s11(C);
            s.indmtx[2 * i + 1][0] = s11(A >> 11), s.indmtx[2 * i + 1][1] = s11(B >> 11), s.indmtx[2 * i + 1][2] = s11(C >> 11);
            s.indmtx[2 * i][3] = 17 - scale;
        }
    }
    if (changed & kDerivedFog) {
        // (libogc's GX_SetFog and GX_InitFogAdjTable, US 6,580,430.)
        // A and C: a sign, 8 bits of exponent and 11 of mantissa, a single's highest 20 bits.
        const auto top20 = [&](uint32_t reg) { return as_float((r.bp[reg] & 0xFFFFF) << 12); };
        s.fog[0][0] = top20(0xEE);
        s.fog[0][1] = top20(0xF1);
        s.misc[0][0] = int32_t(r.bp[0xEF] & 0xFFFFFF);  // B's magnitude
        s.misc[0][1] = int32_t(r.bp[0xF0] & 31);        // and its shift
        const uint32_t color = r.bp[0xF2];
        for (unsigned i = 0; i < 3; ++i) s.misc[1][i] = int32_t((color >> (16 - 8 * i)) & 255);
        // The range adjustment's table: ten factors in 4.8 fixed point, two to a register, the low half first.
        for (unsigned i = 0; i < 10; ++i)
            s.fog_range[i / 4][i % 4] = float((r.bp[0xE9 + i / 2] >> (12 * (i % 2))) & 0xFFF) / 256.0f;
    }
    if (changed & kDerivedFogViewport) build_fog_viewport(r, s);
    if (changed & kDerivedZBias) s.misc[2][0] = int32_t(r.bp[0xF4] & 0xFFFFFF);
}

// ---- pipeline state

constexpr uint8_t kSrcFactor[8] = {0, 1, 4, 5, 6, 7, 8, 9};  // GX source factors as Vulkan's
constexpr uint8_t kDstFactor[8] = {0, 1, 2, 3, 6, 7, 8, 9};

PipelineKey pipeline_key(const uint32_t* bp, bool& alpha_target) {
    PipelineKey k;
    const uint32_t blend = bp[0x41], pe = bp[0x43], dst_alpha = bp[0x42];
    alpha_target = (pe & 7) == 1;  // RGBA6_Z24
    const bool color_update = (blend >> 3) & 1;
    const bool alpha_update = ((blend >> 4) & 1) && alpha_target;
    const bool constant_alpha = ((dst_alpha >> 8) & 1) && alpha_update;
    uint8_t src = 1, dst = 0, src_a = 1, dst_a = 0;
    if (blend & 1) {
        k.blend = 1;
        if ((blend >> 11) & 1) {  // subtract: dst - src, factors one
            k.op = k.op_alpha = 2;  // VK_BLEND_OP_REVERSE_SUBTRACT
            src = dst = src_a = dst_a = 1;
            if (constant_alpha) k.op_alpha = 0, src_a = 1, dst_a = 0;
        } else {
            unsigned s = (blend >> 8) & 7, d = (blend >> 5) & 7;
            if (!alpha_target) {  // no destination alpha: it reads as 1
                if (s == 6) s = 1;
                else if (s == 7) s = 0;
                if (d == 6) d = 1;
                else if (d == 7) d = 0;
            }
            src = kSrcFactor[s];
            dst = kDstFactor[d];
            const unsigned sa = s == 2 ? 6 : s == 3 ? 7 : s;  // colour factors become alpha factors
            const unsigned da = d == 2 ? 4 : d == 3 ? 5 : d;
            src_a = kSrcFactor[sa];
            dst_a = kDstFactor[da];
            if (constant_alpha) src_a = 1, dst_a = 0;
        }
    } else if ((blend >> 1) & 1) {
        const unsigned op = (blend >> 12) & 15;
        if (op != 3) k.logic = uint8_t(op + 1);  // anything but copy (the renderer says if it has to approximate)
    }
    k.src = src, k.dst = dst, k.src_alpha = src_a, k.dst_alpha = dst_a;
    k.write_mask = uint8_t((color_update ? 7 : 0) | (alpha_update ? 8 : 0));
    return k;
}

// The alpha test (BP 0xF3: two compares and how they combine) can't fail.
constexpr bool alpha_test_passes(uint32_t test) {
    const uint32_t a = (test >> 16) & 7, b = (test >> 19) & 7;  // 7 always, 0 never
    switch ((test >> 22) & 3) {
        case 0: return a == 7 && b == 7;                         // and
        case 1: return a == 7 || b == 7;                         // or
        case 2: return (a == 7 && b == 0) || (a == 0 && b == 7);  // xor
        default: return (a == 7 && b == 7) || (a == 0 && b == 0);  // xnor
    }
}
static_assert(alpha_test_passes((7u << 16) | (7u << 19)) && alpha_test_passes((1u << 22) | (7u << 16) | (4u << 19)) &&
              !alpha_test_passes((6u << 16) | (7u << 19)) && !alpha_test_passes((1u << 22) | (6u << 16) | (3u << 19)));

// One axis of the scissor and viewport, in EFB pixels: the registers' coordinates less the box offset
// (each holds 342 more than it means, and those cancel).
struct Axis {
    int first = 0, last = 0;         // the scissor's part inside the picture, `last` just outside it
    double corner = 0, length = 0;   // the viewport's lower edge, and how far it reaches from there
};
// `from`, `to`: the scissor's first and last pixels; `centre`, `half`: the viewport's registers.
Axis place_axis(int from, int to, int offset, float centre, float half, int picture) {
    Axis a;
    a.length = 2.0 * std::fabs(double(half));
    const double low = double(centre) - std::fabs(double(half));
    int chosen = offset;
    if (from <= to) {
        // Positions repeat every 1024 pixels (observed), so the box can show in the picture at more
        // than one place, a different offset each. The one drawn is that with most of the viewport in
        // it, then the longest, then the lowest offset: the highest place, so they are tried from there.
        const int size = to - from + 1;
        double most = -1;
        for (int at = (from - offset) & 1023; at + size > 0; at -= 1024) {
            const int first = std::max(at, 0), last = std::min(at + size, picture);
            if (first >= last) continue;
            const double view = low - (from - at);
            const double start = view > first ? view : first, stop = view + a.length < last ? view + a.length : last;
            const double shared = stop > start ? stop - start : 0;
            if (shared < most || (shared == most && last - first <= a.last - a.first)) continue;
            most = shared, a.first = first, a.last = last, chosen = from - at;
        }
    }
    a.corner = low - chosen;
    return a;
}
void viewport_and_scissor(const Registers& r, Draw& d) {
    const uint32_t first = r.bp[0x20], last = r.bp[0x21], box = r.bp[0x59];
    const auto low11 = [](uint32_t v) { return int(v & 0x7FF); };
    const auto xf = [&r](unsigned reg) { return as_float(r.xf[reg]); };
    Axis x = place_axis(low11(first >> 12), low11(last >> 12), 2 * int(box & 0x3FF), xf(0x101D), xf(0x101A), 640);
    Axis y = place_axis(low11(first), low11(last), 2 * int((box >> 10) & 0x3FF), xf(0x101E), xf(0x101B), 528);
    if (x.first == x.last || y.first == y.last) {  // nothing to draw in: the viewport by the offset as it is
        x = place_axis(1, 0, 2 * int(box & 0x3FF), xf(0x101D), xf(0x101A), 640);
        y = place_axis(1, 0, 2 * int((box >> 10) & 0x3FF), xf(0x101E), xf(0x101B), 528);
    }
    const int32_t scissor[4] = {x.first, y.first, x.last - x.first, y.last - y.first};
    std::copy_n(scissor, 4, d.scissor);

    // Depth: the registers in 1/2^24ths. A range Vulkan can't have is the vertex shader's to map
    // (pixel_center), over all of the host's; for a negative one the ends change places (observed).
    const float range = xf(0x101C), far_plane = xf(0x101F);
    constexpr float kFull = 16777215.0f, kUnit = 1.0f / 16777216.0f;
    float at_near = far_plane * kUnit, at_far = (far_plane - range) * kUnit;
    if (!(range >= 0 && range <= far_plane && far_plane <= kFull)) {  // (NaN too)
        at_near = kFull * kUnit, at_far = 0;
        if (range < 0) std::swap(at_near, at_far);
    }
    const float viewport[6] = {float(x.corner), float(y.corner), float(x.length), float(y.length), at_near, at_far};
    std::copy_n(viewport, 6, d.viewport);
}

// ---- textures for a draw

unsigned texture_maps(const Registers& r) {
    if (g_texture_maps_known) return g_texture_maps;
    const uint32_t gen = r.bp[0x00];
    const unsigned stages = ((gen >> 10) & 15) + 1;
    const unsigned ind_stages = std::min((gen >> 16) & 7, 4u);  // each of the four stages occupies six BP bits
    unsigned used = 0;
    for (unsigned s = 0; s < stages; ++s) {
        const uint32_t order = r.bp[0x28 + s / 2] >> ((s & 1) ? 12 : 0);
        if ((order >> 6) & 1) used |= 1u << (order & 7);
    }
    for (unsigned i = 0; i < ind_stages; ++i) used |= 1u << ((r.bp[0x27] >> (6 * i)) & 7);
    g_texture_maps_known = true;
    return g_texture_maps = used;
}

void bind_textures(const Registers& r, Draw& d) {
    for (auto& t : d.textures) t = -1;
    for (Sampler& s : d.samplers) s = Sampler{};
    for (unsigned used = texture_maps(r); used; used &= used - 1) {
        const unsigned m = static_cast<unsigned>(std::countr_zero(used));
        uint32_t w, h;
        d.textures[m] = texture_for(r.bp, m, *g_frame, w, h);
        const uint32_t mode0 = r.bp[(m < 4 ? 0x80 : 0xA0) + m % 4], mode1 = r.bp[(m < 4 ? 0x84 : 0xA4) + m % 4];
        Sampler& s = d.samplers[m];
        s.wrap_s = uint8_t(mode0 & 3);
        s.wrap_t = uint8_t((mode0 >> 2) & 3);
        s.mag_linear = uint8_t((mode0 >> 4) & 1);
        s.mip = uint8_t((mode0 >> 5) & 3);
        s.min_linear = uint8_t((mode0 >> 7) & 1);
        s.lod_bias = int8_t((mode0 >> 9) & 0xFF);
        s.min_lod = uint8_t(mode1 & 0xFF);
        s.max_lod = uint8_t((mode1 >> 8) & 0xFF);
        s.max_aniso = uint8_t(std::min<uint32_t>((mode0 >> 19) & 3, 2));
        if (s.wrap_s == 3) s.wrap_s = 0;
        if (s.wrap_t == 3) s.wrap_t = 0;
    }
}

// ---- the frame queue

// Never destroyed: the GPU thread (detached) may be waiting in submit() at exit,
// where glibc's pthread_cond_destroy would block (see gpu.cpp).
std::mutex& g_queue_lock = *new std::mutex;
qilin::rt::FineCondition& g_queue_cv = *new qilin::rt::FineCondition;  // (its waits are of a millisecond and less)
std::deque<std::unique_ptr<Frame>> g_queue;
bool g_rendering = false;
size_t g_frames_ahead = 2;  // (under g_queue_lock)

}  // namespace

void set_frames_ahead(unsigned frames) {
    bool more = false;
    {
        std::lock_guard l(g_queue_lock);
        more = frames > g_frames_ahead;
        g_frames_ahead = std::max(frames, 1u);
    }
    if (more) g_queue_cv.notify_all();
}
unsigned pictures_waiting() {
    std::lock_guard l(g_queue_lock);
    return unsigned(std::count_if(g_queue.begin(), g_queue.end(), [](const auto& f) { return !f->confirming; }));
}

void set_rendering(bool on) {
    {
        std::lock_guard l(g_queue_lock);
        g_rendering = on;
    }
    if (!on) g_queue_cv.notify_all();  // (a frame waiting for its place in the queue: there will be none)
}

void submit(std::unique_ptr<Frame> frame) {
    frame->ended_ns = now_ns();
    std::unique_lock l(g_queue_lock);
    if (!g_rendering) return;
    // Two frames ahead at most (set_frames_ahead): the CPU waits, as it does on a full FIFO.
    if (g_queue.size() >= g_frames_ahead) {
        static constexpr qilin::rt::flight::Stage kTwoAhead{"the main thread, two frames behind", qilin::rt::flight::Kind::wait};
        const qilin::rt::flight::Scope held(kTwoAhead);
        const uint64_t t0 = now_ns();
        g_queue_cv.wait(l, [] { return g_queue.size() < g_frames_ahead || !g_rendering; });
        g_stats.wait_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    }
    g_queue.push_back(std::move(frame));
    cpu_copies_queued(*g_queue.back());  // (the game's read of them waits from now on: texture.hpp)
    l.unlock();  // (woken before, the other thread would only wait for the lock)
    g_queue_cv.notify_all();
}

static std::vector<std::unique_ptr<Frame>> g_spare_frames;  // drawn, to reuse (under g_queue_lock)

void recycle_frame(std::unique_ptr<Frame> frame) {
    if (!frame) return;
    frame->clear();
    std::lock_guard l(g_queue_lock);
    if (g_spare_frames.size() < 3) g_spare_frames.push_back(std::move(frame));
}

static std::unique_ptr<Frame> spare_frame() {
    std::lock_guard l(g_queue_lock);
    if (g_spare_frames.empty()) return std::make_unique<Frame>();
    auto f = std::move(g_spare_frames.back());
    g_spare_frames.pop_back();
    return f;
}

std::unique_ptr<Frame> next_frame(unsigned timeout_ms) { return next_frame_us(uint64_t{timeout_ms} * 1000); }
std::unique_ptr<Frame> next_frame_us(uint64_t timeout_us, bool (*stop)()) {
    std::unique_lock l(g_queue_lock);
    static constexpr qilin::rt::flight::Stage kNoFrame{"no frame of the game yet", qilin::rt::flight::Kind::idle};
    if (timeout_us) {
        const uint64_t until = now_ns() + timeout_us * 1000;
        if (g_queue.empty()) qilin::rt::flight::begin(kNoFrame);
        g_queue_cv.wait_for(l, std::chrono::microseconds(timeout_us), [stop] { return !g_queue.empty() || (stop && stop()); });
        qilin::rt::flight::woke(until);
    }
    if (g_queue.empty()) return nullptr;
    auto f = std::move(g_queue.front());
    g_queue.pop_front();
    l.unlock();
    g_queue_cv.notify_all();
    cpu_copies_progress();  // (a game's thread waiting for a copy in a later frame waits on)
    return f;
}

void wake_frame_waiter() {
    { std::lock_guard l(g_queue_lock); }  // (a waiter is either before its look at `stop` or waiting: not between)
    g_queue_cv.notify_all();
}

void state_changed() {
    g_dirty = true;
    g_parts = kPartAll;
    cp_changed();
}
void matrix_loaded(uint32_t address, const uint32_t* words, uint32_t tag, const float* view, uint32_t id, uint8_t context, uint32_t view_number) {
    Frame& f = *g_frame;
    // (Under the view of the load before, mostly: known by its number, not by its 48 bytes.)
    if (view && (view_number == 0 || view_number != g_view_number || g_view == kNoView)) {
        // The frame's views, each once: a handful (a camera a player, and whatever 2D is drawn under).
        uint16_t found = kNoView;
        if (g_view != kNoView && std::memcmp(f.views[g_view].m, view, 48) == 0) found = g_view;
        for (size_t i = 0; found == kNoView && i < f.views.size(); ++i)
            if (std::memcmp(f.views[i].m, view, 48) == 0) found = uint16_t(i);
        if (found == kNoView && f.views.size() < 64) {
            found = uint16_t(f.views.size());
            View& v = f.views.emplace_back();
            std::memcpy(v.m, view, 48);
            v.has_projection = false;
        }
        g_view = found, g_view_number = view_number;
    }
    if (address % 12 != 0 || address / 12 >= kMatrixSlots) return;  // a texture matrix, or not a whole slot
    Load& l = f.loads.emplace_back();
    l.tag = tag, l.id = id, l.context = context, l.slot = uint16_t(address / 12), l.view = g_view;
    std::memcpy(l.mv, words, 48);
    g_slot_load[l.slot] = uint32_t(f.loads.size() - 1);
    g_dirty = true, g_parts |= kPartPos, g_pos.add(address, address + 12);  // (the same matrix again is still another load: the state's info changes)
}

void xf_changed(uint32_t address, uint32_t count) {
    const uint32_t end = address + count;
    // [lo, hi) of XF memory: whether some of it was written, and what of it.
    const auto overlaps = [&](uint32_t lo, uint32_t hi) { return address < hi && end > lo; };
    const auto add = [&](Written& w, uint32_t lo, uint32_t hi) { w.add(std::max(address, lo) - lo, std::min(end, hi) - lo); };
    // A partial or untagged write supersedes the old object's load too.
    // Full tagged loads follow this call and install their new provenance.
    if (count && address < kMatrixSlots * 12) {
        const unsigned first = address / 12;
        const unsigned past_last = (std::min(end, kMatrixSlots * 12u) + 11) / 12;
        std::fill(g_slot_load + first, g_slot_load + past_last, kNoLoad);
    }
    uint32_t parts = 0;
    if (overlaps(0x000, 0x100)) parts |= kPartPos, add(g_pos, 0x000, 0x100);
    if (overlaps(0x400, 0x460)) parts |= kPartNormal, add(g_normals, 0x400, 0x460);
    if (overlaps(0x500, 0x600)) parts |= kPartPost, add(g_post, 0x500, 0x600);
    if (overlaps(0x600, 0x680)) parts |= kPartLights;
    if (overlaps(0x1000, 0x1060)) parts |= kPartXfRegs;
    if (parts) g_dirty = true, g_parts |= parts;  // the rest of XF memory isn't in the state
}

// The frame's last packet is a draw of triangles that the next primitive may
// join (record_primitive_timed): its place in the frame's draws, and what the
// vertices of a primitive joining it must be like.
static struct {
    bool valid = false;
    uint32_t draw = 0, has = 0;
    uint8_t small = 0;  // the vertex layout (kLayout...)
} g_join;
// A plan for each vertex attribute table. Updating the shared matrix indices
// refreshes the defaults for a table when it is next used.
struct KeptFormat {
    Format fmt;
    Plan plan;
};
static KeptFormat g_kept[8];
// (A bit a table each: its format and plan, its default matrix indices, its arrays known.)
static unsigned g_format_known = 0, g_matrices_known = 0, g_arrays_known = 0;
void cp_changed() { g_format_known = 0; }
void cp_vat_changed(unsigned vat) { g_format_known &= ~(1u << vat); }
void cp_matrices_changed() { g_matrices_known = 0; }
void cp_arrays_changed() { g_arrays_known = 0; }
static void drop_old_shapes();
static uint64_t g_frame_number = 1;  // of the frame being recorded: kept lists know by it whether it has their vertices
static bool g_capture_next = false;
void mark_captured_frame() { g_capture_next = true; }
static uint32_t g_primitive_serial = 0;
void set_primitive_serial(uint32_t n) { g_primitive_serial = n; }
const char* (*g_bp_source)(uint32_t, char*, size_t) = nullptr;
void* g_decoding_cpu = nullptr;
bool g_dff_use = false;
void (*g_dff_use_hook)(uint32_t, uint32_t) = nullptr;
static void record_copy_timed(const Registers& r, uint32_t command);

void record_copy(const Registers& r, uint32_t command) { record_copy_timed(r, command); }

// MKDD_CHECK_DECODE: the state built from the one before is the same as one built whole. (Out of line: its
// two 5 KB states on record_primitive_timed's stack had every primitive probe the stack.)
QILIN_RECORDER_OUT_OF_LINE static void check_state_built(const Registers& r, const Frame& f, uint32_t parts) {
    State whole, kept;
    build_state(r, whole, kPartAll);
    f.states.resolve(f.states.size() - 1, kept);
    if (std::memcmp(&whole, &kept, sizeof whole) != 0)
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: a state built from the one before differs (parts %X)", parts);
}

// A compact layout when nothing needs the rest: no tangents or binormals in the format, and
// none sent before (emboss texgen reads the last ones), and no texture coordinates past the
// second (TinyVertex: a race's every draw) or the fourth (SmallVertex: the menus' models).
// Decoding can't change the answer: the last tangents only change in a format that has them.
constexpr uint32_t uvs_beyond(unsigned uvs) { return kHasTangent | kHasBinormal | (((1u << (8 - uvs)) - 1) * (kHasUv0 << uvs)); }
constexpr uint32_t kBig = kHasTangent | kHasBinormal | (((1u << (8 - kSmallUvs)) - 1) * (kHasUv0 << kSmallUvs));
static_assert(kBig == (kHasTangent | kHasBinormal | (kHasUv0 << 4) | (kHasUv0 << 5) | (kHasUv0 << 6) | (kHasUv0 << 7)));
QILIN_RECORDER_INLINE uint8_t layout_for(uint32_t what, bool no_nbt) {
    if (g_force_full || !no_nbt || (what & kBig)) return kLayoutFull;
    return (what & uvs_beyond(kTinyUvs)) ? kLayoutSmall : kLayoutTiny;
}
static constexpr float kZero3[3] = {};

// A primitive of a format the plans can't decode, by the general reader into the frame's vertices of
// its layout (`small`): where they begin. (Out of line, with its thread_local: the usual path pays for neither.)
QILIN_RECORDER_OUT_OF_LINE static uint32_t read_general(const Registers& r, const Format& fmt, const uint8_t* data, uint32_t count,
                                                        Frame& f, uint32_t& has, uint8_t& small) {
    thread_local std::vector<Vertex> decoded;
    decoded.resize(count);
    for (uint32_t i = 0; i < count; ++i) data += read_vertex(r, fmt, data, decoded[i], has);
    small = layout_for(has, std::memcmp(g_last_tangent, kZero3, 12) == 0 && std::memcmp(g_last_binormal, kZero3, 12) == 0);
    uint32_t first;
    const auto compact = [&](auto& vertices) {
        first = uint32_t(vertices.size());
        vertices.resize(first + count);
        for (uint32_t i = 0; i < count; ++i) {
            const Vertex& v = decoded[i];
            auto& o = vertices[first + i];
            std::memcpy(o.pos, v.pos, 12);
            std::memcpy(o.normal, v.normal, 12);
            std::memcpy(o.color0, v.color0, 4);
            std::memcpy(o.color1, v.color1, 4);
            std::memcpy(o.uv, v.uv, sizeof o.uv);
            std::memcpy(o.matrices, v.matrices, 12);
        }
    };
    if (small == kLayoutTiny) {
        compact(f.tiny);
        first += f.kept_tiny;
    } else if (small == kLayoutSmall) {
        compact(f.small);
        first += f.kept_small;
    } else {
        first = uint32_t(f.vertices.size());
        f.vertices.append(decoded.data(), count);
    }
    return first;
}

// A primitive's vertices decoded onto the end of `vertices`: where they start.
template <class Vec>
QILIN_RECORDER_INLINE uint32_t decode_into(Vec& vertices, const Registers& r, const Format& f, const Plan& pl, const uint8_t*& data,
                                           uint32_t count) {
    const uint32_t first = uint32_t(vertices.size());
    vertices.resize(first + count);
    data += decode_checked(r, f, pl, data, count, vertices.data() + first);
    return first;
}

// The indices that draw vertices [base, base + n) of triangle type `kind` as a list (0, 1 quads,
// 2 triangles, 3 a strip, 4 a fan): how many, and written at o.
QILIN_RECORDER_INLINE size_t triangle_indices(unsigned kind, uint32_t n) {
    switch (kind) {
        case 0: case 1: return size_t(n / 4) * 6;
        case 2: return size_t(n / 3) * 3;
        default: return n < 3 ? 0 : size_t(n - 2) * 3;
    }
}
QILIN_RECORDER_INLINE void write_triangles(uint32_t* o, unsigned kind, uint32_t base, uint32_t n) {
    switch (kind) {
        case 0: case 1: {  // quads (and the second quad kind)
            for (uint32_t i = 0; i + 3 < n; i += 4, o += 6) {
                const uint32_t v = base + i;
                o[0] = v, o[1] = v + 1, o[2] = v + 2, o[3] = v, o[4] = v + 2, o[5] = v + 3;
            }
            break;
        }
        case 2: {  // triangles
            for (uint32_t i = 0; i < n / 3 * 3; ++i) o[i] = base + i;
            break;
        }
        case 3: {  // strip: every other triangle's base two vertices swapped, so all wind alike
            for (uint32_t i = 0; i + 2 < n; ++i, o += 3) {
                const uint32_t v = base + i;
                if (i & 1) o[0] = v + 1, o[1] = v, o[2] = v + 2;
                else o[0] = v, o[1] = v + 1, o[2] = v + 2;
            }
            break;
        }
        default: {  // fan
            for (uint32_t i = 1; i + 1 < n; ++i, o += 3) o[0] = base, o[1] = base + i, o[2] = base + i + 1;
            break;
        }
    }
}
// The same, added to the frame's.
static void add_triangles(PodBuffer<uint32_t>& ix, unsigned kind, uint32_t base, uint32_t n) {
    write_triangles(ix.grow(triangle_indices(kind, n)), kind, base, n);
}

// The format and plan of vertex format `vat` as the CP's registers have them now. `to_decode` false: without
// the arrays and default matrices, which change with nearly every model and which only decoding reads.
QILIN_RECORDER_INLINE static const KeptFormat& kept_format(const Registers& r, unsigned vat, bool to_decode = true) {
    const unsigned bit = 1u << vat;
    auto& cached_layout = g_kept[vat];
    if (!(g_format_known & bit)) {
        cached_layout.fmt = format_of(r, vat);
        cached_layout.plan = plan_of(r, cached_layout.fmt);
        g_format_known |= bit;
        g_matrices_known |= bit;
        g_arrays_known |= bit;
    } else if (to_decode) {
        // Only the arrays' bases or strides changed (a model's own arrays in the same format, the
        // common case): the plan holds, the arrays and the choice of decoder are worked out again.
        if (!(g_arrays_known & bit)) {
            resolve_arrays(r, cached_layout.fmt);
            pick_fused(cached_layout.plan, cached_layout.fmt);
            g_arrays_known |= bit;
        }
        if (!(g_matrices_known & bit)) {
            set_default_matrices(cached_layout.plan, r);
            g_matrices_known |= bit;
        }
    }
    return cached_layout;
}

QILIN_RECORDER_OUT_OF_LINE static void new_draw(const Registers& r, Frame& f, unsigned type, uint32_t first, uint32_t count, uint32_t has,
                                                uint8_t small);
static void begin_draw(const Registers& r, Frame& f, unsigned type, uint8_t direct, uint32_t first_index, uint32_t index_count, uint32_t has,
                       uint8_t small);
// Whether a primitive or kept list of these vertices joins the draw before it (record_primitive_timed).
QILIN_RECORDER_INLINE static bool joins(const Frame& f, unsigned type, uint32_t has, uint8_t small) {
    return g_join_on && type <= 4 && !g_dirty && g_join.valid && g_join.has == has && g_join.small == small && !g_dff_use &&
           !f.packets.empty() && f.packets.back().kind == Packet::kDraw && f.packets.back().index == g_join.draw;
}
// Room for `added` more indices at the end of draw `d` (the last), its own made an indexed list at the
// end of the frame's indices first where they aren't one: drawn as they come (direct), or a kept
// list's, which other draws name too and other indices follow.
static uint32_t next_index(const Frame& f) { return f.kept_indices + uint32_t(f.indices.size()); }
QILIN_RECORDER_INLINE static uint32_t* extend_draw(Frame& f, Draw& d, size_t added) {
    auto& ix = f.indices;
    if (d.direct) [[unlikely]] {
        const uint32_t v0 = d.first_index, n = d.index_count;
        const unsigned kind = d.direct == 2 ? 3 : 2;
        const size_t own = triangle_indices(kind, n);
        d.first_index = next_index(f);
        uint32_t* o = ix.grow(own + added);
        write_triangles(o, kind, v0, n);
        d.direct = 0;
        d.index_count = uint32_t(own + added);
        return o + own;
    }
    if (d.first_index + d.index_count != next_index(f)) [[unlikely]] {
        const uint32_t from = d.first_index, n = d.index_count;
        d.first_index = next_index(f);
        uint32_t* o = ix.grow(n + added);
        std::memcpy(o, from < f.kept_indices ? kept_geometry().indices() + from : ix.data() + (from - f.kept_indices), size_t(n) * 4);
        d.index_count = uint32_t(n + added);
        return o + n;
    }
    d.index_count += uint32_t(added);
    return ix.grow(added);
}

// (Forced inline into record_primitive: the two calls a primitive, and their frames, cost more than a short strip's decode.)
QILIN_RECORDER_INLINE static void record_primitive_timed(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count) {
    if (count == 0) return;
    Frame& f = *g_frame;
    const auto& cached_layout = kept_format(r, opcode & 7);
    const Format& fmt = cached_layout.fmt;
    uint32_t has = 0;
    const Plan& plan = cached_layout.plan;
    if (g_dff_use) [[unlikely]]
        std::fill(std::begin(g_use_lo), std::end(g_use_lo), ~0u), std::fill(std::begin(g_use_hi), std::end(g_use_hi), 0u);
    const auto zero_bytes = [](const float* v) {  // (all 12 bytes: -0 isn't zero here)
        uint32_t w[3];
        std::memcpy(w, v, 12);
        return (w[0] | w[1] | w[2]) == 0;
    };
    const bool no_last_nbt = zero_bytes(g_last_tangent) && zero_bytes(g_last_binormal);
    uint8_t small;
    uint32_t first;
    if (plan.usable) {  // straight into the frame's vertices
        has = plan.has;
        small = layout_for(has, no_last_nbt);
        if (small == kLayoutTiny) first = f.kept_tiny + decode_into(f.tiny, r, fmt, plan, data, count);
        else if (small == kLayoutSmall) first = f.kept_small + decode_into(f.small, r, fmt, plan, data, count);
        else first = decode_into(f.vertices, r, fmt, plan, data, count);
    } else {  // the general reader (rare formats), then the layout
        first = read_general(r, fmt, data, count, f, has, small);
    }
    if (g_dff_use) [[unlikely]]
        for (unsigned a = 0; a < 16; ++a)
            if (g_use_lo[a] < g_use_hi[a]) dff_use_memory(r.cp[0xA0 + a] + g_use_lo[a], g_use_hi[a] - g_use_lo[a]);
    const unsigned type = (opcode >> 3) & 7;
    // A primitive drawn with exactly the state of the draw before it joins that
    // draw: no register the state reads was written in between (g_dirty), no
    // copy came between, and its vertices are of the same kind. This game's
    // models are strips of five vertices on average, 5,000 primitives a course,
    // and a draw each cost more to record and to draw than their triangles.
    // The joined draw is an indexed triangle list, in the primitives' order.
    // (Not while MKDD_DFF captures, which numbers draws by primitive;
    // MKDD_JOIN=0 gives every primitive its own draw.)
    if (joins(f, type, has, small)) {
        write_triangles(extend_draw(f, f.draws[g_join.draw], triangle_indices(type, count)), type, first, count);
        return;
    }
    new_draw(r, f, type, first, count, has, small);
}

// ---- kept lists (recorder.hpp)
struct ListShapes {
    // What the vertices depend on besides the list's bytes and the arrays'.
    struct Inputs {
        uint32_t vcd_lo, vcd_hi, vat[3], indices[2];
        uint32_t layout;
        uint32_t base[12], stride[12];  // of the arrays its indices name; 0 for the rest
        bool operator==(const Inputs& o) const { return same_bytes(this, &o, sizeof *this); }  // (in line; words alone: no gaps)
    };
    struct Span {
        uint32_t physical, bytes, at;  // read from memory, and where in `arrays` as it was
        uint64_t stamp;                // the memory's, while it has held those bytes (memory_watch.hpp)
    };
    struct Shape {
        Inputs in{};
        uint32_t has = 0, vertices = 0, primitives = 0;
        uint32_t stored = 0;  // vertices in `data` or the kept geometry: `vertices`, or fewer once welded (weld_shape)
        uint8_t type = 3, direct = 0;  // the first primitive's; Draw::direct when it is the only one
        bool own_normals = false;
        float normal[3] = {};      // the normal its vertices were given (none of their own), or the last of their own
        std::vector<Span> spans;
        PodBuffer<uint8_t> arrays;
        PodBuffer<uint8_t> data;       // the vertices, in the layout's bytes
        PodBuffer<uint32_t> triangles;  // indices from the first vertex on
        // Where the frame being recorded has them.
        uint64_t frame = 0, checked = 0;
        uint64_t quiet = 0;  // memory_openings() when every span's stamp held: the same still, none was written to
        struct Place {
            uint32_t first = kNoLoad, first_index = kNoLoad;  // kNoLoad: not there
        } own;  // among the frame's own
        float placed_normal[3] = {};
        // Where all frames have them, once a few have drawn it unchanged (kept_geometry.hpp; `data` is then empty).
        Place kept;
        // The same with another normal, where the vertices have none of their own: a race's largest list is drawn after
        // another than the one it was first kept after, and all its vertices were copied each frame.
        struct Twin {
            float normal[3];
            uint8_t frames = 0;  // drawn so
            uint64_t used = 0;
            Place kept;  // after a few
        };
        static constexpr size_t kTwins = 4;
        std::vector<Twin> twins;
        uint8_t unchanged = 0;  // frames in which its arrays were looked at and had not changed
        uint64_t used = 0;
        uint8_t failed = 0;       // times running the arrays had changed
        uint32_t pass_over = 0;   // calls to leave alone before it is kept again
        size_t bytes() const { return arrays.capacity() + data.capacity() + 4 * triangles.capacity(); }
    };
    // One for each way it is drawn: a race calls one list with five sets of arrays a frame, and eight karts could
    // share one. (With room for four, such a list was read and kept anew at every call.)
    static constexpr size_t kMost = 12;
    std::vector<std::unique_ptr<Shape>> shapes;
    size_t next = 0;  // the one after the last found: calls mostly come in the same order again
    Shape* find(const Inputs& in) {
        const size_t n = shapes.size();
        for (size_t k = 0, i = next < n ? next : 0; k < n; ++k, i = i + 1 < n ? i + 1 : 0)
            if (shapes[i]->in == in) return next = i + 1, shapes[i].get();
        return nullptr;
    }
    // A list whose arrays the game writes anew for every frame (a model it bends itself: eight of them share one list,
    // from two buffers in turn each): its vertices can't be kept, but what the list says of them can. Its different
    // corners once each, as commands to decode, and its triangles between them. (It was taken for a new list at each
    // call, read through and kept, for nothing.)
    struct Mesh {
        Shape shape;            // `data`: the corners' commands
        uint32_t least[12] = {}, most[12] = {};  // the lowest and highest index into each array
        uint32_t last = 0;      // which of the corners the list ends with (its normal is the last sent)
        // Where the frame being recorded has it, by the arrays' places: a frame draws each such model more than once.
        struct Drawn {
            uint32_t base[12];
            uint64_t batch;
            float given[3], normal[3];  // the last normal before it, and after
            Shape::Place place;
            PodBuffer<uint8_t> arrays;  // as they were read
        };
        static constexpr size_t kMostDrawn = 16;
        std::vector<Drawn> drawn;
        size_t in_frame = 0;  // of them, this frame's
        uint64_t frame = 0;
    };
    struct Moving {
        Inputs in{};          // but for the arrays' places
        uint32_t misses = 0;  // times its vertices had to be made again, less the times they hadn't
        uint32_t left = 0;    // calls to draw it so, before it is seen whether its arrays still change
        Mesh whole, plain;    // plain: for a draw that doesn't read the normals, corners that differ in nothing else are one
    };
    static constexpr uint32_t kMovingAfter = 16, kMovingFor = 240;
    static constexpr size_t kMostMoving = 4;
    std::vector<std::unique_ptr<Moving>> moving;
    Moving* find_moving(const Inputs& in) const {
        if (moving.empty()) return nullptr;
        Inputs any = in;
        std::fill(std::begin(any.base), std::end(any.base), 0u);
        for (const auto& m : moving)
            if (m->in == any) return m.get();
        return nullptr;
    }
    // Its vertices were made again: the list, if that is what mostly happens to it.
    Moving* missed(const Inputs& in) {
        Moving* m = find_moving(in);
        if (!m) {
            if (moving.size() >= kMostMoving) return nullptr;
            m = moving.emplace_back(new Moving).get();
            m->in = in;
            std::fill(std::begin(m->in.base), std::end(m->in.base), 0u);
        }
        return ++m->misses >= kMovingAfter ? m : nullptr;
    }
    void found(const Inputs& in) {
        if (Moving* const m = find_moving(in); m && m->misses && --m->misses == 0 && !m->whole.shape.vertices)
            std::erase_if(moving, [m](const auto& a) { return a.get() == m; });
    }
    ListShapes() { all().push_back(this); }
    ~ListShapes() {
        for (const auto& s : shapes) drop(*s);
        for (const auto& m : moving) drop(m->whole.shape), drop(m->plain.shape);
        auto& a = all();
        a.erase(std::find(a.begin(), a.end(), this));
    }
    ListShapes(const ListShapes&) = delete;
    ListShapes& operator=(const ListShapes&) = delete;
    static std::vector<ListShapes*>& all() {
        static auto& a = *new std::vector<ListShapes*>;
        return a;
    }
    static size_t& held() {
        static size_t bytes = 0;
        return bytes;
    }
    static KeptGeometry::Row row(const Shape& s) { return (s.in.layout & 0xFF) == kLayoutTiny ? KeptGeometry::kTiny : KeptGeometry::kSmall; }
    static void drop(Shape& s) {
        held() -= s.bytes();
        give_back(s, s.kept, s.used);
        for (const Shape::Twin& t : s.twins) give_back(s, t.kept, t.used);
        s = Shape{};
    }
    static void give_back(const Shape& s, const Shape::Place& place, uint64_t used) {
        if (place.first != kNoLoad) kept_geometry().release(row(s), place.first, s.stored, used);
        if (place.first_index != kNoLoad) kept_geometry().release(KeptGeometry::kIndices, place.first_index, uint32_t(s.triangles.size()), used);
    }
};
void ListShapesDelete::operator()(ListShapes* s) const { delete s; }

static uint64_t g_batch = 1;
void new_command_batch() { ++g_batch; }

static constexpr size_t kMostKept = size_t{48} << 20;  // of kept lists' vertices, indices and arrays
// Past kMostKept: those not drawn for the longest go, until a quarter is free (never one of the last two frames').
QILIN_RECORDER_OUT_OF_LINE static void bound_kept_lists() {
    std::vector<ListShapes::Shape*> old;
    for (ListShapes* l : ListShapes::all())
        for (const auto& s : l->shapes)
            if (s->vertices && s->used + 2 < g_frame_number) old.push_back(s.get());
    std::sort(old.begin(), old.end(), [](const auto* a, const auto* b) { return a->used < b->used; });
    for (ListShapes::Shape* s : old) {
        if (ListShapes::held() <= kMostKept / 4 * 3) break;
        ListShapes::drop(*s);
    }
}

// The kept geometry's room is used up: what no frame of the last ten seconds drew goes.
static void drop_old_shapes() {
    for (ListShapes* l : ListShapes::all())
        for (const auto& s : l->shapes)
            if (s->vertices && s->used + 600 < g_frame_number) ListShapes::drop(*s);
}

// Whether a draw made now reads its vertices' normals where the format has none. Only gx.vert's lights do, and of
// those only one that shines (light_channels, shine): in a channel that is worked out (the second is for a draw of
// two colours, or with a texture coordinate made from a colour), lit, by a light it names, by the angle to the
// normal (a diffuse function, or the attenuation that isn't a spot's).
// (The control bits alone said yes for a course's largest lists, whose second channel is lit but not asked for: all
// their vertices were copied again in every frame that drew something else before them.)
static bool normals_read(const Registers& r) {
    const auto shines = [](uint32_t control) {
        return (control & 0x2) != 0 && (control & 0x783C) != 0 && ((control & 0x180) != 0 || (control & 0x600) == 0x200);
    };
    const bool first = shines(r.xf[0x100E]) || shines(r.xf[0x1010]), second = shines(r.xf[0x100F]) || shines(r.xf[0x1011]);
    if (!first && !second) return false;
    const uint32_t colours = r.xf[0x1009] & 3;
    if (colours > 1 || (colours == 1 && first)) return true;
    for (unsigned i = 0; i < 8; ++i)
        if ((r.xf[0x1040 + i] & 0x60) == 0x20) return true;  // (made from a colour: both channels are worked out)
    return false;
}

// Whether a draw made now reads the normals its vertices have: for the lights, or as a texture coordinate's source
// (gx.vert's texgen_input).
static bool own_normals_read(const Registers& r) {
    for (uint32_t i = 0, n = std::min(r.xf[0x103F] & 15, 8u); i < n; ++i)
        if ((r.xf[0x1040 + i] >> 7 & 31) == 1) return true;
    return normals_read(r);
}

static ListShapes::Inputs list_inputs(const Registers& r, const Format& fmt, const Plan& plan, unsigned vat, uint8_t layout) {
    ListShapes::Inputs in{};
    in.vcd_lo = fmt.vcd_lo, in.vcd_hi = fmt.vcd_hi, in.vat[0] = fmt.a, in.vat[1] = fmt.b, in.vat[2] = fmt.c;
    in.indices[0] = r.cp[0x30], in.indices[1] = r.cp[0x40];
    in.layout = layout | vat << 8;
    for (unsigned i = 0; i < plan.count; ++i) {
        const Step& st = plan.steps[i];
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx || st.how < 2) continue;
        const unsigned a = st.kind == Step::kPos ? 0u : st.kind == Step::kNormal ? 1u : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
        in.base[a] = r.cp[0xA0 + a], in.stride[a] = r.cp[0xB0 + a];
    }
    return in;
}

// The last normals sent are all zero but the normal itself (what the compact layouts need: layout_for).
static bool no_last_tangents() {
    return std::memcmp(g_last_tangent, kZero3, 12) == 0 && std::memcmp(g_last_binormal, kZero3, 12) == 0;
}

template <class V>
static void patch_normals(V* v, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) std::memcpy(v[i].normal, g_last_normal, 12);
}
// The shape's vertices as they were kept.
static const uint8_t* shape_data(const ListShapes::Shape& s) {
    return s.kept.first != kNoLoad ? kept_geometry().at(ListShapes::row(s), s.kept.first) : s.data.data();
}
template <class Vec>
static uint32_t place_vertices(Vec& to, const ListShapes::Shape& s, bool patch) {
    const uint32_t first = uint32_t(to.size());
    auto* v = to.grow(s.stored);
    std::memcpy(v, shape_data(s), size_t(s.stored) * sizeof *v);
    if (patch) patch_normals(v, s.stored);
    return first;
}
// Indices of a kept list moved to where its vertices are in the frame.
static void write_moved(uint32_t* o, const PodBuffer<uint32_t>& triangles, uint32_t first) {
    const uint32_t* const t = triangles.data();
    for (size_t i = 0, n = triangles.size(); i < n; ++i) o[i] = t[i] + first;
}
// The shape's vertices that are the same byte for byte made one, numbered as its triangles first name
// them, and those no triangle has left out. The game's models are strips of five vertices, each strip
// beginning again with corners of the last: as they come the GPU transforms every corner anew, and a
// tiled GPU writes it out and bins it again too. (Once a shape, when it is given its lasting place.)
static void weld_shape(ListShapes::Shape& s) {
    if (s.direct || s.stored != s.vertices) return;
    const size_t each = KeptGeometry::kBytes[ListShapes::row(s)], n = s.triangles.size();
    PodBuffer<uint32_t> table, number;  // 1 + the new number of the vertex in this place (its hash's); an old vertex's new number + 1
    const size_t places = std::bit_ceil(size_t(s.vertices) * 2);
    std::fill_n(table.grow(places), places, 0u);
    std::fill_n(number.grow(s.vertices), s.vertices, 0u);
    PodBuffer<uint8_t> data;
    data.resize(s.data.size());
    uint32_t stored = 0;
    const auto welded = [&](uint32_t old) {
        const uint8_t* const v = s.data.data() + old * each;
        uint64_t h = 0;
        for (size_t at = 0; at < each; at += 4) {  // (both layouts are whole words)
            uint32_t w;
            std::memcpy(&w, v + at, 4);
            h = (h ^ w) * 0x9E3779B97F4A7C15u, h ^= h >> 32;
        }
        for (size_t p = size_t(h) & (places - 1);; p = (p + 1) & (places - 1)) {
            if (!table[p]) {
                std::memcpy(data.data() + stored * each, v, each);
                return table[p] = ++stored;
            }
            if (std::memcmp(data.data() + (table[p] - 1) * each, v, each) == 0) return table[p];
        }
    };
    for (size_t i = 0; i < n; ++i) {
        uint32_t& to = number[s.triangles[i]];
        if (!to) to = welded(s.triangles[i]);
        s.triangles[i] = to - 1;
    }
    data.resize(stored * each);
    ListShapes::held() -= s.bytes();
    s.data = std::move(data), s.stored = stored;
    ListShapes::held() += s.bytes();
}

// A place among the vertices kept for all frames, and its indices written there; none if there is no room yet.
// (A course's 30,000 vertices are all due in the same frame: some of them each frame, the rest are asked for again
// when next drawn unchanged.)
static ListShapes::Shape::Place place_for_all_frames(const ListShapes::Shape& s) {
    KeptGeometry& all = kept_geometry();
    ListShapes::Shape::Place place;
    const uint32_t first = all.place(ListShapes::row(s), s.stored);
    if (first == KeptGeometry::kNone) return place;
    if (!s.direct) {
        const uint32_t n = uint32_t(s.triangles.size()), at = all.place(KeptGeometry::kIndices, n);
        if (at == KeptGeometry::kNone) return all.release(ListShapes::row(s), first, s.stored, 0), place;
        PodBuffer<uint32_t> moved;
        write_moved(moved.grow(n), s.triangles, first);
        all.write(KeptGeometry::kIndices, at, moved.data(), n);
        place.first_index = at;
    }
    place.first = first;
    return place;
}
static bool may_place(uint32_t vertices) {
    static uint64_t frame = 0;
    static uint32_t placed = 0;
    if (frame != g_frame_number) frame = g_frame_number, placed = 0;
    if (placed >= 6000) return false;
    placed += vertices;
    return true;
}
// The shape given a place there, if there is one.
static void keep_for_all_frames(ListShapes::Shape& s) {
    if (!may_place(s.vertices)) return;
    weld_shape(s);
    s.kept = place_for_all_frames(s);
    if (s.kept.first == kNoLoad) return;
    kept_geometry().write(ListShapes::row(s), s.kept.first, s.data.data(), s.stored);
    ListShapes::held() -= s.bytes();
    s.data = {};
    ListShapes::held() += s.bytes();
}
// The kept shape with the last normal sent in place of the one it was kept with: its place, once a few frames have
// drawn it so (none before that).
static ListShapes::Shape::Place* twin_of(ListShapes::Shape& s) {
    using Twin = ListShapes::Shape::Twin;
    auto t = std::find_if(s.twins.begin(), s.twins.end(), [](const Twin& a) { return std::memcmp(a.normal, g_last_normal, 12) == 0; });
    if (t == s.twins.end()) {
        if (s.twins.size() < ListShapes::Shape::kTwins) t = s.twins.emplace(t);
        else {  // (one of those a frame has not drawn for a while)
            t = std::min_element(s.twins.begin(), s.twins.end(), [](const Twin& a, const Twin& b) { return a.used < b.used; });
            if (t->used + 2 >= g_frame_number) return nullptr;
            ListShapes::give_back(s, t->kept, t->used);
        }
        *t = {};
        std::memcpy(t->normal, g_last_normal, 12);
    }
    if (t->used != g_frame_number) {
        t->used = g_frame_number;
        if (t->kept.first == kNoLoad && ++t->frames >= 4) {
            t->frames = 0;
            if (may_place(s.stored)) t->kept = place_for_all_frames(s);
            if (t->kept.first != kNoLoad) {
                const KeptGeometry::Row row = ListShapes::row(s);
                PodBuffer<uint8_t> data;
                std::memcpy(data.grow(s.stored * KeptGeometry::kBytes[row]), shape_data(s), s.stored * KeptGeometry::kBytes[row]);
                if (row == KeptGeometry::kTiny) patch_normals(reinterpret_cast<TinyVertex*>(data.data()), s.stored);
                else patch_normals(reinterpret_cast<SmallVertex*>(data.data()), s.stored);
                kept_geometry().write(row, t->kept.first, data.data(), s.stored);
            }
        }
    }
    return t->kept.first != kNoLoad ? &t->kept : nullptr;
}

// The kept list, its vertices at `place`, drawn: with the draw before it or as one of its own.
static void draw_shape(const Registers& r, Frame& f, ListShapes::Shape& s, ListShapes::Shape::Place& place, uint8_t small, uint32_t serial) {
    g_primitive_serial = serial;
    s.used = g_frame_number;
    if (joins(f, s.type, s.has, small)) {
        write_moved(extend_draw(f, f.draws[g_join.draw], s.triangles.size()), s.triangles, place.first);
    } else if (s.direct) {
        begin_draw(r, f, s.type, s.direct, place.first, s.vertices, s.has, small);
    } else {
        if (place.first_index == kNoLoad) {
            place.first_index = next_index(f);
            write_moved(f.indices.grow(s.triangles.size()), s.triangles, place.first);
        }
        begin_draw(r, f, s.type, 0, place.first_index, uint32_t(s.triangles.size()), s.has, small);
    }
    if (s.own_normals) std::memcpy(g_last_normal, s.normal, 12);
}

// MKDD_CHECK_DECODE: the frame's copy of a kept list against the per-vertex reader.
template <class V>
QILIN_RECORDER_OUT_OF_LINE static void check_shape(const Registers& r, const KeptFormat& k, const ListShapes::Shape& s, const V* placed,
                                                   const uint8_t* bytes, size_t size, unsigned vertex_size, bool normals, bool plain = false) {
    float last[3];
    std::memcpy(last, g_last_normal, 12);
    uint32_t at = 0;
    PodBuffer<uint32_t> triangles;
    std::vector<V> read;
    for (size_t used = 0; used < size;) {
        if (bytes[used] == 0) {
            ++used;
            continue;
        }
        const unsigned type = (bytes[used] >> 3) & 7;
        const uint32_t count = uint32_t{bytes[used + 1]} << 8 | bytes[used + 2];
        used += 3;
        add_triangles(triangles, type, at, count);
        for (uint32_t i = 0; i < count; ++i, ++at, used += vertex_size) {
            V v;
            decode_vertex(r, k.fmt, k.plan, bytes + used, v);
            if (!normals) std::memcpy(v.normal, placed[0].normal, 12);  // (all were given the one)
            read.push_back(v);
        }
    }
    // Corner by corner: the kept ones may be fewer and in another order (weld_shape).
    if (at != s.vertices || triangles.size() != s.triangles.size()) rt::fatal(nullptr, "MKDD_CHECK_DECODE: a kept display list's triangles differ");
    const auto check = [&](uint32_t i, uint32_t kept) {
        if (plain && kept < s.stored) std::memcpy(read[i].normal, placed[kept].normal, 12);  // (not read)
        if (kept >= s.stored || std::memcmp(&read[i], placed + kept, sizeof(V)) != 0)
            rt::fatal(nullptr, "MKDD_CHECK_DECODE: vertex %u of a kept display list differs", i);
    };
    for (size_t i = 0; i < triangles.size(); ++i) check(triangles[i], s.triangles[i]);
    if (s.stored == s.vertices)
        for (uint32_t i = 0; i < at; ++i) check(i, i);
    std::memcpy(g_last_normal, last, 12);
}

// ... and bytes nothing is said to have written to against those kept.
QILIN_RECORDER_OUT_OF_LINE static void check_unwritten(const uint8_t* live, const uint8_t* kept, uint32_t at, uint32_t size, uint64_t stamp) {
    if (std::memcmp(live, kept, size) != 0 && memory_same(at, size, stamp))
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: memory at %08X changed without its write being seen", at);
}

// The array an attribute's index is into, and the bytes there of one vertex's.
static unsigned step_array(const Step& st) {
    return st.kind == Step::kPos ? 0u : st.kind == Step::kNormal ? 1u : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
}
static unsigned step_bytes(const Step& st) {
    return st.kind == Step::kPos ? st.cs * st.n : st.kind == Step::kNormal ? st.cs * 3u * st.n : st.kind == Step::kColor ? st.cs : st.cs * st.n;
}
static bool step_indexed(const Step& st) { return st.kind != Step::kPosMtx && st.kind != Step::kTexMtx && st.how >= 2; }

// What a list whose arrays always change (ListShapes::Mesh) has whatever they hold, from its bytes, which are whole
// primitives of triangles (draw_and_keep_list). `plain`: corners that differ in the normal alone are one.
static void make_mesh(ListShapes::Mesh& m, const ListShapes::Inputs& in, const Plan& plan, const uint8_t* bytes, size_t size, unsigned vertex_size,
                      uint32_t vertices, uint32_t primitives, unsigned first_type, const uint32_t (&least)[12], const uint32_t (&most)[12], bool plain) {
    ListShapes::Shape& s = m.shape;
    s.in = in, s.has = plan.has, s.vertices = vertices, s.primitives = primitives, s.type = uint8_t(first_type);
    s.own_normals = (plan.has & kHasNormal) != 0;
    std::copy(std::begin(least), std::end(least), m.least), std::copy(std::begin(most), std::end(most), m.most);
    unsigned normal_at = 0, normal_bytes = 0;  // in a vertex's commands
    for (unsigned i = 0, off = 0; plain && i < plan.count; ++i) {
        const Step& st = plan.steps[i];
        const unsigned n = st.kind == Step::kPosMtx || st.kind == Step::kTexMtx ? 1 : st.how == 1 ? step_bytes(st) : st.how == 2 ? 1 : 2;
        if (st.kind == Step::kNormal) normal_at = off, normal_bytes = n;
        off += n;
    }
    PodBuffer<uint32_t> table, number;  // 1 + the corner in this place (its hash's); a vertex's corner
    const size_t places = std::bit_ceil(size_t(vertices) * 2);
    std::fill_n(table.grow(places), places, 0u);
    uint32_t* const numbers = number.grow(vertices);
    uint8_t* const corners = s.data.grow(size_t(vertices) * vertex_size);
    const auto corner = [&](uint32_t i) { return corners + size_t(i) * vertex_size; };
    const unsigned behind = normal_at + normal_bytes;
    const auto alike = [&](const uint8_t* a, const uint8_t* b) {
        return std::memcmp(a, b, normal_at) == 0 && std::memcmp(a + behind, b + behind, vertex_size - behind) == 0;
    };
    uint32_t at = 0, stored = 0;
    const uint8_t* final_vertex = nullptr;
    for (size_t used = 0; used < size;) {
        if (bytes[used] == 0) {
            ++used;
            continue;
        }
        const uint32_t count = uint32_t{bytes[used + 1]} << 8 | bytes[used + 2];
        add_triangles(s.triangles, (bytes[used] >> 3) & 7, at, count);
        used += 3;
        for (uint32_t i = 0; i < count; ++i, used += vertex_size) {
            const uint8_t* const v = final_vertex = bytes + used;
            uint64_t h = 0;
            for (unsigned k = 0; k < vertex_size; ++k)
                if (k < normal_at || k >= behind) h = (h ^ v[k]) * 0x9E3779B97F4A7C15u, h ^= h >> 32;
            size_t p = size_t(h) & (places - 1);
            while (table[p] && !alike(corner(table[p] - 1), v)) p = (p + 1) & (places - 1);
            if (!table[p]) std::memcpy(corner(stored), v, vertex_size), table[p] = ++stored;
            numbers[at++] = table[p] - 1;
        }
    }
    for (size_t i = 0; i < s.triangles.size(); ++i) s.triangles[i] = numbers[s.triangles[i]];
    m.last = numbers[vertices - 1];
    std::memcpy(corner(m.last), final_vertex, vertex_size);  // (with the normal the list ends with)
    s.stored = stored;
    s.data.resize(size_t(stored) * vertex_size);
    ListShapes::held() += s.bytes();
}

static const uint8_t* g_check_bytes = nullptr;  // MKDD_CHECK_DECODE: the list's own (check_kept_list)
static size_t g_check_size = 0;
static unsigned g_check_vertex = 0;
void check_kept_list(const uint8_t* bytes, size_t size, unsigned vertex_size) { g_check_bytes = bytes, g_check_size = size, g_check_vertex = vertex_size; }

// The list with what its arrays hold now; false (nothing done) if they don't reach as far as it reads.
static bool draw_moving(const Registers& r, ListShapes::Mesh& m, unsigned format, uint8_t small, uint32_t serial, ListTotals& totals, bool plain) {
    const KeptFormat& k = kept_format(r, format);
    Frame& f = *g_frame;
    ListShapes::Shape& s = m.shape;
    struct {
        const uint8_t* at;
        size_t bytes;
    } reads[12];
    unsigned arrays = 0;
    size_t total = 0;
    uint32_t base[12] = {};
    for (unsigned i = 0; i < k.plan.count; ++i) {
        const Step& st = k.plan.steps[i];
        if (!step_indexed(st)) continue;
        const unsigned a = step_array(st);
        const auto& from = k.fmt.arrays[a];
        if (!from.any || m.most[a] > from.last || arrays == std::size(reads)) return false;
        base[a] = r.cp[0xA0 + a];
        const size_t bytes = size_t(m.most[a] - m.least[a]) * from.stride + step_bytes(st);
        reads[arrays++] = {rt::guest_ptr(0x80000000u | ((base[a] & 0x03FFFFFFu) + m.least[a] * from.stride)), bytes};
        total += bytes;
    }
    if (m.frame != g_frame_number) m.frame = g_frame_number, m.in_frame = 0;
    ListShapes::Mesh::Drawn* d = nullptr;
    const bool given_shows = !s.own_normals && !plain;  // (its vertices have the last normal sent)
    for (size_t i = m.in_frame; i-- > 0 && !d;)
        if (std::memcmp(m.drawn[i].base, base, sizeof base) == 0 && (!given_shows || std::memcmp(m.drawn[i].given, g_last_normal, 12) == 0)) d = &m.drawn[i];
    if (d && d->batch != g_batch) {  // (written to since? Seldom: its other passes come right after)
        const uint8_t* had = d->arrays.data();
        for (unsigned i = 0; i < arrays && d; had += reads[i++].bytes)
            if (!same_bytes(reads[i].at, had, reads[i].bytes)) d = nullptr;
        if (d) d->batch = g_batch;
    }
    if (!d) {
        if (m.in_frame == ListShapes::Mesh::kMostDrawn) m.in_frame = 0;
        if (m.in_frame == m.drawn.size()) m.drawn.emplace_back();
        d = &m.drawn[m.in_frame++];
        std::memcpy(d->base, base, sizeof base), std::memcpy(d->given, g_last_normal, 12);
        d->batch = g_batch, d->place = {};
        // (Before the vertices are read: a write in between leaves the two apart, and the next look finds it.)
        d->arrays.resize(total);
        uint8_t* to = d->arrays.data();
        for (unsigned i = 0; i < arrays; to += reads[i++].bytes) std::memcpy(to, reads[i].at, reads[i].bytes);
        const auto decode = [&](auto& vertices) {
            const uint8_t* at = s.data.data();
            const uint32_t first = decode_into(vertices, r, k.fmt, k.plan, at, s.stored);
            std::memcpy(d->normal, vertices[first + m.last].normal, 12);
            return first;
        };
        d->place.first = small == kLayoutTiny ? f.kept_tiny + decode(f.tiny) : f.kept_small + decode(f.small);
    }
    if (g_check_decode && g_check_bytes) [[unlikely]] {
        if (small == kLayoutTiny) check_shape(r, k, s, &tiny_vertex(f, d->place.first), g_check_bytes, g_check_size, g_check_vertex, true, plain);
        else check_shape(r, k, s, &small_vertex(f, d->place.first), g_check_bytes, g_check_size, g_check_vertex, true, plain);
    }
    std::memcpy(s.normal, d->normal, 12);
    draw_shape(r, f, s, d->place, small, serial);
    totals = {s.primitives, s.vertices};
    return true;
}
static bool draw_moving(const Registers& r, ListShapes::Moving& m, unsigned format, uint8_t small, uint32_t serial, ListTotals& totals) {
    const bool plain = m.whole.shape.own_normals ? !own_normals_read(r) : !normals_read(r);
    return draw_moving(r, plain ? m.plain : m.whole, format, small, serial, totals, plain);
}

bool draw_kept_list(const Registers& r, const ListShapesPtr& shapes, unsigned format, uint32_t serial, ListTotals& totals) {
    if (!shapes || g_dff_use || g_force_full || !g_join_on || !no_last_tangents()) return false;
    const KeptFormat& k = kept_format(r, format, false);
    if (!k.plan.usable) return false;
    const uint8_t small = layout_for(k.plan.has, true);
    if (small == kLayoutFull) return false;
    const ListShapes::Inputs in = list_inputs(r, k.fmt, k.plan, format, small);
    if (ListShapes::Moving* const m = shapes->find_moving(in); m && m->left) {
        --m->left;
        if (draw_moving(r, *m, format, small, serial, totals)) return true;
        m->left = 0;
    }
    ListShapes::Shape* const s = shapes->find(in);
    if (!s || !s->vertices) return false;
    if (s->checked != g_batch) {
        const uint64_t openings = memory_openings();
        if (s->quiet != openings || g_check_decode) {
            bool told = true;
            for (ListShapes::Span& span : s->spans) {
                const uint8_t* const live = rt::guest_ptr(0x80000000u | span.physical);
                if (memory_same(span.physical, span.bytes, span.stamp)) {
                    if (g_check_decode) [[unlikely]] check_unwritten(live, s->arrays.data() + span.at, span.physical, span.bytes, span.stamp);
                    continue;
                }
                span.stamp = memory_stamp(span.physical, span.bytes);  // (before the bytes are read)
                told = told && span.stamp;
                if (!same_bytes(live, s->arrays.data() + span.at, span.bytes)) return false;
            }
            s->quiet = told ? openings : 0;
        }
        s->checked = g_batch, s->failed = 0;
        if (s->used != g_frame_number && s->kept.first == kNoLoad && ++s->unchanged >= 3) s->unchanged = 0, keep_for_all_frames(*s);
    }
    Frame& f = *g_frame;
    // The normal its vertices were given, where the format has none, isn't the one to give them now, and is read.
    const bool normals = s->own_normals || normals_read(r);
    const auto other_normal = [&](const float (&given)[3]) { return normals && !s->own_normals && std::memcmp(given, g_last_normal, 12) != 0; };
    ListShapes::Shape::Place* place = &s->kept;
    if (s->kept.first == kNoLoad) place = &s->own;
    else if (other_normal(s->normal)) {
        place = twin_of(*s);
        if (!place) place = &s->own;
    }
    if (place == &s->own) {
        if (s->frame != g_frame_number || s->own.first == kNoLoad || other_normal(s->placed_normal)) {
            const bool patch = !s->own_normals && std::memcmp(s->normal, g_last_normal, 12) != 0;
            s->own.first = small == kLayoutTiny ? f.kept_tiny + place_vertices(f.tiny, *s, patch) : f.kept_small + place_vertices(f.small, *s, patch);
            s->own.first_index = kNoLoad;
            s->frame = g_frame_number;
            std::memcpy(s->placed_normal, g_last_normal, 12);
        }
    }
    if (g_check_decode && g_check_bytes) [[unlikely]] {
        (void)kept_format(r, format);
        if (small == kLayoutTiny) check_shape(r, k, *s, &tiny_vertex(f, place->first), g_check_bytes, g_check_size, g_check_vertex, normals);
        else check_shape(r, k, *s, &small_vertex(f, place->first), g_check_bytes, g_check_size, g_check_vertex, normals);
    }
    if (s->used != g_frame_number) shapes->found(in);  // (not a second draw of what this frame made)
    draw_shape(r, f, *s, *place, small, serial);
    totals = {s->primitives, s->vertices};
    return true;
}

// The bytes of the vertex arrays the list's `n` vertices at `at` read, added to the spans of each array.
static bool span_indices(const Plan& plan, const Format& fmt, const uint8_t* at, uint32_t n, unsigned vertex_size, uint32_t (&lo)[12], uint32_t (&hi)[12]) {
    unsigned off = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const Step& st = plan.steps[i];
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx) {
            off += 1;
            continue;
        }
        const unsigned bytes = st.kind == Step::kPos ? st.cs * st.n : st.kind == Step::kNormal ? st.cs * 3u * st.n : st.kind == Step::kColor ? st.cs : st.cs * st.n;
        if (st.how == 1) {
            off += bytes;
            continue;
        }
        const unsigned a = st.kind == Step::kPos ? 0u : st.kind == Step::kNormal ? 1u : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
        uint32_t l = lo[a], h = hi[a];
        if (st.how == 2)
            for (uint32_t v = 0; v < n; ++v) l = std::min<uint32_t>(l, at[size_t(v) * vertex_size + off]), h = std::max<uint32_t>(h, at[size_t(v) * vertex_size + off]);
        else
            for (uint32_t v = 0; v < n; ++v) {
                const uint32_t x = be16(at + size_t(v) * vertex_size + off);
                l = std::min(l, x), h = std::max(h, x);
            }
        lo[a] = l, hi[a] = h;
        if (n && (!fmt.arrays[a].any || h > fmt.arrays[a].last)) return false;  // (reported where it is decoded as it comes)
        off += st.how == 2 ? 1 : 2;
    }
    return off == vertex_size;
}

bool draw_and_keep_list(const Registers& r, ListShapesPtr& shapes, const uint8_t* bytes, size_t size, unsigned format, unsigned vertex_size,
                        uint32_t serial, ListTotals& totals) {
    if (g_dff_use || g_force_full || !g_join_on || !no_last_tangents()) return false;
    const KeptFormat& k = kept_format(r, format);
    const Format& fmt = k.fmt;
    const Plan& plan = k.plan;
    if (!plan.usable) return false;
    const uint8_t small = layout_for(plan.has, true);
    if (small == kLayoutFull) return false;
    const ListShapes::Inputs in = list_inputs(r, fmt, plan, format, small);
    ListShapes::Shape* s = shapes ? shapes->find(in) : nullptr;
    ListShapes::Moving* const moving = shapes ? shapes->missed(in) : nullptr;
    if (!moving && s && s->vertices) {  // its arrays had changed: kept again, but not for ever at every call (nor read through for nothing)
        if (s->pass_over) {
            --s->pass_over;
            return false;
        }
        if (++s->failed >= 8) {
            s->failed = 4, s->pass_over = 32;
            return false;
        }
    }
    // Its primitives: whole ones of this format that draw triangles, and nothing else.
    uint32_t vertices = 0, primitives = 0, drawing = 0;
    unsigned first_type = 0;
    uint32_t lo[12], hi[12] = {};
    std::fill(std::begin(lo), std::end(lo), ~0u);
    for (size_t used = 0; used < size;) {
        const uint8_t op = bytes[used];
        if (op == 0) {
            ++used;
            continue;
        }
        if ((op & 0xC0) != 0x80 || (op & 7u) != format || ((op >> 3) & 7) > 4 || size - used < 3) return false;
        const uint32_t count = uint32_t{bytes[used + 1]} << 8 | bytes[used + 2];
        if ((size - used - 3) / std::max(vertex_size, 1u) < count) return false;
        if (!span_indices(plan, fmt, bytes + used + 3, count, vertex_size, lo, hi)) return false;
        if (triangle_indices((op >> 3) & 7, count) && drawing++ == 0) first_type = (op >> 3) & 7;
        vertices += count, ++primitives;
        used += 3 + size_t{count} * vertex_size;
    }
    if (!vertices || !drawing) return false;
    if (moving) {
        moving->misses = 0;
        for (const auto& a : shapes->shapes) a->failed = 0, a->pass_over = 0;  // (looked at again when that is over)
        if (!moving->whole.shape.vertices) {
            make_mesh(moving->whole, moving->in, plan, bytes, size, vertex_size, vertices, primitives, first_type, lo, hi, false);
            make_mesh(moving->plain, moving->in, plan, bytes, size, vertex_size, vertices, primitives, first_type, lo, hi, true);
        }
        if (draw_moving(r, *moving, format, small, serial, totals)) return moving->left = ListShapes::kMovingFor, true;
    }
    if (!shapes) shapes.reset(new ListShapes);
    if (!s) {
        if (shapes->shapes.size() < ListShapes::kMost) s = shapes->shapes.emplace_back(new ListShapes::Shape).get();
        else s = std::min_element(shapes->shapes.begin(), shapes->shapes.end(), [](const auto& a, const auto& b) { return a->used < b->used; })->get();
    }
    const uint8_t failed = s->in == in ? s->failed : uint8_t(0);
    if (s->kept.first != kNoLoad) ListShapes::drop(*s);
    PodBuffer<uint8_t> arrays = std::move(s->arrays), data = std::move(s->data);
    PodBuffer<uint32_t> triangles = std::move(s->triangles);
    std::vector<ListShapes::Span> spans = std::move(s->spans);
    ListShapes::held() -= arrays.capacity() + data.capacity() + 4 * triangles.capacity();
    arrays.clear(), data.clear(), triangles.clear(), spans.clear();
    *s = {};
    s->in = in, s->has = plan.has, s->vertices = s->stored = vertices, s->primitives = primitives, s->failed = failed;
    s->type = uint8_t(first_type), s->direct = primitives == 1 && first_type == 2 && vertices % 3 == 0 ? 1 : primitives == 1 && first_type == 3 ? 2 : 0;
    s->own_normals = (plan.has & kHasNormal) != 0;
    // The arrays' bytes first, then the vertices from memory: a write in between leaves the two apart, and the next look finds it.
    size_t total = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const Step& st = plan.steps[i];
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx || st.how < 2) continue;
        const unsigned a = st.kind == Step::kPos ? 0u : st.kind == Step::kNormal ? 1u : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
        const unsigned each = st.kind == Step::kPos ? st.cs * st.n : st.kind == Step::kNormal ? st.cs * 3u * st.n : st.kind == Step::kColor ? st.cs : st.cs * st.n;
        const uint32_t from = lo[a] * fmt.arrays[a].stride, n = (hi[a] - lo[a]) * fmt.arrays[a].stride + each;
        spans.push_back({(r.cp[0xA0 + a] & 0x03FFFFFFu) + from, n, uint32_t(total), memory_stamp((r.cp[0xA0 + a] & 0x03FFFFFFu) + from, n)});
        total += n;
    }
    arrays.resize(total);
    for (const ListShapes::Span& span : spans) std::memcpy(arrays.data() + span.at, rt::guest_ptr(0x80000000u | span.physical), span.bytes);
    Frame& f = *g_frame;
    float given[3];
    std::memcpy(given, g_last_normal, 12);
    const auto decode_all = [&](auto& to) {
        const uint32_t first = uint32_t(to.size());
        for (size_t used = 0; used < size;) {
            if (bytes[used] == 0) {
                ++used;
                continue;
            }
            const uint32_t count = uint32_t{bytes[used + 1]} << 8 | bytes[used + 2];
            const uint8_t* at = bytes + used + 3;
            add_triangles(triangles, (bytes[used] >> 3) & 7, uint32_t(to.size()) - first, count);
            if (count) decode_into(to, r, fmt, plan, at, count);
            used += 3 + size_t{count} * vertex_size;
        }
        const size_t n = size_t(vertices) * sizeof(to[0]);
        data.resize(n);
        std::memcpy(data.data(), to.data() + first, n);
        return first;
    };
    s->own.first = small == kLayoutTiny ? f.kept_tiny + decode_all(f.tiny) : f.kept_small + decode_all(f.small);
    std::memcpy(s->normal, s->own_normals ? g_last_normal : given, 12);
    std::memcpy(s->placed_normal, given, 12);
    s->frame = g_frame_number, s->checked = g_batch;
    s->arrays = std::move(arrays), s->data = std::move(data), s->triangles = std::move(triangles), s->spans = std::move(spans);
    ListShapes::held() += s->bytes();
    draw_shape(r, f, *s, s->own, small, serial);
    totals = {primitives, vertices};
    if (ListShapes::held() > kMostKept) bound_kept_lists();
    return true;
}

// (Timed by the decoder, a batch of commands at a time: two clock readings a
// primitive cost as much as a five-vertex strip.)
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count) {
    record_primitive_timed(r, opcode, data, count);
}
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count, uint32_t serial) {
    g_primitive_serial = serial;
    record_primitive_timed(r, opcode, data, count);
}

// A primitive that begins a draw of its own.
static void new_draw(const Registers& r, Frame& f, unsigned type, uint32_t first, uint32_t count, uint32_t has, uint8_t small) {
    switch (type) {
        // Lists and strips draw the vertices as they are, in order: no indices.
        // Vulkan's strips wind alternate triangles as GX's do (each odd
        // triangle's vertices are a rotation of GX's), and the shaders have no
        // flat inputs, so the provoking vertex doesn't matter.
        case 2: return begin_draw(r, f, type, 1, first, count / 3 * 3, has, small);             // triangles
        case 3: return begin_draw(r, f, type, 2, first, count >= 3 ? count : 0, has, small);    // strip
        case 5: return begin_draw(r, f, type, 1, first, count / 2 * 2, has, small);             // lines
        case 6: return begin_draw(r, f, type, 2, first, count >= 2 ? count : 0, has, small);    // line strip
        case 7: return begin_draw(r, f, type, 1, first, count, has, small);                     // points
        default: {  // quads and fans
            const uint32_t at = next_index(f);
            add_triangles(f.indices, type, first, count);
            return begin_draw(r, f, type, 0, at, next_index(f) - at, has, small);
        }
    }
}
// What of a draw comes from the blending, depth and line registers (all but its topology and vertices).
static void draw_pipeline(const Registers& r, Draw& d, bool& alpha_target) {
    d.pipeline = pipeline_key(r.bp, alpha_target);
    d.pipeline.no_clip = uint8_t(r.xf[0x1005] & 1);  // GXSetClipMode(GX_CLIP_DISABLE)
    d.line_width = uint8_t(r.bp[0x22] & 255);         // in sixths of a pixel
    d.point_size = uint8_t((r.bp[0x22] >> 8) & 255);
    const uint32_t z = r.bp[0x40];
    d.depth_test = z & 1;
    d.depth_func = uint8_t((z >> 1) & 7);  // GX's and Vulkan's compare ops number alike
    d.depth_write = (z >> 4) & 1;
    if ((r.bp[0x43] & 7) >= 3) d.depth_test = 0, d.depth_write = 0;  // no Z in this pixel format
    // Z textures change the depth written only when Z is compared after texturing
    // (BP 0x43 bit 6 clear); then the shader writes depth.
    if (((r.bp[0xF5] >> 2) & 3) != 0 && d.depth_test && !((r.bp[0x43] >> 6) & 1)) d.pipeline.depth_out = 1;
    // Z compared before texturing: the depth is written whatever the alpha test
    // then says. Only a test that can fail needs the pipeline that orders it so.
    else if (d.depth_test && d.depth_write && ((r.bp[0x43] >> 6) & 1) && !alpha_test_passes(r.bp[0xF3])) d.pipeline.depth_out = 2;
}
// MKDD_CHECK_DECODE: what a draw took from the one before is what the registers say.
QILIN_RECORDER_OUT_OF_LINE static void check_draw(const Registers& r, const Draw& d) {
    Draw whole{};
    bool alpha_target;
    draw_pipeline(r, whole, alpha_target);
    viewport_and_scissor(r, whole);
    bind_textures(r, whole);
    whole.pipeline.topology = d.pipeline.topology, whole.pipeline.small_vertices = d.pipeline.small_vertices;
    if (whole.pipeline != d.pipeline || alpha_target != g_last_alpha_target || whole.line_width != d.line_width || whole.point_size != d.point_size ||
        whole.depth_test != d.depth_test || whole.depth_func != d.depth_func || whole.depth_write != d.depth_write ||
        std::memcmp(whole.viewport, d.viewport, sizeof d.viewport) != 0 || std::memcmp(whole.scissor, d.scissor, sizeof d.scissor) != 0 ||
        std::memcmp(whole.textures, d.textures, sizeof d.textures) != 0 || !std::equal(whole.samplers, whole.samplers + 8, d.samplers))
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: a draw made from the one before differs");
}
// A draw of its own (the state built again first where it changed): `direct`, `first_index` and
// `index_count` as Draw has them.
static void begin_draw(const Registers& r, Frame& f, unsigned type, uint8_t direct, uint32_t first_index, uint32_t index_count, uint32_t has,
                       uint8_t small) {
    if (g_dirty) {
        // From the frame's last state where there is one, redoing what changed.
        // (Into the state last built, then into the frame: only the blocks that differ are copied.)
        const uint32_t parts = f.states.empty() ? uint32_t(kPartAll) : g_parts;
        if (parts == kPartAll) build_whole(r, g_built), f.states.push(g_built);
        else f.states.push(g_built, build_changed(r, g_built, parts));
        if (g_check_decode && parts != kPartAll) [[unlikely]] check_state_built(r, f, parts);
        g_state = uint32_t(f.states.size() - 1);
        g_dirty = false, g_parts = 0;
        // Its info: the slots' loads and the view; the view's projection, if this is the first perspective one under it.
        StateInfo& info = f.state_info.emplace_back();
        std::memcpy(info.load, g_slot_load, sizeof info.load);
        info.view = g_view;
        // (The one that reaches farthest, if several are used under it: the scene's own, not a
        // close-up's; far = p5 / p4.)
        if (g_view != kNoView && r.xf[0x1026] == 0) {
            View& v = f.views[g_view];
            const float p4 = as_float(r.xf[0x1024]), p5 = as_float(r.xf[0x1025]);
            const float far_z = p4 != 0 ? std::fabs(p5 / p4) : 0.0f;
            const float had = v.has_projection && v.projection[4] != 0 ? std::fabs(v.projection[5] / v.projection[4]) : -1.0f;
            if (far_z > had) {
                std::memcpy(v.projection, r.xf + 0x1020, 24);
                v.has_projection = true;
            }
        }
    }
    if (index_count == 0) {  // nothing to draw; but the state may be new (g_dirty, above), so nothing joins the draw before it
        g_join.valid = false;
        return;
    }
    Draw& d = g_last_draw;
    if (g_draw_stale & kDrawPipeline) draw_pipeline(r, d, g_last_alpha_target);
    if (g_draw_stale & kDrawView) viewport_and_scissor(r, d);
    if ((g_draw_stale & kDrawTextures) || g_draw_textures != g_textures_serial) bind_textures(r, d), g_draw_textures = g_textures_serial;
    g_draw_stale = 0;
    if (g_check_decode) [[unlikely]] check_draw(r, d);
    f.alpha_target = g_last_alpha_target;
    d.state = g_state;
    d.has = has;
    d.direct = direct, d.first_index = first_index, d.index_count = index_count;
    d.pipeline.small_vertices = small;
    d.pipeline.topology = type <= 4 ? 0 : type <= 6 ? 1 : 2;
    static constexpr uint8_t kCull[4] = {0, 2, 1, 3};  // none, back, front, all as Vulkan's
    d.cull = d.pipeline.topology == 0 ? kCull[(r.bp[0x00] >> 14) & 3] : 0;
    if (g_draw_shape == kNoLoad) g_draw_shape = shape_id(r.bp), log_indirect(r);
    else if (g_check_decode && shape_id(r.bp) != g_draw_shape) [[unlikely]]
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: the cached TEV shape differs from the BP registers");
    d.shape = g_draw_shape;
    d.tag = 0, d.context = 0;
    d.primitive = g_primitive_serial;
    if (const uint32_t row = r.cp[0x30] & 63; row % 3 == 0 && row / 3 < kMatrixSlots && g_slot_load[row / 3] != kNoLoad)
        d.tag = f.loads[g_slot_load[row / 3]].tag, d.context = f.loads[g_slot_load[row / 3]].context;
    f.packets.push_back({Packet::kDraw, uint32_t(f.draws.size())});
    g_join = {type <= 4, uint32_t(f.draws.size()), has, small};
    f.draws.push_back(d);
}

static void draw_done();
static const uint32_t* g_bp_now = nullptr;  // the BP registers, from the first copy to the frame buffer on (draw_done foretells from them)
void bp_written(uint32_t reg, uint32_t value, bool changed) {
    if (reg == 0x45) draw_done();  // (the early frame end, if asked for)
    if (reg == 0x66) textures_invalidated(), g_join.valid = false;  // (a texture may be new under the same registers)
    if (changed) bp_changed(reg, value);  // (else the state is what it was; commands are acted on by gpu.cpp either way)
}
// TEV colour registers and konstants: 11-bit signed, the type bit says which.
void tev_register_written(uint32_t reg, uint32_t value) {
    const unsigned i = (reg - 0xE0) / 2;
    const bool konst = (value >> 23) & 1;
    int32_t(&dst)[4] = konst ? g_konst[i] : g_tev_regs[i];
    const auto s11 = [](uint32_t v) { return int32_t(v << 21) >> 21; };
    if (((reg - 0xE0) & 1) == 0) dst[0] = s11(value), dst[3] = s11(value >> 12);  // red, alpha
    else dst[2] = s11(value), dst[1] = s11(value >> 12);                       // blue, green
}

// The TEV colour registers and konstants as the BP writes that would set them
// (register, then value with its type bit): one BP address holds either, so a
// snapshot of BP memory keeps only the one written last. A frame capture
// starts with these (gpu.cpp), the snapshot's own kind last.
void tev_register_writes(const Registers& r, uint32_t out[16]) {
    unsigned n = 0;
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned half = 0; half < 2; ++half) {
            const uint32_t reg = 0xE0 + 2 * i + half;
            const bool snapshot_konst = (r.bp[reg] >> 23) & 1;
            for (int pass = 0; pass < 2; ++pass) {
                const bool konst = pass == 0 ? !snapshot_konst : snapshot_konst;
                const int32_t* v = konst ? g_konst[i] : g_tev_regs[i];
                const uint32_t lo = uint32_t(half == 0 ? v[0] : v[2]) & 0x7FFu, hi = uint32_t(half == 0 ? v[3] : v[1]) & 0x7FFu;
                out[n++] = (reg << 24) | (konst ? 0x800000u : 0u) | (hi << 12) | lo;
            }
        }
}

// RGB8 (0) and RGBA6 (1) are two readings of one pixel's 24 bits, and the renderer turns
// its picture from one into the other. RGB565 (2, with 16-bit depth, the antialiased
// modes' format) lays a pixel out differently again, in a way with no source to check
// against: the picture is left as it is there, and said once. Z24 (3, set for a copy of the
// depth) and the YUV formats (4-7) leave the picture held as it was: it is turned when the EFB
// next takes RGB8 or RGBA6, if that reads it the other way (a game in RGB8 that copies depth and
// then draws in RGBA6; one in RGBA6 that copies depth and goes back is left alone, as before).
void record_pixel_format(uint32_t from, uint32_t to) {
    uint32_t& held = g_held_format;
    if (held == 0xFFu) held = from == 1 ? 1u : 0u;
    if ((from == 2 || to == 2) && from <= 2 && to <= 2) {
        static bool said = false;
        if (!said) rt::log("gx: the EFB's pixel format changes to or from RGB565 (%u to %u): what was drawn before is kept as it was (the console would reinterpret its bits)", from, to);
        said = true;
    }
    if (to > 1) return;
    if (from != 2 && held != to) g_frame->packets.push_back({Packet::kConvert, held == 0 ? 0u : 1u});
    held = to;
}

void record_tlut_load(const Registers& r, uint32_t command) {
    const uint32_t source = bp_address(r.bp[0x64]);
    const uint32_t tmem = (command & 0x3FF) << 9, bytes = ((command >> 10) & 0x7FF) * 32;
    load_tlut(source, tmem, bytes);
    g_join.valid = false;  // the same registers, another palette
}



// ---- MKDD_SURVEY=<file>: where a frame's 3D drawing falls across the picture, and where its
// cameras are. For checking that what the game culls on the CPU follows a widened picture: with
// the cameras widened, the middle 1 / widening of the width is what a 4:3 picture showed, and
// things culled against that would leave the bands beside it thin. Every 600 frames: of the
// perspective draws' vertices (one in four) on screen, how many fall in each eighth of the half
// width from the middle out; and of the draws, how many lie wholly within each eighth's outer
// edge (by their outermost vertex) and wholly beyond each eighth's inner edge (by their
// innermost). And every 20th frame, each view's eye and the direction it looks.
namespace {
struct Survey {
    FILE* out = nullptr;
    uint64_t frames = 0, vertices[8] = {}, within[8] = {}, beyond[8] = {}, draws = 0;
};
Survey* const g_survey = [] () -> Survey* {
    const char* path = std::getenv("MKDD_SURVEY");
    FILE* f = path && *path ? std::fopen(path, "w") : nullptr;
    if (!f) return nullptr;
    auto* s = new Survey;
    s->out = f;
    return s;
}();

void survey(const Frame& f, uint64_t frame_number) {
    Survey& s = *g_survey;
    for (const Draw& d : f.draws) {
        const State st = f.states[d.state];  // (a copy: the frame keeps them as blocks)
        if (st.projection[3][2] != -1.0f || d.pipeline.topology != 0) continue;
        float lo = 2.0f, hi = -1.0f;
        const auto vertex = [&](uint32_t i) {
            const float* p;
            uint32_t row;
            if (d.pipeline.small_vertices == kLayoutTiny) p = tiny_vertex(f, i).pos, row = tiny_vertex(f, i).matrices[0] & 0xFFu;
            else if (d.pipeline.small_vertices) p = small_vertex(f, i).pos, row = small_vertex(f, i).matrices[0] & 0xFFu;
            else p = f.vertices[i].pos, row = f.vertices[i].matrices[0] & 0xFFu;
            if (row > 61) return;
            float v[3];
            for (int k = 0; k < 3; ++k) v[k] = st.posmtx[row + k][0] * p[0] + st.posmtx[row + k][1] * p[1] + st.posmtx[row + k][2] * p[2] + st.posmtx[row + k][3];
            const float w = -v[2];
            if (!(w > 0)) return;
            const float x = std::fabs((st.projection[0][0] * v[0] + st.projection[0][2] * v[2]) / w);
            const float y = std::fabs((st.projection[1][1] * v[1] + st.projection[1][2] * v[2]) / w);
            lo = std::min(lo, x), hi = std::max(hi, x);
            if (x < 1.0f && y < 1.0f) ++s.vertices[unsigned(x * 8.0f)];
        };
        if (d.direct) {
            for (uint32_t i = 0; i < d.index_count; i += 4) vertex(d.first_index + i);
        } else {
            for (uint32_t i = 0; i < d.index_count; i += 4) vertex(frame_index(f, d.first_index + i));
        }
        if (hi < 0) continue;
        ++s.draws;
        for (unsigned b = 0; b < 8; ++b) {
            if (hi < float(b + 1) / 8.0f) ++s.within[b];
            if (lo >= float(b) / 8.0f && lo < 1.0f) ++s.beyond[b];
        }
    }
    if (frame_number % 20 == 0)
        for (size_t v = 0; v < f.views.size(); ++v) {
            const float* m = f.views[v].m;
            const float eye[3] = {-(m[0] * m[3] + m[4] * m[7] + m[8] * m[11]), -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]),
                                  -(m[2] * m[3] + m[6] * m[7] + m[10] * m[11])};
            std::fprintf(s.out, "view %llu %u of %u: eye %.0f %.0f %.0f looks %.2f %.2f %.2f\n", static_cast<unsigned long long>(frame_number),
                         unsigned(v), unsigned(f.views.size()), double(eye[0]), double(eye[1]), double(eye[2]), double(-m[8]), double(-m[9]), double(-m[10]));
        }
    if (++s.frames < 600) return;
    std::fprintf(s.out, "survey to frame %llu: %llu draws;", static_cast<unsigned long long>(frame_number), static_cast<unsigned long long>(s.draws));
    const auto row = [&](const char* name, const uint64_t* h) {
        std::fprintf(s.out, " %s", name);
        for (unsigned i = 0; i < 8; ++i) std::fprintf(s.out, " %llu", static_cast<unsigned long long>(h[i]));
        std::fprintf(s.out, ";");
    };
    row("vertices by eighth", s.vertices), row("draws wholly within", s.within), row("draws wholly beyond", s.beyond);
    std::fprintf(s.out, "\n");
    std::fflush(s.out);
    FILE* keep = s.out;
    s = Survey{};
    s.out = keep;
}
}  // namespace

// ---- the frame's end: at its copy to the frame buffer, or early (request_frame_end)
static float g_drawn_widening = 1.0f;
static void end_frame(Frame& f) {
    f.captured = g_capture_next;
    g_capture_next = false;
    f.serial = g_stats.frames.load(std::memory_order_relaxed) + 1;
    if (g_survey) [[unlikely]] survey(f, g_stats.frames.load(std::memory_order_relaxed));
    textures_end_frame(f);
    // A confirming frame contains only the previous picture's real copy.
    // It must keep that picture's shape and must not advance camera settings again.
    if (f.confirming) f.widening = g_drawn_widening;
    else {
        hud::place(f);
        g_drawn_widening = f.widening;
    }
    g_stats.frames.fetch_add(1, std::memory_order_relaxed);
    static uint64_t passes = 0;  // (MKDD_LATENCY numbers the passes' frames: a confirming copy isn't one)
    const bool counted = !f.confirming;
    g_stats.own_geometry.fetch_add(g_frame->vertices.size() * sizeof(Vertex) + g_frame->small.size() * sizeof(SmallVertex) + g_frame->tiny.size() * sizeof(TinyVertex) +
                                       g_frame->indices.size() * sizeof(uint32_t), std::memory_order_relaxed);
    g_stats.own_frames.fetch_add(1, std::memory_order_relaxed);
    submit(std::move(g_frame));
    if (counted) latency::frame_handed(++passes);
    g_frame = spare_frame();
    ++g_frame_number;
    next_watch_frame();
    if (kept_geometry().take_full()) drop_old_shapes();
    kept_geometry().begin_frame(*g_frame, g_frame_number);
    if (g_frame_number % 64 == 0) {
        RecorderStats& st = recorder_stats();
        st.kept_room.store(kept_geometry().room_bytes(), std::memory_order_relaxed);
        st.kept_used.store(kept_geometry().used_bytes(), std::memory_order_relaxed);
        st.kept_beside.store(ListShapes::held(), std::memory_order_relaxed);
    }
    g_held_format = 0xFFu;
    g_dirty = true;
    g_join.valid = false;
    std::fill(std::begin(g_slot_load), std::end(g_slot_load), kNoLoad);  // loads don't outlive their frame
    g_view = kNoView, g_view_number = 0;
}

// The early frame end (docs/enhancements.md, "Latency"): the game's pass draws, ends its
// drawing in JFWDisplay::endRender (a draw done, BP 0x45), calculates, waits for the
// retrace and only then copies the picture to the frame buffer, in the next pass's
// beginRender. The frame is ended at that draw done instead, with the copy the next pass
// will make foretold: the last one's, to the frame buffer after it in the game's rotation.
// - Kept (set_copy_kept: the game's own frame rate): the foretold copy doesn't clear the
//   EFB, and the real one, when it comes, ends a frame of its own (Frame::confirming), so
//   the picture shown is always the real copy's; the main loop waits for it at the
//   retrace. A wrong foretelling then costs nothing: the confirming copy is the right one.
//   (The copy filter is foretold from the render mode beginRender will use, read in
//   endRender; still wrong where AppMgr::calc, after endRender, switches the render mode,
//   System::changeMovieRenderMode and changeNormalRenderMode at a movie's start and end,
//   or the EFB's format: the log names what differed.)
// - Not kept (pictures between frames, which start from a frame that cleared the EFB):
//   the foretold copy clears, and the real one is left out; a wrong one is counted, the
//   picture it made stays (the EFB is cleared), and after three in a row the early end stops.
namespace {
std::atomic<bool> g_keep_real{false};
bool g_foretold_kept = false;
const bool g_early_on = [] {
    const char* e = std::getenv("MKDD_EARLY_END");
    return !(e && *e == '0') && !std::getenv("MKDD_DFF");  // (a capture ends its frame at the copy)
}();
std::atomic<uint64_t> g_end_requests{0};
std::atomic<int> g_next_filter{-1};  // (request_frame_end's: read by draw_done after the request's acquire)
uint64_t g_end_served = 0;
Copy g_last_xfb{};
uint32_t g_xfb_dests[4] = {};  // the last copies' frame buffers, newest first
unsigned g_xfb_seen = 0, g_wrong_in_a_row = 0;
bool g_foretold = false, g_early_stopped = false;
Copy g_foretold_copy{};
uint64_t g_early_ends = 0, g_wrong = 0, g_drawn_after = 0;

uint32_t g_last_xfb_command = 0;
uint64_t g_foretold_serial = 0;  // the frame the last foretold copy ended (Frame::serial)
std::mutex g_real_lock;
RealCopy g_real;

// What differs between two copies, named (for the log): "" if nothing.
std::string copy_difference(const Copy& real, const Copy& told) {
    std::string s;
    char b[96];
    const auto add = [&](const char* name, auto x, auto y) {
        if (x == y) return;
        std::snprintf(b, sizeof b, "%s%s %lld, foretold %lld", s.empty() ? "" : "; ", name, static_cast<long long>(x), static_cast<long long>(y));
        s += b;
    };
    add("dest", real.dest, told.dest);
    for (int i = 0; i < 4; ++i) add("src", real.src[i], told.src[i]);
    add("width", real.dest_width, told.dest_width), add("height", real.dest_height, told.dest_height);
    add("half scale", real.half_scale, told.half_scale), add("from depth", real.from_depth, told.from_depth);
    add("EFB alpha", real.efb_alpha, told.efb_alpha), add("clear", real.clear, told.clear);
    add("clear colour", real.clear_color, told.clear_color), add("clear alpha", real.clear_alpha, told.clear_alpha);
    add("clear depth", real.clear_depth, told.clear_depth), add("clear z", real.clear_z, told.clear_z);
    for (int i = 0; i < 4; ++i) add("clear rgba", real.clear_rgba[i], told.clear_rgba[i]);
    add("gamma x10", std::lround(real.gamma * 10), std::lround(told.gamma * 10));
    for (int i = 0; i < 3; ++i) add("filter", real.filter[i], told.filter[i]);
    add("clamp top", real.clamp_top, told.clamp_top), add("clamp bottom", real.clamp_bottom, told.clamp_bottom);
    return s;
}

// The frame buffer the next copy goes to: the game's rotation of them (one, two or three).
bool next_dest(uint32_t& dest) {
    if (g_xfb_seen < 4) return false;
    for (unsigned k = 1; k <= 3; ++k)
        if (g_xfb_dests[0] == g_xfb_dests[k]) {  // a cycle of k: the next is the one k-1 before the newest
            dest = g_xfb_dests[k - 1];
            return true;
        }
    return false;
}
}  // namespace

void set_copy_kept(bool on) { g_keep_real.store(on, std::memory_order_relaxed); }
RealCopy real_copy() {
    std::lock_guard l(g_real_lock);
    return g_real;
}
bool early_frame_end() { return g_early_on; }

static CertainFrame g_certain;  // (under g_real_lock)
CertainFrame certain_frame() {
    std::lock_guard l(g_real_lock);
    return g_certain;
}
bool copy_certain(uint32_t dest, uint64_t start_ns) {
    if (!g_early_on || !g_foretold || !g_foretold_kept || !g_bp_now) return false;
    if ((dest ^ g_foretold_copy.dest) & 0x1FFFFFFFu) return false;
    if (!g_frame->packets.empty()) return false;  // drawn or copied since the frame's end
    const uint32_t format = g_bp_now[0x43] & 7;   // (as copy_state: the one setting beginRender doesn't make itself)
    if ((format == 3) != g_foretold_copy.from_depth || (format == 1) != g_foretold_copy.efb_alpha) return false;
    {
        std::lock_guard l(g_real_lock);
        g_certain = {g_foretold_serial, start_ns};
    }
    g_certain_serial.store(g_foretold_serial, std::memory_order_release);
    wake_frame_waiter();
    return true;
}
void request_frame_end(int vfilter) {
    if (!g_early_on) return;
    g_next_filter.store(vfilter, std::memory_order_relaxed);
    g_end_requests.fetch_add(1, std::memory_order_release);
}

static void log_copy(const char* what, const Copy& c) {
    static const bool on = std::getenv("MKDD_EARLY_LOG") != nullptr;
    if (on)
        qilin::rt::log("early: %s %08X src %d,%d %dx%d dest %ux%u clear %d%d%d%d rgba %02X%02X%02X%02X z %06X gamma %.1f filter %u,%u,%u clamp %d%d half %d depth %d alpha %d (frames %llu)",
                       what, c.dest, c.src[0], c.src[1], c.src[2], c.src[3], c.dest_width, c.dest_height, c.clear, c.clear_color, c.clear_alpha,
                       c.clear_depth, c.clear_rgba[0], c.clear_rgba[1], c.clear_rgba[2], c.clear_rgba[3], c.clear_z, c.gamma, c.filter[0],
                       c.filter[1], c.filter[2], c.clamp_top, c.clamp_bottom, c.half_scale, c.from_depth, c.efb_alpha,
                       static_cast<unsigned long long>(g_stats.frames.load()));
}
static void note_xfb_copy(const Copy& c) {
    log_copy("copy", c);
    g_last_xfb = c;
    std::memmove(g_xfb_dests + 1, g_xfb_dests, 3 * sizeof g_xfb_dests[0]);
    g_xfb_dests[0] = c.dest;
    ++g_xfb_seen;
}

static Copy copy_state(const uint32_t* bp, uint32_t command);
// At a draw done: the frame ends here if the game's thread asked (it was in endRender).
static void draw_done() {
    if (g_end_requests.load(std::memory_order_acquire) == g_end_served) return;
    g_end_served = g_end_requests.load(std::memory_order_relaxed);
    g_foretold = false;  // (one foretold and never made: the game cleared instead of copying, a picture dropped; the rotation stays)
    uint32_t dest;
    if (g_early_stopped || !next_dest(dest)) return;
    Frame& f = *g_frame;
    // The last copy's, with the copy filter the next beginRender will set (its render
    // mode's, read in endRender: a movie's start or end and the menus change it), else the
    // one set since. The rest is the last one's: the source, destination, format and clear
    // registers are written again by copies to textures in mid-frame, and GXCopyDisp
    // writes its own before it copies.
    Copy c = g_last_xfb;
    if (const int v = g_next_filter.load(std::memory_order_relaxed); v >= 0)
        c.filter[0] = uint8_t(v), c.filter[1] = uint8_t(v >> 8), c.filter[2] = uint8_t(v >> 16);
    else
        std::memcpy(c.filter, copy_state(g_bp_now, g_last_xfb_command).filter, sizeof c.filter);
    c.dest = dest;
    g_foretold_copy = c, g_foretold = true;
    g_foretold_kept = g_keep_real.load(std::memory_order_relaxed);
    if (g_foretold_kept) c.clear = false;  // (the real copy clears, a frame later)
    f.packets.push_back({Packet::kCopy, uint32_t(f.copies.size())});
    f.copies.push_back(c);
    f.foretold = true;
    g_foretold_serial = g_stats.frames.load(std::memory_order_relaxed) + 1;  // (end_frame gives the frame this serial)
    log_copy("foretold", c);
    if (++g_early_ends == 1 || g_early_ends % 3600 == 0)
        qilin::rt::log("render: early frame ends %llu, foretold wrong %llu, drawing between %llu", static_cast<unsigned long long>(g_early_ends),
                       static_cast<unsigned long long>(g_wrong), static_cast<unsigned long long>(g_drawn_after));
    end_frame(f);
}

// A copy to the frame buffer: true if the early end made it already (it isn't made again).
static bool early_copy_made(const Copy& c, Frame& f) {
    if (!g_foretold) return false;
    log_copy("came", c);
    g_foretold = false;
    bool drawn = false;
    for (const Packet& p : f.packets) drawn = drawn || p.kind != Packet::kCopy;
    if (drawn) {  // (a pass that drew after the frame's end: its copy is its own picture, made as ever)
        ++g_drawn_after;
        return false;
    }
    const bool right = same_copy(c, g_foretold_copy);
    if (!right && ++g_wrong <= 5)
        qilin::rt::log("render: the early frame end foretold the wrong copy to %08X (%s)%s", c.dest, copy_difference(c, g_foretold_copy).c_str(),
                       !g_foretold_kept ? "" : same_picture(c, g_foretold_copy) ? ": the same picture, and cleared as the real one says" : ": the real one is shown");
    if (g_foretold_kept) {  // made, ending a frame of its own: the picture shown
        f.confirming = true;
        f.as_foretold = same_picture(c, g_foretold_copy);  // (what is cleared is the real one's either way)
        return false;
    }
    note_xfb_copy(c);
    if (right) {
        g_wrong_in_a_row = 0;
        return true;
    }
    {  // (the renderer shows that frame with it from now on: real_copy)
        std::lock_guard l(g_real_lock);
        g_real = {g_foretold_serial, c};
    }
    if (++g_wrong_in_a_row == 3) {
        g_early_stopped = true;
        qilin::rt::log("render: the early frame end stops: three wrong copies in a row");
    }
    return true;  // (the EFB was cleared by the one made: this one can't be made again)
}

// A copy's state from the BP registers and its command (all but its texture, which
// record_copy_timed looks up): for a real copy, and for a foretold one (draw_done).
static Copy copy_state(const uint32_t* bp, uint32_t command) {
    Copy c{};
    const uint32_t src = bp[0x49], size = bp[0x4A];
    c.src[0] = int32_t(src & 0x3FF);
    c.src[1] = int32_t((src >> 10) & 0x3FF);
    c.src[2] = int32_t((size & 0x3FF) + 1);
    c.src[3] = int32_t(((size >> 10) & 0x3FF) + 1);
    c.dest = bp_address(bp[0x4B]);
    c.to_xfb = (command >> 14) & 1;
    c.half_scale = (command >> 9) & 1;
    c.clear = (command >> 11) & 1;
    c.from_depth = (bp[0x43] & 7) == 3;  // Z24: the EFB copy reads depth
    c.efb_alpha = (bp[0x43] & 7) == 1;   // RGBA6_Z24: the only format that keeps alpha
    static constexpr float kGamma[4] = {1.0f, 1.7f, 2.2f, 2.2f};
    c.gamma = c.to_xfb ? kGamma[(command >> 7) & 3] : 1.0f;  // (GXSetDispCopyGamma: the frame buffer's copies alone)
    // The copy filter, which every EFB copy (to a texture or the frame buffer)
    // applies: GX's vertical filter, used for deflicker and to blend
    // alternate-line patterns. Weights w0-w3 in BP 0x53, w4-w6 in BP 0x54.
    {
        const uint64_t w = uint64_t(bp[0x53] & 0xFFFFFF) | (uint64_t(bp[0x54] & 0xFFFFFF) << 24);
        const auto tap = [&](unsigned i) { return unsigned((w >> (6 * i)) & 63); };
        c.filter[0] = uint8_t(tap(0) + tap(1));
        c.filter[1] = uint8_t(tap(2) + tap(3) + tap(4));
        c.filter[2] = uint8_t(tap(5) + tap(6));
    }
    // Not a copy of depth: its bytes are one number, not three channels to
    // blend with the lines around (Dolphin leaves the filter out of them too).
    // This game keeps its deflicker weights set all frame and copies depth
    // in mid-frame (the heat shimmer, the Z the CPU reads back).
    if (c.from_depth && !c.to_xfb) c.filter[0] = 0, c.filter[1] = 64, c.filter[2] = 0;
    c.clamp_top = command & 1;
    c.clamp_bottom = (command >> 1) & 1;
    const uint32_t blend = bp[0x41];
    const bool alpha_target = (bp[0x43] & 7) == 1;
    c.clear_color = (blend >> 3) & 1;
    c.clear_alpha = ((blend >> 4) & 1) && alpha_target;
    c.clear_depth = (bp[0x40] >> 4) & 1;
    const uint32_t ar = bp[0x4F], gb = bp[0x50];
    c.clear_rgba[0] = uint8_t(ar & 255), c.clear_rgba[3] = uint8_t((ar >> 8) & 255);
    c.clear_rgba[1] = uint8_t((gb >> 8) & 255), c.clear_rgba[2] = uint8_t(gb & 255);
    if (!alpha_target) c.clear_rgba[3] = 255;
    c.clear_z = bp[0x51] & 0xFFFFFF;
    if (c.to_xfb) {
        // The frame buffer's height after vertical scaling (BP 0x4E: 256 / scale, in 1/256ths), as the game counts it
        // (GXGetNumXfbLines): the first line, then one each `step` of the rest, and one more where a step between 1/2
        // and 1 divides the height exactly. Rounding height times scale made one line too many of PAL's 448: 529, the
        // last of them the game's own memory after its frame buffers.
        const uint32_t step = bp[0x4E] & 0x1FF;
        c.dest_width = uint32_t(c.src[2]);
        c.dest_height = uint32_t(c.src[3]);
        if (((command >> 10) & 1) && step && step != 256) {
            const uint32_t h = c.dest_height;
            uint32_t lines = (h - 1) * 256 / step + 1;
            if (step > 128 && step < 256) {
                uint32_t odd = step;
                while (!(odd & 1)) odd >>= 1;
                if (h % odd == 0) ++lines;
            }
            c.dest_height = std::min(lines, 1024u);
        }
        c.texture = -1;
    } else {
        c.format = ((command >> 3) & 15) / 2 + (((command >> 3) & 1) * 8) + (((command >> 15) & 1) ? 0x100 : 0);  // + intensity flag
        c.dest_width = uint32_t(c.half_scale ? c.src[2] / 2 : c.src[2]);
        c.dest_height = uint32_t(c.half_scale ? c.src[3] / 2 : c.src[3]);
    }
    return c;
}

static void record_copy_timed(const Registers& r, uint32_t command) {
    Frame& f = *g_frame;
    Copy c = copy_state(r.bp, command);
    if (c.to_xfb) {
        g_last_xfb_command = command;
        g_bp_now = r.bp;
    } else {
        c.texture = texture_from_copy(c.dest, c.dest_width, c.dest_height, c.format, f);
        // A copy of one tile or less in the 32-bit layout (RGBA8, Z24X8) also
        // goes to guest memory, for the CPU: the game copies 2x2 pixels of
        // depth and reads them to see whether a player's mark or the sun is
        // hidden (ZCaptureNode, doldecomp's name). Larger copies stay on the
        // GPU: this game reads none of them (docs/graphics.md).
        c.to_memory = c.dest_width <= 4 && c.dest_height <= 4 && (c.format & 0xFF) == 6 && in_memory(c.dest & 0x03FFFFFFu, 64);
    }
    if (c.to_xfb && early_copy_made(c, f)) return;
    f.packets.push_back({Packet::kCopy, uint32_t(f.copies.size())});
    f.copies.push_back(c);
    if (c.to_xfb) {
        note_xfb_copy(c);
        end_frame(f);
    }
}

RecorderStats& recorder_stats() { return g_stats; }
uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint32_t shape_id(const uint32_t* bp) {
    // The draw before's, mostly (a material's draws share one): compared before the table is searched.
    static ShapeWords last{};
    static uint32_t last_id = kNoLoad;
    const ShapeWords w = shape_of(bp);
    if (last_id != kNoLoad && w == last) return last_id;
    const auto [it, added] = g_shape_ids.try_emplace(w, uint32_t(g_shape_ids.size()));
    if (added) {
        std::lock_guard lock(g_shapes_lock);
        g_shapes.push_back(w);
    }
    last = w, last_id = it->second;
    return it->second;
}
uint32_t intern_shape(const ShapeWords& w) {
    const auto [it, added] = g_shape_ids.try_emplace(w, uint32_t(g_shape_ids.size()));
    if (added) {
        std::lock_guard lock(g_shapes_lock);
        g_shapes.push_back(w);
    }
    return it->second;
}
ShapeWords shape_words(uint32_t id) {
    std::lock_guard lock(g_shapes_lock);
    if (id >= g_shapes.size()) rt::fatal(nullptr, "the renderer asked for shape %u, which the recorder never made", id);
    return g_shapes[id];
}

}  // namespace mkdd::gx
