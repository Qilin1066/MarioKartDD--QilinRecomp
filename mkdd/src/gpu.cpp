// The GPU's front end: the hardware registers GX drives (command processor,
// pixel engine, the processor interface's FIFO) and the command stream that
// GX, and the engine's own mesh drawers, write to the write-gather pipe at
// 0xCC008000.
//
// The pipe writes each 32-byte burst to the CPU's FIFO in guest memory, as the
// hardware does. While the command processor is linked to that FIFO (normal
// drawing), it decodes the burst at once, so the CP reads as idle, its read
// pointer is always its write pointer, and the CPU never waits on it. Unlinked
// (GXBeginDisplayList), the bursts only build the display list in memory. Draw-done and token
// commands raise the pixel engine's interrupts, as the hardware does when the
// GPU reaches them. What the commands mean for drawing is the renderer's job
// (renderer.cpp): the decoder keeps the registers and hands primitives, state
// changes and EFB copies to the recorder (recorder.cpp), which reads what
// they need from guest memory as it is at that command.
//
// The command formats and register layouts are the hardware's, as documented
// by YAGCD and Dolphin (VideoCommon: OpcodeDecoding.h, CPMemory.h,
// VertexLoader_*.h, PixelEngine.h; GPL-2.0-or-later; facts only, our code).
#include "builds.hpp"
#include "command_scan.hpp"
#include "command_seek.hpp"
#include "gpu.hpp"
#include "hw.hpp"
#include "list_store.hpp"
#include "memory_watch.hpp"
#include "phone.hpp"
#include "priority.hpp"
#include "profile.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

#include "os.hpp"
#include "gx.hpp"
#include "recorder.hpp"
#include "video.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// ---- registers
uint16_t g_cp[0x40] = {};  // command processor, 16-bit, at 0xCC000000
uint16_t g_pe[0x40] = {};  // pixel engine, at 0xCC001000
uint32_t g_pi[0x40] = {};  // processor interface, 32-bit, at 0xCC003000
uint16_t g_token = 0;
bool g_finish_pending = false, g_token_pending = false;
// An interrupt raised for each and not yet acknowledged (poll_pe).
bool g_finish_raised = false, g_token_raised = false;
constexpr uint32_t kPeTokenIrq = 18, kPeFinishIrq = 19;

constexpr unsigned kPeCtrl = 0x0A / 2, kPeToken = 0x0E / 2;
constexpr unsigned kPiFifoBase = 0x0C / 4, kPiFifoEnd = 0x10 / 4, kPiFifoWrite = 0x14 / 4, kPiFifoReset = 0x18 / 4;
// The PI's FIFO pointers are physical addresses in MEM1, 32-byte aligned (the
// GameCube's GXSetCPUFifo masks the write pointer to bits 5-25); bit 26 of the
// write pointer is its wrap flag, never an address bit.
constexpr uint32_t kFifoAddress = 0x03FFFFE0u;

// ---- the decoder's state
std::array<uint32_t, 256> g_cpmem{};  // CP registers set by LOAD_CP_REG (VCD at 0x50/0x60, VAT at 0x70/0x80/0x90 + n)
std::array<uint32_t, 256> g_bp{};     // BP registers (24-bit)
bool g_bp_mask_pending = false;     // an explicitly written zero also masks the next command
std::vector<uint32_t> g_xf(0x1058);   // XF memory and registers
Stats g_stats;

// (One for all: the arrays never move, g_xf is never resized. Built for each primitive, it was three
// stores and a load of g_xf's pointer a primitive.)
const gx::Registers g_regs{g_cpmem.data(), g_xf.data(), g_bp.data()};
const gx::Registers& regs() { return g_regs; }
bool g_xfb_copied = false;  // set by the XFB copy just decoded (MKDD_DFF)
bool g_dff_recording = false;  // MKDD_DFF is recording a frame
bool dff_last_frame();         // ... and it is the last of them (each one's picture takes a tenth of a second or more)
std::atomic<uint64_t> g_gp_fifo_range{0};  // linked FIFO's base and end, published together for MKDD_DFF
uint32_t g_primitive_serial = 0;  // every primitive decoded
uint32_t g_dl_address = 0;        // the display list being decoded (physical), or 0
uint32_t g_dl_size = 0;           // and its size

// Display lists copied as the guest sent the calls to them (ListScan, below): those called from
// the FIFO in the batch being decoded, each with its call's stream offset (the GPU thread's).
struct ListCopy {
    uint64_t at;             // the call's offset in the stream
    uint32_t address, size;  // physical and 32-byte aligned, as the decoder takes them
    size_t offset;           // of its bytes in the copies' bytes (`kept` null)
    StoredList* kept;        // the list as the guest's side keeps it (list_store.hpp)
};
constexpr uint32_t kMaxListCopy = 4u << 20;  // a larger list is read from memory when decoded
std::vector<ListCopy> g_list_copies;
std::vector<uint8_t> g_list_copy_bytes;
size_t g_list_copy_next = 0;
bool g_dl_copied = false;  // the display list being decoded is a copy
// The list called at stream offset `at` as it was then, kept or a copy, or null (those of calls passed are dropped).
const uint8_t* copied_list(uint64_t at, uint32_t address, uint32_t size, StoredList*& kept) {
    kept = nullptr;
    while (g_list_copy_next < g_list_copies.size() && g_list_copies[g_list_copy_next].at < at) ++g_list_copy_next;
    if (g_list_copy_next == g_list_copies.size()) return nullptr;
    const ListCopy& l = g_list_copies[g_list_copy_next];
    if (l.at != at || l.address != address || l.size != size) return nullptr;
    ++g_list_copy_next;
    // (The calls to come are known: the next list's program is fetched, and the kept list after that.)
    if (g_list_copy_next + 1 < g_list_copies.size()) {
        if (const StoredList* const next = g_list_copies[g_list_copy_next].kept) fetch_ahead(next->program.data()), fetch_ahead(next->shapes.get());
        if (const StoredList* const later = g_list_copies[g_list_copy_next + 1].kept) fetch_ahead(&later->decoded);
    }
    kept = l.kept;
    return kept ? kept->bytes.get() : g_list_copy_bytes.data() + l.offset;
}
uint32_t g_bp_from[256] = {};     // where each BP register was last written: a place in a display list (physical), or 0 for the FIFO
const char* bp_source(uint32_t reg, char* text, size_t room) {
    if (g_bp_from[reg & 255]) std::snprintf(text, room, "a display list, at %08X; the register holds %06X", 0x80000000u | g_bp_from[reg & 255], g_bp[reg & 255]);
    else std::snprintf(text, room, "the FIFO; the register holds %06X", g_bp[reg & 255]);
    return text;
}
size_t g_dl_call_at = 0;          // MKDD_DFF: where in the commands the call to it is

std::vector<uint8_t> g_fifo;  // bytes written to the pipe, not yet a whole command
size_t g_fifo_at = 0;

// Tags for position-matrix loads (gpu.hpp's load_position_matrix, tag_matrix_at):
// the guest's side says where in the stream of bytes sent to the decoder a load
// begins, who makes it and under which view matrix; the decoder, reaching an XF
// load at that place, hands them to the recorder with it. A ring between the two
// threads (one writer, one reader); when it is full a load goes untagged, which
// only means its draws aren't blended between frames.
uint32_t be32(const uint8_t* p);
struct MatrixTag {
    uint64_t at;  // the load command's offset in the stream
    uint32_t tag, id;
    uint32_t view;  // the number of its view matrix, in g_tag_views
    uint8_t context;
};
constexpr size_t kTagRing = 1u << 14;
MatrixTag g_tag_ring[kTagRing];
// The view matrices, each once while it stays: a race's 3,000 loads a frame are made under a handful, and with
// one in every tag the two threads passed 72 bytes a load through memory (24 now), swapped by one and compared
// by the other. A place is used again once every tag that names it has been read.
constexpr size_t kTagViews = 256;
struct TagView {
    float m[12];       // as the host has it
    uint8_t guest[48];  // as it lies in the game's memory (the writer's alone)
    uint64_t used;     // the writer's count of tags after the last that named it (the writer's alone)
};
TagView g_tag_views[kTagViews];
uint32_t g_tag_view = ~0u;     // the last one's number (the writer's; ~0: none yet)
uint32_t g_view_taken = ~0u;   // the one in g_taken_view (the reader's)
float g_taken_view[12];
// Each side's own count on cache lines of its own (128 bytes on Apple's), with what it last saw of the
// other's: for every matrix loaded each side read a line the other had just written, which on a phone's or
// a Pi's cores comes by way of the shared cache. Now only when the ring looks empty or full.
constexpr size_t kLines = 128;
struct alignas(kLines) TagSide {
    std::atomic<uint64_t> count{0};
    uint64_t other = 0;
    uint64_t bytes = 0;
    char rest[kLines - 3 * sizeof(uint64_t)] = {};
};
TagSide g_tag_writer, g_tag_reader;
std::atomic<uint64_t>&g_tags_written = g_tag_writer.count, &g_tags_read = g_tag_reader.count;
uint64_t& g_forwarded = g_tag_writer.bytes;    // bytes sent on to the decoder (the guest's side; whole bursts)
uint64_t& g_stream_base = g_tag_reader.bytes;  // the stream offset of g_fifo's first byte (the decoder's side)

// The drawing context follows the guest thread across scheduler switches.
thread_local uint8_t g_matrix_context = 0;
// `guest`: the view matrix as it lies in the game's memory.
void push_tag(uint64_t at, uint32_t tag, const uint8_t* guest, uint32_t id = 0, uint8_t context = 0) {
    const uint64_t w = g_tags_written.load(std::memory_order_relaxed);
    const auto taken = [](uint64_t wanted) {  // whether the reader has taken `wanted` tags
        if (g_tag_writer.other < wanted) g_tag_writer.other = g_tags_read.load(std::memory_order_acquire);
        return g_tag_writer.other >= wanted;
    };
    if (w >= kTagRing && !taken(w - kTagRing + 1)) return;
    if (g_tag_view == ~0u || std::memcmp(g_tag_views[g_tag_view % kTagViews].guest, guest, 48) != 0) [[unlikely]] {
        const uint32_t next = g_tag_view == ~0u - 1 ? uint32_t(0) : g_tag_view + 1;
        TagView& v = g_tag_views[next % kTagViews];
        if (!taken(v.used)) return;
        std::memcpy(v.guest, guest, 48);
        for (unsigned i = 0; i < 12; ++i) v.m[i] = std::bit_cast<float>(be32(guest + 4 * i));
        g_tag_view = next;
    }
    g_tag_views[g_tag_view % kTagViews].used = w + 1;
    MatrixTag& t = g_tag_ring[w % kTagRing];
    t.at = at, t.tag = tag, t.id = id, t.view = g_tag_view, t.context = context;
    g_tags_written.store(w + 1, std::memory_order_release);
}
// The tag for the load at stream offset `at`, if there is one (tags for places already passed are dropped).
// Copied out before the entries are handed back: with the ring full, the writer's next push_tag
// reuses the found entry at once.
bool take_tag(uint64_t at, MatrixTag& out) {
    uint64_t r = g_tags_read.load(std::memory_order_relaxed);
    // (A tag is pushed before its load's bytes are handed over: one not seen yet is there now. So the writer's
    // count is read again when the tags seen are used up, also halfway through those already passed.)
    const auto waiting = [&] {
        if (r == g_tag_reader.other) g_tag_reader.other = g_tags_written.load(std::memory_order_acquire);
        return r != g_tag_reader.other && g_tag_ring[r % kTagRing].at <= at;
    };
    if (!waiting()) return false;
    bool found = false;
    while (waiting()) {  // (two for one load: the later)
        if (g_tag_ring[r % kTagRing].at == at) out = g_tag_ring[r % kTagRing], found = true;
        ++r;
    }
    if (found && out.view != g_view_taken) {
        g_view_taken = out.view;
        std::memcpy(g_taken_view, g_tag_views[out.view % kTagViews].m, sizeof g_taken_view);
    }
    g_tags_read.store(r, std::memory_order_release);
    return found;
}

unsigned component_size(unsigned fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : 4; }  // u8/s8, u16/s16, float
unsigned index_size(unsigned how) { return how == 2 ? 1 : 2; }                  // 2 index8, 3 index16

// The size of one vertex in format `vat`, from the vertex descriptor and the
// attribute table (VertexLoaderBase::GetVertexSize's rules).
unsigned vertex_size_of(const std::array<uint32_t, 256>& cp, unsigned vat) {
    const uint32_t lo = cp[0x50], hi = cp[0x60];
    const uint32_t a = cp[0x70 + vat], b = cp[0x80 + vat], c = cp[0x90 + vat];
    unsigned size = std::popcount(lo & 0x1FFu);  // position and texture matrix indices
    auto part = [&](unsigned how, unsigned direct) { return how == 0 ? 0u : how == 1 ? direct : index_size(how); };
    size += part((lo >> 9) & 3, ((a & 1) ? 3 : 2) * component_size((a >> 1) & 7));  // position: xy or xyz
    {
        const unsigned how = (lo >> 11) & 3, nbt = (a >> 9) & 1, index3 = (a >> 31) & 1;
        if (how == 1) size += (nbt ? 9 : 3) * component_size((a >> 10) & 7);
        else if (how) size += index_size(how) * (nbt && index3 ? 3 : 1);
    }
    // 565, 888, 888x, 4444, 6666, 8888; 6 and 7, undefined, as the recorder reads them (color_size: as 8888).
    static constexpr unsigned kColor[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    size += part((lo >> 13) & 3, kColor[(a >> 14) & 7]);
    size += part((lo >> 15) & 3, kColor[(a >> 18) & 7]);
    // Texture coordinates: count bit and format for each of the eight.
    const unsigned tc_count[8] = {(a >> 21) & 1, b & 1, (b >> 9) & 1, (b >> 18) & 1, (b >> 27) & 1, (c >> 5) & 1, (c >> 14) & 1, (c >> 23) & 1};
    const unsigned tc_fmt[8] = {(a >> 22) & 7, (b >> 1) & 7, (b >> 10) & 7, (b >> 19) & 7, (b >> 28) & 7, (c >> 6) & 7, (c >> 15) & 7, (c >> 24) & 7};
    for (unsigned i = 0; i < 8; ++i) size += part((hi >> (2 * i)) & 3, (tc_count[i] ? 2 : 1) * component_size(tc_fmt[i]));
    return size;
}
// Kept for each format until a CP register changes (cp_written): a display
// list is hundreds of short primitives in one format.
uint16_t g_vertex_size[8];
uint8_t g_vertex_size_known = 0;  // a bit a format
unsigned vertex_size(unsigned vat) {
    if (!(g_vertex_size_known & (1u << vat))) g_vertex_size[vat] = uint16_t(vertex_size_of(g_cpmem, vat)), g_vertex_size_known |= uint8_t(1u << vat);
    return g_vertex_size[vat];
}
// The register a LOAD_CP_REG writes. The CP decodes only part of the address: 0x30-0x3F all write the
// matrix indices A, 0x40-0x4F B, 0x50-0x5F and 0x60-0x6F the two vertex descriptor words, and in each
// attribute table (0x70, 0x80, 0x90) the low three bits pick the format, so 0x7B writes format 3's 0x73.
// Stored at the raw address, a write through such an alias was never read and the vertex size it set
// was lost, which ends the decode at the next primitive's bytes.
constexpr uint8_t cp_register(uint8_t reg) {
    switch (reg & 0xF0u) {
    case 0x30: case 0x40: case 0x50: case 0x60: return static_cast<uint8_t>(reg & 0xF0u);
    case 0x70: case 0x80: case 0x90: return static_cast<uint8_t>((reg & 0xF0u) | (reg & 7u));
    default: return reg;
    }
}
static_assert(cp_register(0x58) == 0x50 && cp_register(0x7B) == 0x73 && cp_register(0x9F) == 0x97 && cp_register(0xA5) == 0xA5);
constexpr uint32_t cp_register_value(unsigned reg, uint32_t value) {
    return (reg & 0xF0u) == 0xB0u ? value & 0xFFu : value;  // array strides are eight-bit registers
}
uint64_t g_cp_serial = 1;  // one more at each CP register whose value changed
void cp_written() {
    ++g_cp_serial;
    g_vertex_size_known = 0;
    gx::cp_changed();
}
// One CP register changed: only what reads it is made again. The vertex sizes read the descriptors and
// the attribute tables (0x50-0x9F); the recorder's format and plan those, the matrix indices (0x30, 0x40)
// and vertex arrays 0-11 (0xA0-0xAB, 0xB0-0xBB). Arrays 12-15 hold the indexed loads' matrices, read by
// the loads themselves: a race frame changes array 12's base 600 times, between shapes of one format.
void cp_register_written(uint32_t reg) {
    ++g_cp_serial;
    if (reg == 0x50 || reg == 0x60) {
        cp_written();
    } else if (reg >= 0x70 && reg < 0xA0 && (reg & 0xF) < 8) {
        const unsigned vat = reg & 7;
        g_vertex_size_known &= uint8_t(~(1u << vat));
        gx::cp_vat_changed(vat);
    } else if (reg == 0x30 || reg == 0x40) {
        gx::cp_matrices_changed();
    } else if ((reg & 0xEF) - 0xA0 < 12) {
        gx::cp_arrays_changed();  // (the format and plan hold: only where the arrays are)
    }
}
static_assert((0xACu & 0xEF) - 0xA0 >= 12 && (0xBBu & 0xEF) - 0xA0 < 12 && (0xBCu & 0xEF) - 0xA0 >= 12 && (0xA0u & 0xEF) - 0xA0 == 0);

const bool g_trace = [] {
    const char* t = std::getenv("MKDD_TRACE");
    return t && *t && *t != '0';
}();

// The GPU reaches a draw-done or token command only after the work queued
// before it, and games rely on that: GX writes draw-done, then installs the
// callback for it. So the pixel engine's interrupts come a short GPU latency
// after the command is decoded, as timed events (Dolphin likewise schedules
// them at least 500 CPU cycles out).
constexpr uint64_t kGpuLatency = kTimerHz / 20000;  // 50 us
struct PeEvent {
    uint64_t at;
    bool finish;  // or a token
    uint16_t token;
    bool interrupt;
};
std::vector<PeEvent> g_pe_events;  // the GPU thread adds, the guest's timer polls them
std::mutex g_pe_lock;
std::atomic<uint64_t> g_pe_deadline{UINT64_MAX};  // updated under g_pe_lock

void hand_over(bool wake_now = true, Cpu* c = nullptr);
void raise_pending_pe_interrupts() {
    if (g_token_pending && (g_pe[kPeCtrl] & 1) && !g_token_raised)
        g_token_raised = true, raise_interrupt(kPeTokenIrq);
    if (g_finish_pending && (g_pe[kPeCtrl] & 2) && !g_finish_raised)
        g_finish_raised = true, raise_interrupt(kPeFinishIrq);
}

void poll_pe() {
    hand_over();  // what the guest has written reaches the GPU before the guest can wait on it
    const uint64_t deadline = g_pe_deadline.load(std::memory_order_acquire);
    if (deadline == UINT64_MAX) return;
    const uint64_t now = poll_now();
    if (deadline > now) return;
    std::lock_guard l(g_pe_lock);
    size_t pending = 0;
    uint64_t next = UINT64_MAX;
    for (const PeEvent e : g_pe_events) {
        if (e.at > now) {
            g_pe_events[pending++] = e;
            next = std::min(next, e.at);
            continue;
        }
        // Each interrupt is a level (its status bit) until GX acknowledges it, as on the console:
        // draw-dones or tokens that arrive before then make one interrupt, whose handler reads the
        // last token, not one each that all read it and call the game's callback again.
        if (e.finish) {
            g_finish_pending = true;
        } else {
            g_token = e.token;
            if (e.interrupt) g_token_pending = true;
        }
        raise_pending_pe_interrupts();
    }
    g_pe_events.resize(pending);
    g_pe_deadline.store(next, std::memory_order_release);
}
uint64_t pe_deadline() {
    return g_pe_deadline.load(std::memory_order_acquire);
}

void queue_pe_event(bool finish, uint16_t token, bool interrupt) {
    {
        std::lock_guard l(g_pe_lock);
        const uint64_t at = time_base() + kGpuLatency;
        g_pe_events.push_back({at, finish, token, interrupt});
        const uint64_t pending = g_pe_deadline.load(std::memory_order_relaxed);
        if (at < pending) g_pe_deadline.store(at, std::memory_order_release);
    }
    wake_idle();  // a guest thread may be asleep waiting for it
}

void pe_finish() {
    if (g_trace) rt::log("GPU: draw done");
    queue_pe_event(true, 0, false);
}

void pe_token(uint16_t token, bool interrupt) {
    if (g_trace) rt::log("GPU: token %04X%s", token, interrupt ? " with interrupt" : "");
    queue_pe_event(false, token, interrupt);
}

// The CPU a decoding error is reported with. On the GPU thread, none: the guest's thread runs on
// beside it, so its registers can't be read from here (and would say nothing of where the
// commands came from); the report names the GPU thread instead (rt::set_thread_role).
thread_local bool tl_gpu_thread = false;
Cpu* reported(Cpu& c) { return tl_gpu_thread ? nullptr : &c; }

// A command the GPU can't follow, from the game's data (a bad pointer, a stale list): said once for
// each kind and left out, where it stopped the game.
void skipped(unsigned kind, const char* format, ...) QILIN_PRINTF(2, 3);
void skipped(unsigned kind, const char* format, ...) {
    static std::atomic<uint32_t> said{0};
    if (said.fetch_or(1u << kind, std::memory_order_relaxed) & (1u << kind)) return;
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    rt::log("gpu: %s: left out (said once)", text);
}

void on_bp(Cpu& c, uint32_t reg, uint32_t value) {
    // A BP write is masked by the mask register (0xFE), which then resets.
    if (reg == 0xFE) {
        g_bp[0xFE] = value;
        g_bp_mask_pending = true;
        return;
    }
    const uint32_t before = g_bp[reg];
    const uint32_t mask = g_bp_mask_pending ? g_bp[0xFE] : 0xFFFFFFu;
    value = (before & ~mask) | (value & mask);
    g_bp[0xFE] = 0;
    g_bp_mask_pending = false;
    g_bp[reg] = value;
    gx::bp_written(reg, value, value != before);
    switch (reg) {
    case 0x43:                                                      // the EFB's pixel format
        if ((before & 7) != (g_bp[reg] & 7)) gx::record_pixel_format(before & 7, g_bp[reg] & 7);
        break;
    case 0x45:                                                      // draw done
        if ((value & 0xFFu) == 2) pe_finish();
        break;
    case 0x47: pe_token(static_cast<uint16_t>(value), false); break;  // token
    case 0x48: pe_token(static_cast<uint16_t>(value), true); break;   // token with interrupt
    case 0x52:                                                      // EFB copy
        if (value & (1u << 14)) {
            ++g_stats.xfb_copies, g_xfb_copied = true;
            if (g_dff_recording && dff_last_frame()) gx::mark_captured_frame();  // this copy ends the captured frame
        }
        else ++g_stats.texture_copies;
        gx::record_copy(regs(), value);
        break;
    case 0x63:                                                      // TMEM preload
        // (Textures are read from memory, never from TMEM's preloaded regions, so the preload itself is left out.)
        if (value & 0x7FFF) skipped(0, "GX preloads TMEM (BP 63 = %06X)", value);
        break;
    case 0x65: gx::record_tlut_load(regs(), value); break;          // palette load
    default: break;
    }
    (void)c;
}

enum class Commands { replay, display_list, fifo };
void decode(Cpu& c, const uint8_t* data, size_t size, size_t& used, Commands source);

void set_cp_register(uint8_t reg, uint32_t value, bool in_display_list);
void load_xf(uint32_t addr, const uint8_t* source, uint32_t count, const MatrixTag* t);
void load_indexed(uint8_t op, uint32_t v);
uint32_t be32(const uint8_t* p);

// BP registers whose write is a command or whose value isn't taken as it comes (on_bp): the pixel
// format, draw done, tokens, copies, palette loads, the texture cache's invalidation, the write mask.
constexpr bool bp_is_command(uint8_t reg) {
    constexpr uint64_t kLow = 1ull << 0x43 % 64 | 1ull << 0x45 % 64 | 1ull << 0x47 % 64 | 1ull << 0x48 % 64 | 1ull << 0x52 % 64 | 1ull << 0x63 % 64 |
                              1ull << 0x65 % 64 | 1ull << 0x66 % 64;
    return (reg >> 6 == 1 && ((kLow >> (reg & 63)) & 1) != 0) || reg == 0xFE;
}
static_assert(bp_is_command(0x43) && bp_is_command(0x66) && bp_is_command(0xFE) && !bp_is_command(0x03) && !bp_is_command(0xA5) && !bp_is_command(0x44));

// ---- lists of state alone (a material, a vertex format), as a program
// Two lists in three of a race's frame hold no primitives: 25,000 BP writes, 15,000 CP writes and
// 16,000 bytes of padding a four-view frame, nine writes in ten of the value the register has.
// Read as commands each was a trip through the decoder's loop; here the list's writes are kept in
// runs of one kind, each a header (its kind over how many) and its words:
//   kCp      two words a write: the register (its alias worked out), the value it takes
//   kBp      two words a write: the register over its 24 bits, its place in the list
//   kCommand the same, for one of bp_is_command
//   kXf      one load a run: its offset in the list, the address over the count
//   kIndexed one load a run: the opcode, its word
enum Program : uint32_t { kCp = 1, kBp, kCommand, kXf, kIndexed };
bool compile_state_list(StoredList& l) {
    // (Written in one buffer kept for it, then taken over at its size: lists whose content changes every frame are
    // compiled every frame, and each grew its own program from nothing, ten allocations for a list of 200 words.)
    static std::vector<uint32_t> out;  // (the GPU's thread alone)
    out.clear();
    // Whether the CP writes may be passed over while the registers are as the list left them: not where
    // one register takes two values on the way (each may be the array a matrix is then loaded from),
    // nor where the matrix indices are written both here and through XF's 0x1018 and 0x1019.
    l.cp_settles = false;
    bool twice = false, cp_indices = false, xf_indices = false;
    std::array<uint32_t, 256> takes{};
    std::array<bool, 256> written{};
    size_t run = 0;  // the header of the run being written
    const auto put = [&](uint32_t kind, uint32_t a, uint32_t b, bool alone) {
        if (out.empty() || alone || (out[run] >> 24) != kind) run = out.size(), out.push_back(kind << 24);
        ++out[run];
        out.push_back(a), out.push_back(b);
    };
    const uint8_t* const d = l.bytes.get();
    for (size_t used = 0; used < l.size;) {
        const uint8_t op = d[used];
        const size_t left = l.size - used;
        if (op == 0x00) {
            ++used;
            continue;
        }
        const unsigned head = head_size(op);
        if (head == 0 || op == 0x40 || op >= 0x80) return false;
        if (left < head) break;  // cut off at the list's end: the decoder passes it over
        if (op == 0x08) {
            const uint8_t reg = cp_register(d[used + 1]);
            const uint32_t value = cp_register_value(reg, be32(d + used + 2));
            put(kCp, reg, value, false);
            twice |= written[reg] && takes[reg] != value;
            written[reg] = true, takes[reg] = value;
            cp_indices |= reg == 0x30 || reg == 0x40;
            l.cp_settles = true;
        } else if (op == 0x61) {
            const uint32_t w = be32(d + used + 1);
            put(bp_is_command(uint8_t(w >> 24)) ? kCommand : kBp, w, uint32_t(used), false);
        } else if (op == 0x10) {
            const uint32_t h = be32(d + used + 1), count = ((h >> 16) & 0xF) + 1;
            if (left < 5 + 4 * count) break;
            put(kXf, uint32_t(used + 5), (h & 0xFFFF) << 8 | count, true);
            xf_indices |= (h & 0xFFFF) <= 0x1019 && (h & 0xFFFF) + count > 0x1018;
            used += 5 + 4 * count;
            continue;
        } else if (op >= 0x20 && op <= 0x38) {
            put(kIndexed, op, be32(d + used + 1), true);
        }  // (0x44, 0x48: nothing to do)
        used += head;
    }
    if (twice || (cp_indices && xf_indices)) l.cp_settles = false;
    l.program.assign(out.begin(), out.end());
    return true;
}
void run_state_list(Cpu& c, StoredList& l) {
    const uint32_t* w = l.program.data();
    const uint32_t* const end = w + l.program.size();
    // Its CP writes left everything as it is now: they are passed over.
    const bool same_cp = l.cp_after == g_cp_serial;
    while (w != end) {
        const uint32_t kind = *w >> 24, n = *w & 0xFFFFFF;
        const uint32_t* const next = w + 1 + 2 * size_t{n};
        ++w;
        switch (kind) {
        case kCp:
            if (same_cp) break;
            for (; w != next; w += 2)
                if (g_cpmem[w[0]] != w[1]) set_cp_register(uint8_t(w[0]), w[1], true);
            break;
        case kBp:
            if (g_bp_mask_pending) [[unlikely]] on_bp(c, w[0] >> 24, w[0] & 0xFFFFFF), w += 2;
            g_bp[0xFE] = 0;
            for (; w != next; w += 2) {
                const uint32_t reg = w[0] >> 24, value = w[0] & 0xFFFFFF;
                if (g_bp[reg] == value) continue;
                g_bp[reg] = value;
                g_bp_from[reg] = l.address + w[1];
                gx::bp_changed(reg, value);
            }
            break;
        case kCommand:
            for (; w != next; w += 2) {
                g_bp_from[w[0] >> 24] = l.address + w[1];
                on_bp(c, w[0] >> 24, w[0] & 0xFFFFFF);
            }
            break;
        case kXf: load_xf(w[1] >> 8, l.bytes.get() + w[0], w[1] & 0xFF, nullptr); break;
        default: load_indexed(uint8_t(w[0]), w[1]); break;
        }
        w = next;
    }
    if (l.cp_settles) l.cp_after = g_cp_serial;
}

const bool g_check_lists = [] {  // MKDD_CHECK_DECODE: the recorder checks the kept lists' vertices, this their registers
    const char* e = std::getenv("MKDD_CHECK_DECODE");
    return e && *e && *e != '0';
}();
const bool g_keep_lists = [] {  // MKDD_KEEP_LISTS=0: every list decoded command by command at every call
    const char* e = std::getenv("MKDD_KEEP_LISTS");
    return !(e && *e == '0');
}();

// MKDD_CHECK_DECODE: the registers a kept list leaves against those its commands read one by one leave.
void check_state_list(Cpu& c, StoredList& l) {
    auto cp = g_cpmem, bp = g_bp;
    auto xf = g_xf;
    bool mask = g_bp_mask_pending;
    run_state_list(c, l);
    const auto load = [&](uint32_t addr, const uint8_t* from, uint32_t count) {
        for (uint32_t i = 0; i < count && addr + i < xf.size(); ++i) {
            xf[addr + i] = be32(from + 4 * i);
            if (addr + i == 0x1018 || addr + i == 0x1019) cp[addr + i == 0x1018 ? 0x30 : 0x40] = xf[addr + i];
        }
    };
    const uint8_t* const d = l.bytes.get();
    for (size_t used = 0; used < l.size;) {
        const uint8_t op = d[used];
        size_t n = head_size(op);
        if (op == 0x10 && l.size - used >= n) n += 4u * ((d[used + 2] & 0xFu) + 1);
        if (l.size - used < n) break;
        if (op == 0x08) {
            const uint8_t reg = cp_register(d[used + 1]);
            cp[reg] = cp_register_value(reg, be32(d + used + 2));
        } else if (op == 0x61 && d[used + 1] == 0xFE) {
            bp[0xFE] = be32(d + used + 1) & 0xFFFFFF, mask = true;
        } else if (op == 0x61) {
            const uint32_t w = be32(d + used + 1), reg = w >> 24, m = mask ? bp[0xFE] : 0xFFFFFFu;
            bp[reg] = (bp[reg] & ~m) | (w & 0xFFFFFF & m), bp[0xFE] = 0, mask = false;
        } else if (op == 0x10) {
            load(be32(d + used + 1) & 0xFFFF, d + used + 5, uint32_t((n - 5) / 4));
        } else if (op >= 0x20 && op <= 0x38) {
            const uint32_t v = be32(d + used + 1), array = 12u + (op - 0x20u) / 8, words = ((v >> 12) & 15) + 1;
            const uint32_t src = (cp[0xA0 + array] + (v >> 16) * cp[0xB0 + array]) & 0x03FFFFFFu;
            if (gx::in_memory(src, 4 * words)) load(v & 0xFFF, rt::guest_ptr(0x80000000u | src), words);
        }
        used += n;
    }
    if (cp != g_cpmem || bp != g_bp || xf != g_xf || mask != g_bp_mask_pending)
        rt::fatal(nullptr, "MKDD_CHECK_DECODE: the registers after the kept display list at %08X differ", l.address);
}

// The decoder's own store, for calls that come without a kept list (list_store.hpp).
ListStore* new_list_store() {
    ListStore* const s = new ListStore;
    if (g_check_lists) s->differs = [](uint32_t address) { rt::fatal(nullptr, "MKDD_CHECK_DECODE: the display list at %08X changed without its write being seen", address); };
    return s;
}
ListStore& g_own_lists = *new_list_store();

// A list drawn or run by what is kept of it; false where it has to be decoded as it comes.
bool run_kept_list(Cpu& c, StoredList& l) {
    if (gx::g_dff_use || g_trace) return false;
    if (l.decoded < 1) return ++l.decoded, false;  // (the first time as it comes: many are called once)
    if (l.kind == StoredList::Kind::unknown) {
        const uint8_t* const d = l.bytes.get();
        size_t first = 0;
        while (first < l.size && d[first] == 0) ++first;
        if (first < l.size && d[first] >= 0x80 && d[first] < 0xC0) l.kind = StoredList::Kind::primitives;
        else l.kind = compile_state_list(l) ? StoredList::Kind::state : StoredList::Kind::other;
    }
    if (l.kind == StoredList::Kind::state) {
        if (!g_check_lists) [[likely]] {
            run_state_list(c, l);
            return true;
        }
        check_state_list(c, l);
        return true;
    }
    if (l.kind == StoredList::Kind::other) return false;
    size_t first = 0;
    while (l.bytes[first] == 0) ++first;
    const unsigned format = l.bytes[first] & 7u, vertex = vertex_size(format);
    if (g_check_lists) gx::check_kept_list(l.bytes.get(), l.size, vertex);
    gx::ListTotals totals;
    if (!gx::draw_kept_list(regs(), l.shapes, format, g_primitive_serial + 1, totals)) {
        if (!gx::draw_and_keep_list(regs(), l.shapes, l.bytes.get(), l.size, format, vertex, g_primitive_serial + 1, totals)) {
            if (++l.keep_failed == 255) l.kind = StoredList::Kind::other;
            return false;
        }
        l.keep_failed = 0;
    }
    g_primitive_serial += totals.primitives;
    g_stats.draws += totals.primitives, g_stats.vertices += totals.vertices;
    return true;
}

// `copy`: the list as it was when it was called, and `kept` its identity where the guest's side keeps it.
void call_display_list(Cpu& c, uint32_t address, uint32_t size, const uint8_t* copy, StoredList* kept) {
    // A physical address in MEM1, cached at +0x80000000. The GPU ignores the
    // top three bits, so a virtual address (GXCallDisplayList passes the
    // caller's pointer) reaches the same memory.
    const uint32_t physical = address & 0x03FFFFE0u;
    size &= ~31u;
    if (!gx::in_memory(physical, size)) {
        skipped(1, "GX display list at %08X (%u bytes) is outside MEM1", address, size);
        return;
    }
    ++g_stats.display_lists;
    if (copy) ++g_stats.display_lists_copied;
    const uint8_t* bytes = copy ? copy : rt::guest_ptr(0x80000000u | physical);
    if (g_keep_lists && size && !kept && !copy && size <= kMaxListCopy && !gx::g_dff_use)
        kept = g_own_lists.at(physical, size, bytes, [](StoredList* l) { delete l; });
    if (kept && g_keep_lists && run_kept_list(c, *kept)) return;
    size_t used = 0;
    g_dl_address = physical, g_dl_size = size, g_dl_copied = copy != nullptr;
    decode(c, bytes, size, used, Commands::display_list);
    g_dl_address = 0, g_dl_copied = false;
}

// The last primitive decoded, for bad_command: a wrong vertex size is the
// usual way the decoder loses its place.
struct LastPrimitive {
    uint8_t op = 0;
    uint32_t count = 0, size = 0, vcd_lo = 0, vcd_hi = 0, vat[3] = {};
} g_last_primitive;
// And the last CP register writes, oldest first, for the same report.
struct CpWrite {
    uint8_t reg;
    uint32_t value;
    bool in_display_list;
};
CpWrite g_cp_writes[8] = {};  // (those that changed a register: the game writes the same values again nine times in ten)
unsigned g_cp_write_count = 0;
void set_cp_register(uint8_t reg, uint32_t value, bool in_display_list) {
    g_cpmem[reg] = value;
    cp_register_written(reg);
    g_cp_writes[g_cp_write_count++ % 8] = {reg, value, in_display_list};
}

// An unknown command: what led to it, said in full the first time, and the next ones counted. (It ended the game. The
// console's GPU would hang; what is lost here is a part of one picture.)
bool g_decoder_lost = false;  // the decoder is between an unknown command and the next place that reads as commands
unsigned g_bad_commands = 0;
void bad_command(const uint8_t* base, size_t used, size_t left, bool in_display_list) {
    const uint8_t* at = base + used;
    if (++g_bad_commands > 1) {
        if (std::has_single_bit(g_bad_commands)) rt::log("GPU: unknown commands in the game's stream: %u so far (frame %u)", g_bad_commands, unsigned(frame_count()));
        return;
    }
    char before[3 * 48 + 1] = {}, bytes[3 * 16 + 1] = {};
    const size_t back = used < 48 ? used : 48;
    for (size_t i = 0; i < back; ++i) std::snprintf(before + 3 * i, 4, "%02X ", base[used - back + i]);
    for (size_t i = 0; i < left && i < 16; ++i) std::snprintf(bytes + 3 * i, 4, "%02X ", at[i]);
    char where[160] = {};
    if (in_display_list)
        std::snprintf(where, sizeof where, "at offset %zu of the display list at %08X (%u bytes%s) ", used, g_dl_address, g_dl_size,
                      !g_dl_copied ? ", read from memory"
                      : std::memcmp(base, rt::guest_ptr(0x80000000u | g_dl_address), g_dl_size) == 0
                          ? ", copied as it was called; its memory is still the same"
                          : ", copied as it was called; its memory has changed since");
    const LastPrimitive& l = g_last_primitive;
    char cp[8 * 24 + 1] = {};
    for (unsigned i = 0, n = 0; i < 8 && i < g_cp_write_count; ++i) {
        const CpWrite& w = g_cp_writes[(g_cp_write_count - std::min(g_cp_write_count, 8u) + i) % 8];
        n += static_cast<unsigned>(std::snprintf(cp + n, sizeof cp - n, "%02X=%08X%s ", w.reg, w.value, w.in_display_list ? "(DL)" : ""));
    }
    rt::log("GPU: unknown command %02X %sin frame %u (before: %s| from it: %s): %s. "
            "The last primitive: %02X, %u vertices of %u bytes (VCD %08X %08X, VAT %08X %08X %08X); the last CP registers changed: %s",
            at[0], where, unsigned(frame_count()), before, bytes,
            in_display_list ? "the rest of the list is left out" : "the picture goes on with the next commands that can be read", l.op, l.count, l.size, l.vcd_lo, l.vcd_hi,
            l.vat[0], l.vat[1], l.vat[2], cp);
}

uint32_t be32(const uint8_t* p) {  // (a load and a byte swap, which MSVC doesn't find in shifts and ors)
    uint32_t v;
    std::memcpy(&v, p, 4);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}

bool write_xf(uint32_t addr, const uint8_t* source, unsigned count) {
    if (addr >= g_xf.size()) return false;
    const size_t words = std::min<size_t>(count, g_xf.size() - addr);
    uint32_t* dst = g_xf.data() + addr;
    size_t i = 0;
    bool different = false;
    // (Four words at a time: a race's frame loads 40,000 of them, nearly all by the dozen.)
#if defined(__x86_64__) || defined(_M_X64)
    __m128i differ = _mm_setzero_si128();
    for (; i + 4 <= words; i += 4) {
        const __m128i in = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + 4 * i));
        const __m128i halves = _mm_or_si128(_mm_slli_epi16(in, 8), _mm_srli_epi16(in, 8));  // (each half's bytes, then the halves)
        const __m128i v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(halves, _MM_SHUFFLE(2, 3, 0, 1)), _MM_SHUFFLE(2, 3, 0, 1));
        auto* const to = reinterpret_cast<__m128i*>(dst + i);
        differ = _mm_or_si128(differ, _mm_xor_si128(v, _mm_loadu_si128(to)));
        _mm_storeu_si128(to, v);
    }
    different = _mm_movemask_epi8(_mm_cmpeq_epi8(differ, _mm_setzero_si128())) != 0xFFFF;
#elif defined(__aarch64__) || defined(_M_ARM64)
    uint32x4_t differ = vdupq_n_u32(0);
    for (; i + 4 <= words; i += 4) {
        const uint32x4_t v = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(source + 4 * i)));
        differ = vorrq_u32(differ, veorq_u32(v, vld1q_u32(dst + i)));
        vst1q_u32(dst + i, v);
    }
    different = vmaxvq_u32(differ) != 0;
#endif
    uint32_t changed = 0;
    for (; i < words; ++i) {
        const uint32_t word = be32(source + 4 * i);
        changed |= dst[i] ^ word;
        dst[i] = word;
    }
    return different || changed != 0;
}

// A position matrix into its slot of XF memory (most loads are one): nothing depends on whether it changed.
void write_matrix(uint32_t addr, const uint8_t* source) {
    uint32_t* const dst = g_xf.data() + addr;
#if defined(__x86_64__) || defined(_M_X64)
    for (unsigned i = 0; i < 12; i += 4) {
        const __m128i in = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + 4 * i));
        const __m128i halves = _mm_or_si128(_mm_slli_epi16(in, 8), _mm_srli_epi16(in, 8));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                         _mm_shufflehi_epi16(_mm_shufflelo_epi16(halves, _MM_SHUFFLE(2, 3, 0, 1)), _MM_SHUFFLE(2, 3, 0, 1)));
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
    for (unsigned i = 0; i < 12; i += 4) vst1q_u32(dst + i, vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(source + 4 * i))));
#else
    for (unsigned i = 0; i < 12; ++i) dst[i] = be32(source + 4 * i);
#endif
}
constexpr bool matrix_slot(uint32_t addr, uint32_t count) { return count == 12 && addr < 12 * gx::kMatrixSlots && addr % 12 == 0; }

// LOAD_XF_REG's words, with the load's tag if its maker gave one.
void load_xf(uint32_t addr, const uint8_t* source, uint32_t count, const MatrixTag* t) {
    if (matrix_slot(addr, count)) [[likely]] {
        write_matrix(addr, source);
        return gx::matrix_loaded(addr, &g_xf[addr], t ? t->tag : 0, t ? g_taken_view : nullptr, t ? t->id : 0, t ? t->context : uint8_t(0), t ? t->view + 1 : 0);
    }
    const bool changed = write_xf(addr, source, count);
    // The matrix indices, XF's 0x1018 and 0x1019, are the CP's 0x30 and 0x40 as well: a vertex
    // without indices of its own takes the last written of either (as Dolphin's XF state has it).
    for (uint32_t a = std::max(addr, 0x1018u); a < std::min(addr + count, 0x101Au); ++a) {
        const uint8_t reg = a == 0x1018 ? 0x30 : 0x40;
        if (g_cpmem[reg] != g_xf[a]) g_cpmem[reg] = g_xf[a], cp_register_written(reg);
    }
    if (changed || addr < 120) gx::xf_changed(addr, count);  // position writes replace provenance even when their bits agree
    if (addr < 120 && count == 12)  // a position matrix: with its tag, if the loader gave one
        gx::matrix_loaded(addr, &g_xf[addr], t ? t->tag : 0, t ? g_taken_view : nullptr, t ? t->id : 0, t ? t->context : uint8_t(0), t ? t->view + 1 : 0);
}

// LOAD_INDX_A-D: a matrix from CP arrays 12-15 into XF memory: index, then size - 1 and the address.
void load_indexed(uint8_t op, uint32_t v) {
    ++g_stats.indexed_loads;
    const uint32_t index = v >> 16, words = ((v >> 12) & 15) + 1, addr = v & 0xFFF;
    const unsigned array = 12u + (op - 0x20u) / 8;
    const uint32_t src = (g_cpmem[0xA0 + array] + index * g_cpmem[0xB0 + array]) & 0x03FFFFFFu;
    if (!gx::in_memory(src, 4 * words)) return skipped(2, "GX indexed load from %08X is outside MEM1", src);
    if (g_dff_recording) gx::dff_use_memory(src, 4 * words);
    if (matrix_slot(addr, words)) [[likely]] {
        write_matrix(addr, rt::guest_ptr(0x80000000u | src));
        return gx::matrix_loaded(addr, &g_xf[addr], src | 1u, nullptr);
    }
    const bool changed = write_xf(addr, rt::guest_ptr(0x80000000u | src), words);
    if (changed || addr < 120) gx::xf_changed(addr, words);
    if (addr < 120 && words == 12) gx::matrix_loaded(addr, &g_xf[addr], src | 1u, nullptr);  // tagged by where it comes from
}

// Decode whole commands from data[used..size); stop at one that isn't complete.
// ---- MKDD_DFF=<file>@<seconds>: the first whole frame after that much
// game time (or @<address>=<hex>+<seconds>: that long after the word at the address first
// holds the value, say a scene's start: 803CBDA0=8+6.5 is a race's countdown), as a Dolphin FIFO log (.dff, version 6), for Dolphin's FIFO
// player to render as the hardware would: a reference to compare our
// renderer's picture with. It holds the registers at the frame's start, the
// frame's commands from one XFB copy to the next, the console's RAM (MEM1)
// as the frame starts, and, as Dolphin's recorder does, each piece of
// memory the GPU reads (vertex arrays, textures, palettes, display lists,
// indexed loads) that changed since, at the place in the commands where it
// was read. MKDD_DFF_FRAMES=<n>: that many frames in a row, as one (for --bench-dff: what a race changes from
// frame to frame). With <file>.prims, tools/analysis/dff_cut.py cuts the frame short
// after any primitive, to see the EFB part way through.
void dff_note_memory(uint32_t physical, uint32_t size);
struct DffCapture {
    std::string path;
    double at = 0;
    // @<address>=<hex>+<seconds> instead: that long after the word at the address first holds the value (a scene's start).
    uint32_t when_address = 0, when_value = 0;
    double when_seen = -1;
    int state = 0;  // 0 waiting, 1 recording the frame, 2 written
    uint32_t frames = 1;  // still to record (MKDD_DFF_FRAMES)
    std::vector<uint8_t> bytes;
    std::array<uint32_t, 256> bp{}, cp{};
    std::vector<uint32_t> xf;
    std::vector<uint8_t> mem1;   // MEM1 as the frame starts
    std::vector<uint8_t> seen1;  // as the GPU last read it (the updates applied)
    struct Update {
        uint32_t at, address;  // where in the commands; physical
        std::vector<uint8_t> bytes;
    };
    std::vector<Update> updates;
    std::string prims;  // <file>.prims: each primitive's serial and where it is, for tools/analysis/dff_cut.py
};
DffCapture* g_dff = [] () -> DffCapture* {
    const std::string spec = qilin::utf8_path(rt::environment_path("MKDD_DFF"));
    if (spec.empty()) return nullptr;
    const auto invalid = []() -> DffCapture* {
        std::fprintf(stderr, "MKDD_DFF: invalid capture path or schedule\n");
        return nullptr;
    };
    const size_t atsign = spec.rfind('@');
    if (atsign == 0) return invalid();
    auto d = std::make_unique<DffCapture>();
    d->path = spec.substr(0, atsign);
    if (const char* n = std::getenv("MKDD_DFF_FRAMES")) d->frames = std::clamp(rt::parse_integer<uint32_t>(n, 10).value_or(1), 1u, 600u);
    if (atsign == spec.npos) return d.release();
    const std::string_view schedule = std::string_view(spec).substr(atsign + 1);
    const auto equal = schedule.find('=');
    if (equal != schedule.npos) {
        const auto address = rt::parse_integer<uint32_t>(schedule.substr(0, equal), 16);
        const auto value_and_delay = schedule.substr(equal + 1);
        const auto plus = value_and_delay.find('+');
        const auto value = rt::parse_integer<uint32_t>(value_and_delay.substr(0, plus), 16);
        const auto delay = plus == value_and_delay.npos ? std::optional<double>(0.0)
                                                       : rt::parse_finite_real(value_and_delay.substr(plus + 1));
        if (!address || !value || !delay || *delay < 0.0) return invalid();
        const uint32_t base = *address & 0xE0000000u;
        if ((base != 0x80000000u && base != 0xC0000000u) || !gx::in_memory(*address - base, 4)) return invalid();
        d->when_address = *address;
        d->when_value = *value;
        d->at = *delay;
    } else {
        const auto seconds = rt::parse_finite_real(schedule);
        if (!seconds || *seconds < 0.0) return invalid();
        d->at = *seconds;
    }
    return d.release();
}();

}  // namespace

namespace {
void watch_memory();
// A FIFO log's frame, loaded: its memory and registers put in place, its commands returned
// with where the BP and CP registers are (they're set again before each replay).
struct LoadedDff {
    struct Registers {
        uint64_t at;
        uint32_t words;
    };
    struct Update {
        uint32_t at, address, size;
        uint64_t data;
    };
    std::vector<uint8_t> file, commands;
    std::vector<Update> updates;
    Registers bp{}, cp{}, xfm{}, xfr{};
    uint32_t u32(uint64_t at) const { uint32_t v = 0; if (at <= file.size() && file.size() - at >= 4) std::memcpy(&v, file.data() + at, 4); return v; }
    uint32_t word(Registers bank, unsigned index) const { return index < bank.words ? u32(bank.at + 4ull * index) : 0; }
    void registers() const {
        for (unsigned reg = 0; reg < 256; ++reg) {
            g_bp[reg] = word(bp, reg);
            g_cpmem[reg] = cp_register_value(reg, word(cp, reg));
        }
        for (unsigned i = 0; i < 4096; ++i) g_xf[i] = word(xfm, i);
        for (unsigned i = 0; i < 88; ++i) g_xf[0x1000 + i] = word(xfr, i);
        // FIFO captures begin after a copy, with zero in the mask slot when no mask is pending.
        g_bp_mask_pending = g_bp[0xFE] != 0;
        cp_written();
    }
    void restore(const Update& update) const {
        if (update.size && gx::in_memory(update.address, update.size))
            std::memcpy(rt::guest_ptr(0x80000000u | update.address), file.data() + update.data, update.size);
    }
    // `memory`: put back as the frame begins too (24 MB; nothing need write it between two recordings
    // of a frame without updates, and writing it all empties the caches, which no game does between frames).
    size_t begin_frame(bool memory = true) const {
        registers();
        size_t i = 0;
        for (; i < updates.size() && updates[i].at == 0; ++i)
            if (memory) restore(updates[i]);
        return i;
    }
    // The same for a log drawn again: of the memory it began with only what its updates wrote over. (All 24 MB written
    // at each round had every page of it given up as one the game always writes to, and every texture and vertex
    // array read through again in every frame, which no race does.)
    size_t begin_again() const {
        registers();
        size_t first = 0;
        while (first < updates.size() && updates[first].at == 0) ++first;
        for (size_t i = first; i < updates.size(); ++i)
            for (size_t k = 0; k < first; ++k) {
                const Update &u = updates[i], &whole = updates[k];
                const uint32_t from = std::max(u.address, whole.address), to = std::min(u.address + u.size, whole.address + whole.size);
                if (from >= to) continue;
                const uint8_t* const was = file.data() + whole.data + (from - whole.address);
                uint8_t* const now = rt::guest_ptr(0x80000000u | from);
                if (std::memcmp(now, was, to - from) != 0) std::memcpy(now, was, to - from);
            }
        return first;
    }
    // `ended`: called now and then; it takes the frames made so far (a log may hold several).
    void draw_commands(Cpu& c, size_t next, const std::function<void()>& ended = {}) const {
        size_t used = 0;
        for (; next < updates.size(); ++next) {
            const auto& update = updates[next];
            decode(c, commands.data(), update.at, used, Commands::replay);
            if (ended) ended();
            if (used != update.at)
                rt::fatal(nullptr, "FIFO memory update at byte %u splits the command at byte %zu", update.at, used);
            restore(update);
            gx::new_command_batch();  // (a kept list looked at before may read what this wrote)
        }
        // (In pieces of 4 KB, each a batch as the GPU thread takes them from the pipe: between a
        // hand-over's 256 bytes and a full queue's 16 KB.)
        for (size_t to = used; to < commands.size();) {
            to = std::min(to + 4096, commands.size());
            gx::new_command_batch();
            decode(c, commands.data(), to, used, Commands::replay);
            if (ended) ended();
        }
        if (used != commands.size()) rt::fatal(nullptr, "FIFO command at byte %zu is incomplete", used);
    }
};
LoadedDff load_dff(const char* dff_path) {
    LoadedDff out;
    std::vector<uint8_t>& file = out.file;
    FILE* f = qilin::rt::open_file(qilin::native_path(dff_path), "rb");
    if (!f) rt::fatal(nullptr, "cannot open FIFO log %s", dff_path);
    uint8_t buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) file.insert(file.end(), buf, buf + n);
    const bool complete = std::feof(f) && !std::ferror(f);
    if (std::fclose(f) != 0 || !complete) rt::fatal(nullptr, "cannot finish reading FIFO log %s", dff_path);
    // Whether `size` bytes at `at` lie in the file: the log's own offsets and sizes are taken as
    // they come, and a sum of two (a damaged file's) could wrap past 2^64 to a small one.
    const auto inside = [&](uint64_t at, uint64_t size) { return at <= file.size() && size <= file.size() - at; };
    const auto u32 = [&](uint64_t at) { uint32_t v = 0; if (inside(at, 4)) std::memcpy(&v, file.data() + at, 4); return v; };
    const auto u64 = [&](uint64_t at) { uint64_t v = 0; if (inside(at, 8)) std::memcpy(&v, file.data() + at, 8); return v; };
    if (file.size() < 128 || u32(0) != 0x0d01f1f0u) rt::fatal(nullptr, "%s isn't a FIFO log", dff_path);
    const uint64_t frame_at = u64(60);
    if (!u32(68) || frame_at < 128 || !inside(frame_at, 64))
        rt::fatal(nullptr, "%s has no complete FIFO frame header", dff_path);
    const auto bank = [&](uint64_t header_at, uint32_t maximum) -> LoadedDff::Registers {
        const uint64_t at = u64(header_at);
        const uint32_t words = u32(header_at + 8);
        if (words > maximum || (words && (at < 128 || !inside(at, 4ull * words))))
            rt::fatal(nullptr, "%s has an invalid FIFO register bank at header offset %llu", dff_path,
                      static_cast<unsigned long long>(header_at));
        return {at, words};
    };
    out.bp = bank(12, 256), out.cp = bank(24, 256);
    out.xfm = bank(36, 4096), out.xfr = bank(48, 88);
    const uint64_t fifo_at = u64(frame_at), upd_at = u64(frame_at + 20);
    const uint32_t fifo_size = u32(frame_at + 8), updates = u32(frame_at + 28);
    if (fifo_at < 128 || (updates && upd_at < 128) || !inside(fifo_at, fifo_size) || !inside(upd_at, 24ull * updates))
        rt::fatal(nullptr, "%s has an invalid FIFO command or update table", dff_path);
    // Keep the initial memory and later updates at their recorded command offsets.
    for (uint32_t i = 0; i < updates; ++i) {
        const uint64_t e = upd_at + 24ull * i;
        const uint32_t at = u32(e), address = u32(e + 4), size = u32(e + 16);
        const uint64_t data = u64(e + 8);
        if (at > fifo_size || (size && data < 128) || !inside(data, size))
            rt::fatal(nullptr, "%s has an invalid FIFO memory update %u", dff_path, i + 1);
        out.updates.push_back({at, address, size, data});
    }
    const auto earlier_update = [](const LoadedDff::Update& a, const LoadedDff::Update& b) { return a.at < b.at; };
    if (!std::is_sorted(out.updates.begin(), out.updates.end(), earlier_update))
        std::stable_sort(out.updates.begin(), out.updates.end(), earlier_update);
    out.commands.assign(file.begin() + std::ptrdiff_t(fifo_at), file.begin() + std::ptrdiff_t(fifo_at + fifo_size));  // (not long: 32 bits on Windows)
    return out;
}
}  // namespace

// --render-dff: the log's frame decoded and recorded `loops` times, each frame it makes given
// to `draw` (the last loop's is the picture). It starts as Dolphin's FIFO player starts, so
// that the two pictures compare loop for loop: an empty EFB (no colour, no alpha, the far
// depth), then one clearing copy of the whole EFB under the log's own registers. The first
// loop is then a frame drawn after nothing; from the second on, a loop begins with what the
// one before left (the depth too, where the frame's last copy doesn't clear it), as the
// game's frames do.
void replay_dff(const char* dff_path, unsigned loops, const std::function<void(gx::Frame&)>& draw) {
    const LoadedDff dff = load_dff(dff_path);
    watch_memory();
    Cpu c = rt::new_cpu();
    gx::set_rendering(true);
    {
        std::vector<uint8_t> start;
        const auto bp = [&](uint32_t reg, uint32_t value) {
            const uint32_t w = (reg << 24) | (value & 0xFFFFFF);
            start.insert(start.end(), {0x61, uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)});
        };
        const auto whole_efb_clear = [&] {
            bp(0x49, 0), bp(0x4A, (527u << 10) | 639u), bp(0x4D, 0x140), bp(0x4B, 0);
            bp(0x52, (12u << 3) | (1u << 11));  // to a texture (RGBA8, at address 0), clearing
        };
        dff.registers();
        gx::state_changed();
        bp(0x41, 0x18), bp(0x40, 0x1F);                    // colour, alpha and depth all written
        bp(0x4F, 0), bp(0x50, 0), bp(0x51, 0xFFFFFF);      // with nothing, and the far depth
        whole_efb_clear();
        size_t used = 0;
        decode(c, start.data(), start.size(), used, Commands::replay);
        start.clear();
        dff.registers();
        gx::state_changed();
        whole_efb_clear();
        used = 0;
        decode(c, start.data(), start.size(), used, Commands::replay);
    }
    for (unsigned i = 0; i < loops; ++i) {
        const auto first_update = i == 0 ? dff.begin_frame() : dff.begin_again();
        gx::state_changed();
        // (As they come: a log may hold more frames than wait for one another to be drawn.)
        const auto take = [&] {
            while (auto f = gx::next_frame(0)) {
                draw(*f);
                gx::recycle_frame(std::move(f));
            }
        };
        dff.draw_commands(c, first_update, take);
        take();
    }
}

int bench_recording(const char* dff_path, unsigned times) {
    const LoadedDff dff = load_dff(dff_path);
    watch_memory();
    Cpu c = rt::new_cpu();
    gx::set_rendering(true);  // frames are queued (and taken back below), as when drawing
    std::vector<double> ms;
    std::vector<uint64_t> ticks;  // this thread's CPU time (thread_cpu_ticks), which other programs' load moves less
    uint64_t draws = 0, vertices = 0, states = 0, state_bytes = 0, hashed_before = 0, own_vertices = 0, own_indices = 0, frames = 0;
    // MKDD_CHECK_DECODE: the game writes to its memory as well. Here to the vertex arrays the frame names (their
    // first 8 bytes, so that no command is hit), some more in each frame, with what is kept checked as it is drawn.
    std::vector<uint32_t> arrays;
    if (g_check_lists)
        for (size_t at = 0; at + 6 <= dff.commands.size(); ++at)
            if (const uint32_t base = be32(&dff.commands[at + 2]); dff.commands[at] == 0x08 && dff.commands[at + 1] >= 0xA0 && dff.commands[at + 1] < 0xA8 && base && gx::in_memory(base, 8))
                arrays.push_back(base);
    uint32_t random = 1;
    for (unsigned i = 0; i < times + 5; ++i) {
        if (i == 5) hashed_before = gx::recorder_stats().hashed_bytes.load();  // five to warm the caches up, not counted
        const auto first_update = i == 0 ? dff.begin_frame() : dff.begin_again();
        gx::state_changed();
        for (unsigned k = 0; k < i % 8 && !arrays.empty(); ++k) {
            random = random * 1664525u + 1013904223u;
            *rt::guest_ptr(0x80000000u + arrays[(random >> 8) % arrays.size()] + (random >> 29)) ^= 1;
        }
        const uint64_t c0 = mkdd::thread_cpu_ticks(), t0 = gx::now_ns();
        const auto take = [&] {
            while (auto f = gx::next_frame(0)) {
                if (i >= 5) {
                    draws += f->draws.size(), vertices += f->vertices.size() + f->small.size() + f->tiny.size(), states += f->states.size();
                    state_bytes += f->states.blocks() * gx::States::kBlock, ++frames;
                    own_vertices += f->vertices.size() * sizeof(gx::Vertex) + f->small.size() * sizeof(gx::SmallVertex) + f->tiny.size() * sizeof(gx::TinyVertex);
                    own_indices += f->indices.size() * 4;
                }
                gx::recycle_frame(std::move(f));
            }
        };
        dff.draw_commands(c, first_update, take);
        const uint64_t t1 = gx::now_ns(), c1 = mkdd::thread_cpu_ticks();
        take();
        if (i >= 5) ms.push_back(double(t1 - t0) / 1e6), ticks.push_back(c1 - c0);
    }
    if (const uint64_t n = std::max<uint64_t>(1, frames / times); n > 1) {  // (a log of several frames: the times are one frame's too)
        std::printf("%llu frames in the log\n", static_cast<unsigned long long>(n));
        for (double& v : ms) v /= double(n);
        for (uint64_t& v : ticks) v /= n;
    }
    frames = std::max<uint64_t>(1, frames);
    std::sort(ms.begin(), ms.end());
    std::sort(ticks.begin(), ticks.end());
    double sum = 0;
    for (double v : ms) sum += v;
    std::printf("recording %s, %u times: median %.3f ms, fastest %.3f, slowest %.3f, mean %.3f; "
                "%llu draws, %llu vertices and %llu states (%llu KB) a frame, %llu KB of textures checked\n",
                dff_path, times, ms[ms.size() / 2], ms.front(), ms.back(), sum / double(ms.size()),
                static_cast<unsigned long long>(draws / frames), static_cast<unsigned long long>(vertices / frames),
                static_cast<unsigned long long>(states / frames), static_cast<unsigned long long>(state_bytes / frames / 1024),
                static_cast<unsigned long long>((gx::recorder_stats().hashed_bytes.load() - hashed_before) / frames / 1024));
    std::printf("a frame's own geometry (what isn't kept for all frames): %.1f KB of vertices, %.1f KB of indices\n", double(own_vertices) / double(frames) / 1024,
                double(own_indices) / double(frames) / 1024);
    if (memory_watched()) {
        const WatchCounts w = watch_counts();
        std::printf("memory: %llu pages watched, %llu opened by a write, %llu calls to watch some\n", static_cast<unsigned long long>(w.closed_pages),
                    static_cast<unsigned long long>(w.faults), static_cast<unsigned long long>(w.closes));
    }
    // (The quarter and median of the CPU time: on a busy machine the clock's times spread with others' load.)
    std::printf("recording thread's CPU time: median %.3f M%s, lower quarter %.3f M, fastest %.3f M\n", double(ticks[ticks.size() / 2]) / 1e6,
                mkdd::thread_cpu_unit(), double(ticks[ticks.size() / 4]) / 1e6, double(ticks.front()) / 1e6);
    return 0;
}

namespace {

bool dff_write_fifo(const DffCapture& d, FILE* f) {
    auto u32le = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u64le = [&](uint64_t v) { std::fwrite(&v, 8, 1, f); };
    auto u8s = [&](uint8_t v, int n) { for (int i = 0; i < n; ++i) std::fputc(v, f); };
    constexpr uint32_t kMem1 = gx::kMem1Size, kTex = 1u << 20;
    // Layout: header (128), the frame (64), BP, CP, XF memory, XF registers,
    // TMEM, the commands, the updates (24 each, MEM1 first), MEM1.
    const uint64_t frame_at = 128, bp_at = frame_at + 64, cp_at = bp_at + 1024, xfm_at = cp_at + 1024,
                   xfr_at = xfm_at + 4096 * 4, tex_at = xfr_at + 88 * 4, fifo_at = tex_at + kTex,
                   upd_at = fifo_at + d.bytes.size(), mem1_at = upd_at + 24 * (1 + d.updates.size());
    u32le(0x0d01f1f0), u32le(6), u32le(1);                    // id, version, loader version
    u64le(bp_at), u32le(256), u64le(cp_at), u32le(256);
    u64le(xfm_at), u32le(4096), u64le(xfr_at), u32le(88);
    u64le(frame_at), u32le(1), u32le(0);                      // one frame; flags: a GameCube's (bit 0 would say Wii)
    u64le(tex_at), u32le(kTex), u32le(kMem1), u32le(0);       // no MEM2
    {  // the game's ID: the running build's (builds.hpp; none chosen, as in a test: GM4E01)
        char id[8] = {'G', 'M', '4', 'E', '0', '1', 0, 0};
        if (const qilin::Build* b = qilin::running_build(); b && b->disc_id.size() == 6) std::memcpy(id, b->disc_id.data(), 6);
        std::fwrite(id, 1, 8, f);
    }
    u8s(0, 24);
    // The FIFO the player streams the commands through: the game's own, as it was when a burst
    // last went to the GPU. (Not the PI's registers as they are now: while the game builds a
    // display list they point the pipe at the list's buffer, base 0, and a player given that
    // has no FIFO to stream through; one capture in a few caught the game there.)
    const uint64_t fifo_range = g_gp_fifo_range.load(std::memory_order_relaxed);
    const uint32_t fifo_base = uint32_t(fifo_range >> 32), fifo_end = uint32_t(fifo_range);
    u64le(fifo_at), u32le(uint32_t(d.bytes.size())), u32le(fifo_base), u32le(fifo_end), u64le(upd_at),
        u32le(uint32_t(1 + d.updates.size())), u8s(0, 32);
    for (uint32_t v : d.bp) u32le(v);
    for (uint32_t v : d.cp) u32le(v);
    for (int i = 0; i < 4096; ++i) u32le(d.xf[size_t(i)]);
    for (int i = 0; i < 88; ++i) u32le(d.xf[0x1000 + size_t(i)]);
    static constexpr std::array<uint8_t, 4096> zeroes{};
    for (size_t written = 0; written < kTex; written += zeroes.size()) {
        if (std::fwrite(zeroes.data(), 1, zeroes.size(), f) != zeroes.size()) return false;
    }
    std::fwrite(d.bytes.data(), 1, d.bytes.size(), f);
    u32le(0), u32le(0x00000000u), u64le(mem1_at), u32le(kMem1), std::fputc(4, f), u8s(0, 3);  // MEM1, at the first command
    uint64_t data_at = mem1_at + kMem1;
    for (const auto& u : d.updates) {  // what the GPU read that had changed: type 4, "vertex array"
        u32le(u.at), u32le(u.address), u64le(data_at), u32le(uint32_t(u.bytes.size())), std::fputc(4, f), u8s(0, 3);
        data_at += u.bytes.size();
    }
    std::fwrite(d.mem1.data(), 1, kMem1, f);
    for (const auto& u : d.updates) std::fwrite(u.bytes.data(), 1, u.bytes.size(), f);
    return !std::ferror(f);
}

void dff_write(const DffCapture& d) {
    std::error_code error;
    if (!rt::write_stream_atomically(qilin::native_path(d.path), [&](FILE* f) { return dff_write_fifo(d, f); }, &error))
        rt::fatal(nullptr, "MKDD_DFF: can't publish %s: %s", d.path.c_str(), error.message().c_str());
    size_t updated = 0;
    for (const auto& u : d.updates) updated += u.bytes.size();
    rt::log("MKDD_DFF: wrote %s (%llu bytes of commands; %llu memory updates, %llu bytes)", d.path.c_str(),
            static_cast<unsigned long long>(d.bytes.size()), static_cast<unsigned long long>(d.updates.size()),
            static_cast<unsigned long long>(updated));
    // Expose the primitive index only when both it and the FIFO have been
    // written, so capture tools can use the index as a completion marker.
    char trailer[96];
    std::snprintf(trailer, sizeof trailer, "xfb %06X %06X %06X %06X %06X %06X\n",
                  g_bp[0x49], g_bp[0x4A], g_bp[0x4B], g_bp[0x4D], g_bp[0x4E], g_bp[0x52]);
    const std::string index = "# serial kind(fifo: offset in the commands; dl: physical address) location size\n" + d.prims + trailer;
    const auto index_path = qilin::native_path(d.path + ".prims");
    std::error_code index_error;
    if (!rt::write_file_atomically(index_path, index, &index_error))
        rt::log("MKDD_DFF: can't publish %s.prims: %s", d.path.c_str(), index_error.message().c_str());
}

bool dff_last_frame() { return g_dff->frames <= 1; }

// After each top-level command: record it while the frame is being captured;
// at an XFB copy, start or finish.
void dff_after(const uint8_t* p, size_t n) {
    DffCapture& d = *g_dff;
    if (d.state == 1) d.bytes.insert(d.bytes.end(), p, p + n);
    if (!g_xfb_copied) return;
    g_xfb_copied = false;
    if (d.when_address && d.when_seen < 0 && rt::peek32(d.when_address) == d.when_value) d.when_seen = frame_count() / 60.0;
    if (d.state == 0 && (!d.when_address || d.when_seen >= 0) && frame_count() / 60.0 >= d.at + std::max(d.when_seen, 0.0)) {
        d.bp = g_bp, d.cp = g_cpmem, d.xf = g_xf;
        const auto* m1 = static_cast<const uint8_t*>(rt::guest_ptr(0x80000000u));
        d.mem1.assign(m1, m1 + gx::kMem1Size);
        d.seen1 = d.mem1;
        // The commands begin with the TEV colour registers and konstants, both kinds (BP memory
        // holds one per address): a replay then has every one the frame's draws may read.
        uint32_t tev[16];
        gx::tev_register_writes(regs(), tev);
        for (uint32_t w : tev) {
            const uint8_t cmd[5] = {0x61, uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)};
            d.bytes.insert(d.bytes.end(), cmd, cmd + 5);
        }
        d.state = 1;
        g_dff_recording = gx::g_dff_use = true;
        gx::g_dff_use_hook = dff_note_memory;
    } else if (d.state == 1 && --d.frames == 0) {
        dff_write(d);
        d.state = 2;
        g_dff_recording = gx::g_dff_use = false;
        gx::g_dff_use_hook = nullptr;
        d.mem1 = d.seen1 = {};
    }
}

void decode(Cpu& c, const uint8_t* data, size_t size, size_t& used, Commands source) {
    const bool in_display_list = source == Commands::display_list;
    // After an unknown command: on to the next place that reads as commands, or false if it isn't here yet.
    const auto found_place = [&] {
        const Seek next = seek_commands(data + used, size - used, [](unsigned format) { return vertex_size(format); }, gx::in_memory);
        used += next.pass;
        g_decoder_lost = !next.found;
        return next.found;
    };
    if (g_decoder_lost && !in_display_list && !found_place()) [[unlikely]] return;
    while (used < size) {
        const uint8_t* p = data + used;
        const size_t left = size - used;
        const uint8_t op = p[0];
        size_t n;
        // By the opcode's top five bits: one jump through a table instead of a chain of compares (a race
        // frame: 34,000 BP writes, 28,000 primitives, 21,000 CP writes, 9,000 XF loads, 2,000 NOP runs).
        switch (op >> 3) {
        case 0x00 >> 3:  // NOPs, in a run (display lists are padded to 32 bytes with them)
            if (op != 0x00) [[unlikely]] goto unknown;
            n = 1;
            while (n < left && p[n] == 0x00) ++n;
            break;
        case 0x08 >> 3: {  // LOAD_CP_REG: register, value
            if (op != 0x08) [[unlikely]] goto unknown;
            if (left < 6) return;
            const uint32_t v = be32(p + 2);
            // Vertex formats and arrays: read by each primitive, not part of a draw's state. (The game writes
            // the same values again nine times in ten.)
            const uint8_t reg = cp_register(p[1]);
            if (reg != p[1]) [[unlikely]] {
                static std::atomic<bool> told{false};
                if (!told.exchange(true)) rt::log("GPU: CP register %02X written through its alias %02X (and perhaps others; told once)", reg, p[1]);
            }
            const uint32_t effective = cp_register_value(reg, v);
            if (g_cpmem[reg] != effective) set_cp_register(reg, effective, in_display_list);
            n = 6;
            break;
        }
        case 0x10 >> 3: {  // LOAD_XF_REG: (count - 1) << 16 | address, then the values
            if (op != 0x10) [[unlikely]] goto unknown;
            if (left < 5) return;
            const uint32_t h = be32(p + 1), count = ((h >> 16) & 0xF) + 1, addr = h & 0xFFFF;
            if (left < 5 + 4 * count) return;
            MatrixTag tag;
            const bool tagged = addr < 120 && count == 12 && source == Commands::fifo && take_tag(g_stream_base + used, tag);
            load_xf(addr, p + 5, count, tagged ? &tag : nullptr);
            n = 5 + 4 * count;
            break;
        }
        case 0x20 >> 3: case 0x28 >> 3: case 0x30 >> 3: case 0x38 >> 3: {  // LOAD_INDX_A-D
            if (op & 7) [[unlikely]] goto unknown;
            if (left < 5) return;
            load_indexed(op, be32(p + 1));
            n = 5;
            break;
        }
        case 0x40 >> 3:  // CALL_DL: address, size; 0x44: metrics
            if (op == 0x44) {
                n = 1;
                break;
            }
            if (op != 0x40) [[unlikely]] goto unknown;
            if (left < 9) return;
            if (in_display_list) {  // (the command processor doesn't nest display lists: the call is passed over)
                skipped(3, "a GX display list calls another display list (at %08X)", unsigned(be32(p + 1)));
                n = 9;
                break;
            }
            if (g_dff_recording) {
                char line[96];
                g_dl_call_at = g_dff->bytes.size();
                std::snprintf(line, sizeof line, "call fifo %llu %08X %u\n", static_cast<unsigned long long>(g_dff->bytes.size()),
                              unsigned(be32(p + 1) & 0x03FFFFE0u), unsigned(be32(p + 5) & ~31u));
                g_dff->prims += line;
                gx::dff_use_memory(be32(p + 1) & 0x03FFFFE0u, be32(p + 5) & ~31u);
            }
            {
                const uint32_t list = be32(p + 1), list_size = be32(p + 5);
                StoredList* kept = nullptr;
                const uint8_t* copy = source == Commands::fifo ? copied_list(g_stream_base + used, list & 0x03FFFFE0u, list_size & ~31u, kept) : nullptr;
                call_display_list(c, list, list_size, copy, kept);
            }
            n = 9;
            break;
        case 0x48 >> 3:  // invalidate the vertex cache
            if (op != 0x48) [[unlikely]] goto unknown;
            n = 1;
            break;
        case 0x60 >> 3:  // LOAD_BP_REG: register in the top byte, 24-bit value
            if (op != 0x61) [[unlikely]] goto unknown;
            if (left < 5) return;
            // (They come in runs: the next is taken here, without the jump above. MKDD_DFF looks after each.)
            for (n = 0;;) {
                const uint8_t reg = p[n + 1];
                const uint32_t value = be32(p + n + 1) & 0xFFFFFFu;
                g_bp_from[reg] = in_display_list ? g_dl_address + uint32_t(used + n) : 0;
                if (bp_is_command(reg) || g_bp_mask_pending) {
                    on_bp(c, reg, value);
                } else {  // (most of the 9,000 a race's frame has among its commands: often the value it holds)
                    g_bp[0xFE] = 0;
                    if (g_bp[reg] != value) g_bp[reg] = value, gx::bp_changed(reg, value);
                }
                n += 5;
                if (left - n < 5 || p[n] != 0x61 || g_dff) break;
            }
            break;
        case 0x80 >> 3: case 0x88 >> 3: case 0x90 >> 3: case 0x98 >> 3:
        case 0xA0 >> 3: case 0xA8 >> 3: case 0xB0 >> 3: case 0xB8 >> 3: {  // a primitive: count, then the vertices
            if (left < 3) return;
            const uint32_t count = uint32_t{p[1]} << 8 | p[2];
            const unsigned vertex = vertex_size(op & 7);
            const size_t bytes = size_t{count} * vertex;
            if (g_trace && !in_display_list && used == 0) [[unlikely]]
                rt::log("GPU: primitive %02X, %u vertices of %u bytes (VCD %08X %08X, VAT %08X %08X %08X)", op, count,
                        vertex, g_cpmem[0x50], g_cpmem[0x60], g_cpmem[0x70 + (op & 7)], g_cpmem[0x80 + (op & 7)],
                        g_cpmem[0x90 + (op & 7)]);
            if (left < 3 + bytes) return;
            g_last_primitive = {op, count, vertex, g_cpmem[0x50], g_cpmem[0x60],
                                {g_cpmem[0x70 + (op & 7)], g_cpmem[0x80 + (op & 7)], g_cpmem[0x90 + (op & 7)]}};
            ++g_primitive_serial;
            if (g_dff_recording) [[unlikely]] {
                char line[96];
                if (in_display_list)
                    std::snprintf(line, sizeof line, "%u dl %08X %llu %llu\n", g_primitive_serial, unsigned(g_dl_address + used),
                                  static_cast<unsigned long long>(3 + bytes), static_cast<unsigned long long>(g_dl_call_at));
                else
                    std::snprintf(line, sizeof line, "%u fifo %llu %llu\n", g_primitive_serial,
                                  static_cast<unsigned long long>(g_dff->bytes.size()), static_cast<unsigned long long>(3 + bytes));
                g_dff->prims += line;
            }
            gx::record_primitive(regs(), op, p + 3, count, g_primitive_serial);
            ++g_stats.draws;
            g_stats.vertices += count;
            n = 3 + bytes;
            break;
        }
        default: goto unknown;
        }
        used += n;
        if (g_dff && !in_display_list && g_dff->state < 2) dff_after(p, n);
        continue;
    unknown:
        bad_command(data, used, left, in_display_list);
        if (in_display_list) return;  // (the list's length is the caller's: the commands after the call are as ever)
        if (!found_place()) return;
    }
}

// The write-gather pipe collects 32 bytes before it sends them on, so the GPU
// sees a command only once a burst is full. Timing depends on that: GX writes
// a draw-done command, installs the callback for it and only then flushes
// (GXFlush pads the pipe with 32 bytes of NOPs).
// They are gathered where they will be handed over from, burst after burst (rt::g_pipe_at is the next byte's
// place): whatever sends them on takes the whole ones alone. The guest's side: only one guest thread runs at
// a time.
constexpr size_t kHandOver = 1024;
constexpr size_t kWorthWaking = 8u << 10;  // (hand_over)
size_t g_hand_at = kHandOver;  // the bytes gathered that go to the GPU thread; more while it sleeps and wouldn't be woken for them
const bool g_gpu_threaded = [] {  // MKDD_GPU_THREAD=0: no (gpu_thread, below)
    const char* e = std::getenv("MKDD_GPU_THREAD");
    return !(e && *e == '0');
}();
uint8_t g_pipe[kWorthWaking + 8];  // (a store that straddles two bursts ends past the last)
size_t gathered() { return static_cast<size_t>(rt::g_pipe_at - g_pipe); }
size_t whole_bursts() { return gathered() & ~size_t{31}; }
size_t g_scanned = 0;      // of the whole ones, what the scan below has read
bool g_call_near = false;  // a display list call may be among the bytes not yet read: looked at as its burst fills
bool linked();
// How far the stores go by themselves (cpu.hpp's write_slow): to the end of the burst where each has to be
// looked at as it fills, else to the end of the buffer.
void set_room() {
    const bool each = g_call_near || !linked() || !g_gpu_threaded;
    rt::g_pipe_end = g_pipe + (each ? whole_bursts() + 32 : g_hand_at);
}
// The whole bursts are done with: what is gathered of the next moves to the front.
void take_whole() {
    const size_t whole = whole_bursts(), have = gathered() - whole;
    std::memmove(g_pipe, g_pipe + whole, have);
    rt::g_pipe_at = g_pipe + have;
    g_scanned = 0;
    set_room();
}

void room_full(Cpu& c);

// Writes to the game's memory told by the processor (memory_watch.hpp), so that what is kept needn't be read again to
// know it is the same. MKDD_MEMORY_WATCH=0: compared, all of it. (Comparing reads some 4 MB a four-view frame: 1.3 of
// textures, 1.3 of lists and arrays beside their kept copies; a Raspberry Pi 4 has 3 to 4 GB a second for everything.)
void watch_memory() {
    const char* e = std::getenv("MKDD_MEMORY_WATCH");
    if (e && *e == '0') return;
    // (Not where the program's own handler isn't the one asked first: iOS.)
    if (!rt::on_memory_fault(watch_fault) || !start_memory_watch(rt::guest_ptr(0x80000000u), gx::kMem1Size, true)) rt::log("GPU: writes to the game's memory can't be told here; what is kept is compared");
}

// ---- display lists copied as they're called (the guest's side)
// The GPU thread reads a display list when it reaches the call to it, which can be a frame's
// commands after the game sent it (while it waits for the renderer to take a frame). By then the
// game may have freed the list, and its heap cleared or reused the memory: the decoder then read
// bytes that weren't commands and stopped ("unknown command"), or drew the wrong thing. The
// console's GPU reads a list a few commands after the call. So the guest's side follows the
// commands it sends, only as far as their lengths (the vertex formats, as the FIFO and the lists
// set them), and copies each list called as the call goes; the decoder reads the copy. (J3D
// builds its lists in memory itself, with no GXBeginDisplayList for the GPU to catch up at.)
// MKDD_GPU_COPY_LISTS=0 reads them from memory as before.
// (The lengths as command_scan.hpp has them; the scan takes a command from the burst where it
// lies, and gathers only one cut off at a burst's end: a byte at a time, it was 7.5% of the
// game's thread in a race, 2026-12-24.)
struct ListScan : CommandScan<ListScan> {
    std::array<uint32_t, 256> cp{};  // the CP registers as the commands sent so far set them
    uint8_t known = 0;        // a bit a vertex format whose size is in sizes[]
    unsigned sizes[8] = {};
    uint64_t serial = 1;      // one more at each register whose value changed
    void set_cp(uint8_t written, uint32_t value) {  // (as the decoder's LOAD_CP_REG; an array stride's 8 bits don't size a vertex)
        const uint8_t reg = cp_register(written);
        if (cp[reg] == value) return;
        cp[reg] = value;
        ++serial;
        if (reg == 0x50 || reg == 0x60) known = 0;
        else if (reg >= 0x70 && reg < 0xA0 && (reg & 0xF) < 8) known = static_cast<uint8_t>(known & ~(1u << (reg & 7u)));
    }
    unsigned vertex(unsigned vat) {  // (as vertex_size, from this one's registers)
        if (!(known & (1u << vat))) sizes[vat] = vertex_size_of(cp, vat), known = static_cast<uint8_t>(known | (1u << vat));
        return sizes[vat];
    }
    void walk_list(const uint8_t* d, size_t size, StoredList* kept = nullptr);
    void pass_list(StoredList& l);
    void called(uint64_t call_at, uint32_t address, uint32_t size);
};
ListScan g_scan;
const bool g_copy_lists = [] {
    const char* e = std::getenv("MKDD_GPU_COPY_LISTS");
    return !(e && *e == '0');
}();
std::vector<ListCopy> g_lists_out;  // copies made since the last hand_over
std::vector<uint8_t> g_list_bytes_out;
std::vector<ListCopy> g_lists_in;   // handed over with the bursts, not yet taken (under g_gpu_lock)
std::vector<uint8_t> g_list_bytes_in;
// The lists the guest's side keeps, and those it no longer names in calls to come: freed by the GPU
// thread once it has decoded what was sent before (their shapes are its own).
ListStore& g_lists = *new_list_store();
std::vector<StoredList*> g_retired_out, g_retired_in;
void free_lists(std::vector<StoredList*>& lists) {
    for (StoredList* l : lists) delete l;
    lists.clear();
}

// A list's commands, as the decoder takes them: a command cut off at its end ends it (a call in
// one stops the decoder, which this passes over).
// `kept`: what it finds is noted there, for the list's next calls (pass_list).
void ListScan::walk_list(const uint8_t* d, size_t size, StoredList* kept) {
    if (kept) kept->scanned = false, kept->scan_mixed = false, kept->scan_formats = 0, kept->scan_cp.clear(), kept->scan_after = 0;
    for (size_t used = 0; used < size;) {
        const uint8_t op = d[used];
        const size_t left = size - used, h = head_size(op);
        if (h == 0) return;  // (an unknown command: the decoder leaves the rest of the list out too)
        if (left < h) return;
        size_t n = h;
        if (op == 0x10) n += 4u * ((d[used + 2] & 0xFu) + 1);
        else if (op >= 0x80) n += size_t{static_cast<uint32_t>(d[used + 1] << 8 | d[used + 2])} * vertex(op & 7);
        if (left < n) return;
        if (op == 0x08) set_cp(d[used + 1], be32(d + used + 2));
        if (kept) {
            if (op == 0x08) kept->scan_cp.push_back({d[used + 1], be32(d + used + 2)});
            else if (op >= 0x80) kept->scan_formats |= uint8_t(1u << (op & 7)), kept->scan_sizes[op & 7] = vertex(op & 7);
        }
        used += n;
    }
    if (kept) {
        kept->scanned = true;
        kept->scan_mixed = kept->scan_formats && !kept->scan_cp.empty();
        kept->scan_after = serial;
    }
}

// A kept list called again: what walking it did, without walking it. Its commands' lengths hold as
// long as its primitives' vertices have the sizes they had; its CP writes are done again from the
// notes, or not even that where none could change anything (a vertex format set again and again).
void ListScan::pass_list(StoredList& l) {
    bool same = l.scanned && !l.scan_mixed;
    for (unsigned f = l.scan_formats; same && f; f &= f - 1) {
        const unsigned vat = unsigned(std::countr_zero(f));
        same = vertex(vat) == l.scan_sizes[vat];
    }
    if (!same) return walk_list(l.bytes.get(), l.size, &l);
    if (l.scan_cp.empty() || l.scan_after == serial) return;
    for (const StoredList::CpWrite& w : l.scan_cp) set_cp(w.reg, w.value);
    l.scan_after = serial;
}

void ListScan::called(uint64_t call_at, uint32_t address, uint32_t size) {
    const uint32_t physical = address & 0x03FFFFE0u;
    size &= ~31u;
    if (!gx::in_memory(physical, size)) return;  // (the decoder passes over the call)
    const uint8_t* list = rt::guest_ptr(0x80000000u | physical);
    if (g_keep_lists && size && size <= kMaxListCopy) {
        if (StoredList* const l = g_lists.at(physical, size, list, [](StoredList* old) { g_retired_out.push_back(old); })) {
            g_lists_out.push_back({call_at, physical, size, 0, l});
            pass_list(*l);
            return;
        }
    }
    if (size <= kMaxListCopy) {
        g_lists_out.push_back({call_at, physical, size, g_list_bytes_out.size(), nullptr});
        g_list_bytes_out.insert(g_list_bytes_out.end(), list, list + size);
    }
    walk_list(list, size);
}
// The whole bursts not yet read, by the scan. (Together, where it was one at a time: a call is known by its
// first byte as it is stored, and only then does its burst have to be read as soon as it is full.)
// `all`: they are about to go. Else a command cut off at their end is left for the next time, when it is whole.
void scan_bursts(bool all) {
    const size_t whole = whole_bursts();
    if (whole == g_scanned) return;
    g_scanned += g_copy_lists ? g_scan.feed(g_pipe + g_scanned, whole - g_scanned, all) : whole - g_scanned;
    // (A call cut off at the last one's end is in the next; and one may be in what is gathered of it.)
    g_call_near = (g_scan.have && g_scan.head[0] == 0x40) || (g_scanned != whole && g_pipe[g_scanned] == 0x40) || (g_call_near && gathered() != whole);
}
void consume(Cpu& c, const uint8_t* bytes, size_t n, size_t room = 0);
void rejoin_scan();

// The GPU thread (v0.17.0): the guest's thread only queues the pipe's bursts;
// this one decodes and records them, as the console's GPU works beside its
// CPU. It reaches draw-done and token commands when it gets to them, and the
// guest learns of them then, as on the hardware. Memory it reads (display
// lists, vertex arrays, textures) is read when it gets there too, which games
// allow for: they sync with the GPU before reusing it. MKDD_GPU_THREAD=0
// decodes on the guest's thread (g_gpu_threaded, above).
// Bytes queued before the guest waits. Small, as the hardware's lag is: with
// 1 MB the decoder fell whole draws behind and read vertex arrays and
// matrices the game had already rewritten (corrupt fights); at 16 KB it trails
// by a few draws, which the game allows for. Measured since (2026-11-21, 7,800
// frames, fights among them): when the decoder reaches a frame's draw-done the
// game has written at most 359 bytes past it, state and no draws, so it waits
// there every frame before sending the next one's; and no captured frame reads
// any memory twice with different contents. Within a frame the lag is then
// harmless, and the bound stays as the margin it was chosen for.
constexpr size_t kMaxIncoming = 16u << 10;
// Never destroyed: the GPU thread is detached and may still be waiting on them
// when static destructors run at exit, and glibc's pthread_cond_destroy blocks
// while a thread waits (CI's Linux runs hung there; Windows doesn't block).
std::mutex& g_gpu_lock = *new std::mutex;
std::condition_variable& g_gpu_cv = *new std::condition_variable;
bool g_gpu_busy = false;  // the GPU thread is decoding a batch (under g_gpu_lock)
std::atomic<uint64_t> g_fifo_wait_ns{0};
// Bursts not yet decoded, after room for the start of a command that the batch before was cut off in: nearly every
// batch is, and each was then copied behind those few bytes to have the command whole.
constexpr size_t kCutRoom = 4096;
std::vector<uint8_t> g_incoming(kCutRoom);
size_t incoming() { return g_incoming.size() - kCutRoom; }
std::mutex g_stats_lock;
Stats g_stats_seen;  // g_stats as of the last batch, for other threads

void pipe_write(Cpu& c, uint32_t value, unsigned size) {
    const uint32_t be = std::byteswap(value << (8 * (4 - size)));
    std::memcpy(rt::g_pipe_at, &be, 4);  // (past the store's own bytes: room for the next)
    rt::g_pipe_at += size;
    if (size == 1 && (value & 0xFFu) == 0x40u) g_call_near = true;  // (a display list call, or a byte of data like one)
    if (rt::g_pipe_at >= rt::g_pipe_end) room_full(c);
    else if (g_call_near) set_room();
}
// Bytes in a row, as so many stores.
void pipe_bytes(Cpu& c, const uint8_t* from, size_t n) {
    while (n) {
        const size_t k = std::min(n, static_cast<size_t>(rt::g_pipe_end - rt::g_pipe_at));
        std::memcpy(rt::g_pipe_at, from, k);
        rt::g_pipe_at += k, from += k, n -= k;
        if (rt::g_pipe_at == rt::g_pipe_end) room_full(c);
    }
}

// Bit 26 of the PI's write pointer is its wrap flag (GXSetCPUFifo clears it,
// __GXSaveCPUFifoAux masks it off), never an address bit.
constexpr uint32_t kFifoWrapped = 0x04000000u;  // (kFifoAddress is with the PI's registers)
constexpr unsigned kCpControl = 0x02 / 2, kCpWriteLo = 0x34 / 2, kCpWriteHi = 0x36 / 2;

// The CPU FIFO's write pointer after a burst at `pointer`: it wraps after the
// block at the end pointer, and only there (as Dolphin's GPFifo).
constexpr uint32_t next_write_pointer(uint32_t pointer, uint32_t base, uint32_t end) {
    const uint32_t w = pointer & kFifoAddress;
    return w == end ? base | kFifoWrapped : (w + 32) | (pointer & kFifoWrapped);
}
static_assert(next_write_pointer(0x00100000u, 0x00100000u, 0x00100FE0u) == 0x00100020u);
static_assert(next_write_pointer(0x00100FC0u | kFifoWrapped, 0x00100000u, 0x00100FE0u) == (0x00100FE0u | kFifoWrapped));
static_assert(next_write_pointer(0x00100FE0u, 0x00100000u, 0x00100FE0u) == (0x00100000u | kFifoWrapped));  // the end block, then wrap

// CP control bit 4 links the command processor to the CPU's FIFO: then the
// GPU reads what the pipe writes. Unlinked (a CPU FIFO that isn't the GP's:
// this game's SDK has no GXBeginDisplayList, J3D builds its lists in memory
// itself, but GXSetCPUFifo allows it), the bursts go to memory only.
bool linked() { return (g_cp[kCpControl] & 0x10) != 0; }

// The whole bursts gathered go to memory at the PI's write pointer, which wraps at the end, and count as
// sent. (Together, just before anything can see the difference: the hand-over, a register read or written.)
void settle_bursts(Cpu* c) {
    const size_t whole = whole_bursts();
    if (whole == 0) return;
    const uint32_t base = g_pi[kPiFifoBase] & kFifoAddress, end = g_pi[kPiFifoEnd] & kFifoAddress;
    for (size_t done = 0; end > base && done < whole;) {
        const uint32_t w = g_pi[kPiFifoWrite] & kFifoAddress;
        // As far as the block at the end pointer; past it (a pointer the game set there), on and on.
        const size_t n = w <= end && (end - w) % 32 == 0 ? std::min<size_t>(whole - done, size_t{end - w} + 32) : 32;
        if (!gx::in_memory(w, static_cast<uint32_t>(n))) rt::fatal(c, "the CPU's FIFO writes to %08X, outside MEM1", w);
        std::memcpy(rt::guest_ptr(0x80000000u | w), g_pipe + done, n);
        if (n > 32) g_pi[kPiFifoWrite] += static_cast<uint32_t>(n) - 32;
        g_pi[kPiFifoWrite] = next_write_pointer(g_pi[kPiFifoWrite], base, end);
        done += n;
    }
    if (!linked()) return;  // building a display list: the GPU doesn't see it
    // Linked, the GP FIFO's write pointer follows the CPU's.
    const uint32_t cp_write = g_pi[kPiFifoWrite] & kFifoAddress;
    g_cp[kCpWriteLo] = static_cast<uint16_t>(cp_write);
    g_cp[kCpWriteHi] = static_cast<uint16_t>(cp_write >> 16);
    const uint64_t range = uint64_t{base} << 32 | end;
    if (g_gp_fifo_range.load(std::memory_order_relaxed) != range) g_gp_fifo_range.store(range, std::memory_order_relaxed);
    g_forwarded += whole;
}

// A burst that goes nowhere but to memory (a CPU FIFO of its own), or is decoded here (MKDD_GPU_THREAD=0).
void send_burst(Cpu& c) {
    settle_bursts(&c);
    if (!linked()) return take_whole();
    uint8_t burst[32];  // (what it decodes may raise an interrupt, whose handler may write to the pipe)
    std::memcpy(burst, g_pipe, 32);
    take_whole();
    consume(c, burst, 32);
}
// The room set_room gave is full (and up to three bytes past it are there).
void room_full(Cpu& c) {
    if (!linked() || !g_gpu_threaded) [[unlikely]] return send_burst(c);
    // To the GPU thread, a few bursts at a time: a fight's frame is 13,000 of
    // them, and each trip takes the queue's lock and may wake the thread.
    if (whole_bursts() >= g_hand_at) return hand_over(false, &c);
    scan_bursts(false);
    set_room();
}

// The guest's bursts not yet in the GPU thread's queue go there now: when
// the batch is full, and before the guest could wait for the GPU or read its
// registers (every timer poll: poll_pe).
// A sleeping GPU thread is woken for kWorthWaking bytes, or as soon as the guest could wait (`wake_now`): it
// decodes a batch in less time than the game takes to write the next, and waking it for each was a
// quarter of what the pipe cost the game's thread. (Half of the queue's bound: at 4 KB the wakes were still a sixth of it.)
static_assert(kWorthWaking == kMaxIncoming / 2);
bool g_asleep_on_work = false;  // handed over, and the GPU thread not woken for it yet (the guest's side)
constexpr rt::flight::Stage kQueueFull{"the GPU thread, its queue of commands full", rt::flight::Kind::wait};
constexpr rt::flight::Stage kCatchUp{"the GPU thread, to decode what it has been sent", rt::flight::Kind::wait};
constexpr rt::flight::Stage kDecode{"decoding the game's commands into a frame", rt::flight::Kind::work};
constexpr rt::flight::Stage kNoCommands{"no commands yet", rt::flight::Kind::idle};
void hand_over(bool wake_now, Cpu* c) {
    const size_t whole = whole_bursts();
    if (whole == 0) {
        if (wake_now && g_asleep_on_work) g_asleep_on_work = false, g_hand_at = kHandOver, set_room(), g_gpu_cv.notify_all();
        return;
    }
    scan_bursts(true);
    settle_bursts(c);
    std::unique_lock l(g_gpu_lock);
    // A bounded queue, as the hardware's FIFO is: the CPU waits when it's full.
    if (incoming() >= kMaxIncoming) {  // (timed for the report: the guest held up by the GPU thread)
        const rt::flight::Scope held(kQueueFull);
        const auto t0 = std::chrono::steady_clock::now();
        g_gpu_cv.wait(l, [] { return incoming() < kMaxIncoming; });
        g_fifo_wait_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                                 std::memory_order_relaxed);
    }
    const bool asleep = (incoming() == 0 && !g_gpu_busy) || g_asleep_on_work;
    if (g_lists_in.empty()) {  // (then no copies' bytes wait either)
        g_lists_in.swap(g_lists_out), g_list_bytes_in.swap(g_list_bytes_out);
    } else if (!g_lists_out.empty()) {
        for (ListCopy copy : g_lists_out) {  // (their bytes' offsets, past those already waiting)
            copy.offset += g_list_bytes_in.size();
            g_lists_in.push_back(copy);
        }
        g_list_bytes_in.insert(g_list_bytes_in.end(), g_list_bytes_out.begin(), g_list_bytes_out.end());
        g_lists_out.clear(), g_list_bytes_out.clear();
    }
    if (!g_retired_out.empty()) g_retired_in.insert(g_retired_in.end(), g_retired_out.begin(), g_retired_out.end()), g_retired_out.clear();
    g_incoming.insert(g_incoming.end(), g_pipe, g_pipe + whole);
    const bool wake = asleep && (wake_now || incoming() >= kWorthWaking);
    g_asleep_on_work = asleep && !wake;
    // (Asleep, it is handed the rest in one piece, when that is worth waking it for: the queue's lock was taken some
    // 280 times a four-view frame, a kilobyte at a time, most of them for a thread that slept on.)
    g_hand_at = g_asleep_on_work ? kWorthWaking - incoming() : kHandOver;
    l.unlock();  // (woken before, the thread would wait for the lock first)
    if (wake) g_gpu_cv.notify_all();
    take_whole();
    if (g_scan.lost && g_copy_lists) [[unlikely]] rejoin_scan();
}

// After an unknown command in the stream the decoder finds its place again (command_seek.hpp) from bytes the scan saw
// in other pieces: the scan takes the place, and the vertex formats, from the decoder once that has decoded all it was
// handed. Until then lists are read from memory.
void rejoin_scan() {
    std::unique_lock l(g_gpu_lock);
    g_asleep_on_work = false, g_hand_at = kHandOver;
    g_gpu_cv.notify_all();
    g_gpu_cv.wait(l, [] { return incoming() == 0 && !g_gpu_busy; });
    set_room();
    if (g_decoder_lost) return;
    g_scan.cp = g_cpmem, g_scan.known = 0, ++g_scan.serial;
    g_scan.have = 0, g_scan.skip = 0, g_scan.lost = false, g_scan.at = g_stream_base + g_fifo_at;
    (void)g_scan.feed(g_fifo.data() + g_fifo_at, g_fifo.size() - g_fifo_at);
    g_call_near = true;  // (what it is in the middle of isn't known by its bytes alone: each burst is looked at until one has none)
    set_room();
}

// The GPU's side of the FIFO: decode what has arrived (the GPU thread, or the
// guest's own with MKDD_GPU_THREAD=0).
// `room`: bytes before `bytes` that are this one's to write to.
void consume(Cpu& c, const uint8_t* bytes, size_t n, size_t room) {
    g_stats.fifo_bytes += n;
    if (!g_fifo.empty() && g_fifo_at == 0 && g_fifo.size() <= room) {  // the start of a cut-off command: in front of its rest
        const size_t before = g_fifo.size();
        bytes -= before, n += before;
        std::memcpy(const_cast<uint8_t*>(bytes), g_fifo.data(), before);
        g_fifo.clear();
    }
    // The decoder owns the worker's batch until it returns. Copy only an unfinished
    // command when no earlier bytes need to be joined to the batch.
    const bool direct = tl_gpu_thread && g_fifo.empty();
    if (!direct) g_fifo.insert(g_fifo.end(), bytes, bytes + n);
    size_t used = g_fifo_at;
    gx::g_bp_source = bp_source, gx::g_decoding_cpu = reported(c);
    gx::new_command_batch();
    {  // (timed here, a batch at a time, less any wait for the main thread inside)
        auto& st = gx::recorder_stats();
        const uint64_t t0 = gx::now_ns(), w0 = st.wait_ns.load(std::memory_order_relaxed);
        decode(c, direct ? bytes : g_fifo.data(), direct ? n : g_fifo.size(), used, Commands::fifo);
        st.record_ns.fetch_add(gx::now_ns() - t0 - (st.wait_ns.load(std::memory_order_relaxed) - w0), std::memory_order_relaxed);
    }
    g_fifo_at = used;
    if (direct) {
        g_stream_base += used;
        g_fifo_at = 0;
        if (used != n) g_fifo.assign(bytes + used, bytes + n);
    } else if (g_fifo_at == g_fifo.size()) {
        g_stream_base += g_fifo.size();
        g_fifo.clear();
        g_fifo_at = 0;
    } else if (g_fifo_at > 65536) {
        g_stream_base += g_fifo_at;
        g_fifo.erase(g_fifo.begin(), g_fifo.begin() + static_cast<long>(g_fifo_at));
        g_fifo_at = 0;
    }
    std::lock_guard l(g_stats_lock);
    const WatchCounts watch = watch_counts();
    g_stats.pages_opened = watch.faults, g_stats.pages_watched = watch.closed_pages;
    g_stats_seen = g_stats;
}

void gpu_thread() {
    set_this_thread_priority(Priority::high);  // a frame's draws wait on it
    rt::set_thread_role("the GPU thread (decoding the game's commands)");
    tl_gpu_thread = true;
    Cpu c = rt::new_cpu();  // (none of the guest's: reported says so)
    std::vector<uint8_t> batch(kCutRoom);
    std::vector<StoredList*> retired;
    for (;;) {
        {
            std::unique_lock l(g_gpu_lock);
            if (g_gpu_busy) g_gpu_busy = false, g_gpu_cv.notify_all();  // (abort_fifo may be waiting for it)
            if (incoming() == 0) {
                rt::flight::begin(kNoCommands);
                g_gpu_cv.wait(l, [] { return incoming() != 0; });
            }
            rt::flight::begin(kDecode);
            batch.swap(g_incoming);
            g_list_copies.clear(), g_list_copy_bytes.clear();  // (the last batch's: its calls are all decoded)
            g_list_copies.swap(g_lists_in), g_list_copy_bytes.swap(g_list_bytes_in);
            g_list_copy_next = 0;
            retired.swap(g_retired_in);
            g_gpu_busy = true;
        }
        if (batch.size() - kCutRoom >= kMaxIncoming) g_gpu_cv.notify_all();  // producer may have waited for room
        consume(c, batch.data() + kCutRoom, batch.size() - kCutRoom, kCutRoom);
        phone::frame_work();  // (its clocks, on Android)
        batch.resize(kCutRoom);
        if (!retired.empty()) free_lists(retired);
    }
}

// The PI's FIFO reset (0xCC003018, bit 0): __GXAbort and GXAbortFrame write 1,
// wait 50 timer ticks and write 0. It resets the GPU's side: what the command
// processor hasn't read yet is dropped, a command it was part way through
// too, and the SDK then points both FIFOs at their base again
// (__GXCleanGPFifo). What was drawn stays drawn, as in the EFB. The gather
// pipe is the CPU's and keeps its bytes (only a WPAR write empties it).
void abort_fifo() {
    settle_bursts(nullptr);
    take_whole();
    size_t dropped = 0;
    if (g_gpu_threaded) {
        std::unique_lock l(g_gpu_lock);
        dropped = incoming();
        g_incoming.resize(kCutRoom);
        g_asleep_on_work = false, g_hand_at = kHandOver;
        g_gpu_cv.wait(l, [] { return !g_gpu_busy; });  // the batch it has is decoded: the GPU had read it
        g_lists_in.clear(), g_list_bytes_in.clear(), g_lists_out.clear(), g_list_bytes_out.clear();
        free_lists(g_retired_in), free_lists(g_retired_out);  // (the GPU thread is idle, and no call names them)
        // The scan starts again where the decoder does, with the registers it has (not those of
        // commands dropped before it reached them).
        g_scan.cp = g_cpmem, g_scan.known = 0, ++g_scan.serial;
        g_scan.have = 0, g_scan.skip = 0, g_scan.lost = false;
        g_scan.at = g_forwarded;
        g_call_near = gathered() != 0;  // (what is gathered of the next burst may hold a call)
        set_room();
    }
    dropped += g_fifo.size() - g_fifo_at;
    g_fifo.clear(), g_fifo_at = 0, g_decoder_lost = false;
    g_stream_base = g_forwarded;  // what was sent is decoded or dropped
    rt::log("GPU: the FIFO is reset (GXAbortFrame), %llu bytes of commands dropped", static_cast<unsigned long long>(dropped));
}

uint32_t read_reg(Cpu& c, uint32_t a, unsigned size) {
    hand_over(true, &c);
    const uint32_t off = a & 0xFFFF;
    if (a >= 0xCC000000u && a < 0xCC000080u && size == 2) {  // command processor
        const unsigned i = (off & 0x7F) / 2;
        if (i == 0) return 0x000C;  // status: read and command idle, no overflow
        if (off >= 0x30 && off <= 0x3A) {  // RW distance 0; the read pointer is the write pointer
            if (off == 0x30 || off == 0x32) return 0;
            return g_cp[(off & 2) ? kCpWriteHi : kCpWriteLo];
        }
        return g_cp[i];
    }
    if (a >= 0xCC001000u && a < 0xCC001080u && size == 2) {  // pixel engine
        const unsigned i = (off & 0x7F) / 2;
        if (i == kPeToken) return g_token;
        if (i == kPeCtrl) return (g_pe[i] & 3u) | (g_token_pending ? 4u : 0u) | (g_finish_pending ? 8u : 0u);
        return g_pe[i];
    }
    if (a >= 0xCC003000u && a < 0xCC003100u && size == 4) return g_pi[(off & 0xFF) / 4];
    rt::fatal(&c, "load of %u bytes from hardware register %08X: not handled", size, a);
}

void write_reg(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if ((a & ~31u) == 0xCC008000u) return pipe_write(c, v, size);  // the gather block: any address in it
    const uint32_t off = a & 0xFFFF;
    if (!(a >= 0xCC003000u && a < 0xCC003100u && (off & 0xFF) / 4 == kPiFifoReset)) hand_over(true, &c);  // (sent under the registers as they were)
    if (a >= 0xCC000000u && a < 0xCC000080u && size == 2) {
        g_cp[(off & 0x7F) / 2] = static_cast<uint16_t>(v);
        set_room();  // (linked or not)
        return;
    }
    if (a >= 0xCC001000u && a < 0xCC001080u && size == 2) {
        const unsigned i = (off & 0x7F) / 2;
        if (i == kPeCtrl) {  // bits 2 and 3 acknowledge the token and finish interrupts
            if (v & 4) g_token_pending = false;
            if (v & 8) g_finish_pending = false;
            if (g_token_raised && (!g_token_pending || !(v & 1))) {
                g_token_raised = false;
                clear_interrupt(kPeTokenIrq);
            }
            if (g_finish_raised && (!g_finish_pending || !(v & 2))) {
                g_finish_raised = false;
                clear_interrupt(kPeFinishIrq);
            }
            g_pe[i] = static_cast<uint16_t>(v & 3);
            raise_pending_pe_interrupts();
            return;
        }
        g_pe[i] = static_cast<uint16_t>(v);
        return;
    }
    if (a >= 0xCC003000u && a < 0xCC003100u && size == 4) {
        if ((off & 0xFF) / 4 == kPiFifoReset && (v & 1)) abort_fifo();
        g_pi[(off & 0xFF) / 4] = v;
        return;
    }
    rt::fatal(&c, "store of %u bytes (%08X) to hardware register %08X: not handled", size, v, a);
}

}  // namespace

namespace {
// Save the bytes of [physical, +size) that changed since the GPU last read them,
// to be written to memory before the command being decoded (a display list's
// primitive: before the call to the list).
void dff_note_memory(uint32_t physical, uint32_t size) {
    if (!g_dff || g_dff->state != 1 || size == 0) return;
    DffCapture& d = *g_dff;
    uint32_t a = physical & 0x03FFFFFFu;
    if (a >= gx::kMem1Size) return;
    size = std::min(size, gx::kMem1Size - a);
    const uint8_t* now = rt::guest_ptr(0x80000000u | a);
    uint8_t* old = d.seen1.data() + a;
    if (std::memcmp(now, old, size) == 0) return;
    uint32_t lo = 0, hi = size;
    while (now[lo] == old[lo]) ++lo;
    while (now[hi - 1] == old[hi - 1]) --hi;
    std::memcpy(old + lo, now + lo, hi - lo);
    const uint32_t at = uint32_t(g_dl_address != 0 ? g_dl_call_at : d.bytes.size());
    d.updates.push_back({at, a + lo, std::vector<uint8_t>(now + lo, now + hi)});
}

// The EFB's pixels as the CPU sees them (GXPeekARGB, GXPokeARGB: 0xC8000000 | y << 12 | x << 2; GXPeekZ,
// GXPokeZ: 0xC8400000 | ...). The picture is the renderer's, a frame or two behind, so a colour reads opaque
// black, a depth far (nothing in front), and what is written is let go. Unmapped, either ended the game.
void efb_told(uint32_t a, bool store) {
    static std::atomic<uint32_t> said{0};
    const bool depth = a >= 0xC8400000u;
    const uint32_t bit = 1u << (unsigned(depth) * 2 + unsigned(store));
    if (said.fetch_or(bit, std::memory_order_relaxed) & bit) return;
    rt::log("gpu: the game %s the EFB's %s (first at %u,%u): %s (said once)", store ? "writes" : "reads", depth ? "depth" : "colour",
            (a >> 2) & 0x3FFu, (a >> 12) & 0x3FFu, store ? "let go" : depth ? "far" : "opaque black");
}
uint32_t efb_read(Cpu&, uint32_t a, unsigned size) {
    efb_told(a, false);
    const uint32_t pixel = a >= 0xC8400000u ? 0x00FFFFFFu : 0xFF000000u;
    if (size >= 4) return pixel;
    return (pixel << (8 * (a & 3u))) >> (32 - 8 * size);
}
void efb_write(Cpu&, uint32_t a, uint32_t, unsigned) { efb_told(a, true); }
}  // namespace

void init_gpu() {
    // Writing WPAR resets the pipe: bytes not yet sent as a burst are dropped.
    // GX does it after switching the CPU's FIFO (GXBeginDisplayList), so
    // GXFlush's padding stays out of the new FIFO.
    on_wpar_write([] { rt::g_pipe_at = g_pipe + whole_bursts(); });
    map_mmio({0xCC000000u, 0xCC000080u, "the command processor", read_reg, write_reg});
    map_mmio({0xCC001000u, 0xCC001080u, "the pixel engine", read_reg, write_reg});
    map_mmio({0xCC003000u, 0xCC003100u, "the processor interface", read_reg, write_reg});
    map_mmio({0xCC008000u, 0xCC008020u, "the write-gather pipe", read_reg, write_reg});
    map_mmio({0xC8000000u, 0xC8800000u, "the EFB's pixels", efb_read, efb_write});
    rt::g_pipe_write = pipe_write;  // the stores' direct route (cpu.hpp)
    rt::g_pipe_at = g_pipe;
    set_room();
    add_timer_source(poll_pe, pe_deadline);
    set_between_polls([] { hand_over(); });  // (as poll_pe does first)
    watch_memory();
    if (g_gpu_threaded) rt::needed_thread("the GPU's commands", gpu_thread).detach();  // runs until the process exits
}
uint64_t fifo_wait_ns() { return g_fifo_wait_ns.load(std::memory_order_relaxed); }

void sync_decoder() {
    static uint64_t synced = ~0ull;  // the bytes forwarded when it last returned (the guest's thread only)
    const uint64_t forwarded = g_forwarded + whole_bursts();
    if (!g_gpu_threaded || (forwarded == synced && whole_bursts() == 0)) return;
    hand_over();
    std::unique_lock l(g_gpu_lock);
    if (incoming() != 0 || g_gpu_busy) {
        const rt::flight::Scope held(kCatchUp);
        g_gpu_cv.wait(l, [] { return incoming() == 0 && !g_gpu_busy; });
    }
    synced = forwarded;
}

void load_position_matrix(Cpu& c, uint32_t matrix, uint32_t xf_address, uint32_t tag, uint32_t view, uint32_t id) {
    const rt::Mem mem{c.mem, c};
    // Where the command will start in the decoder's stream: the bursts sent on so far and the
    // bytes gathered since. (Unlinked, nothing reaches the decoder and there is nothing to tag.)
    if (linked()) {
        const uint64_t at = g_forwarded + gathered();
        if ((view >> 28) == 8 && gx::in_memory(view & 0x03FFFFFFu, 48) && view < 0x84000000u) [[likely]] {
            push_tag(at, tag, rt::guest_ptr(view), id, g_matrix_context);
        } else {
            uint8_t v[48];
            for (unsigned i = 0; i < 12; ++i) {
                const uint32_t be = std::byteswap(rt::read32(mem, view + 4 * i));
                std::memcpy(v + 4 * i, &be, 4);
            }
            push_tag(at, tag, v, id, g_matrix_context);
        }
    }
    // (Put together in the pipe where it has the room, not beside it and then copied there: a thousand a frame.)
    constexpr size_t kBytes = 5 + 48;
    uint8_t apart[kBytes];
    const bool there = rt::g_pipe_end - rt::g_pipe_at > static_cast<std::ptrdiff_t>(kBytes);
    uint8_t* const command = there ? rt::g_pipe_at : apart;
    const uint8_t head[5] = {0x10, 0, 11, static_cast<uint8_t>(xf_address >> 8), static_cast<uint8_t>(xf_address)};
    std::memcpy(command, head, 5);
    if ((matrix >> 28) == 8 && gx::in_memory(matrix & 0x03FFFFFFu, 48) && matrix < 0x84000000u) {
        std::memcpy(command + 5, rt::guest_ptr(matrix), 48);  // (in the guest's byte order as it is)
    } else {
        for (unsigned i = 0; i < 12; ++i) {
            const uint32_t be = std::byteswap(rt::read32(mem, matrix + 4 * i));
            std::memcpy(command + 5 + 4 * i, &be, 4);
        }
    }
    if (there) rt::g_pipe_at += kBytes;
    else pipe_bytes(c, apart, kBytes);
}

void tag_matrix_at(uint64_t stream_offset, uint32_t tag, const float view[12], uint32_t id, uint8_t context) {
    uint8_t v[48];
    for (unsigned i = 0; i < 12; ++i) {
        const uint32_t be = std::byteswap(std::bit_cast<uint32_t>(view[i]));
        std::memcpy(v + 4 * i, &be, 4);
    }
    push_tag(stream_offset, tag, v, id, context);
}
uint8_t set_matrix_context(uint8_t context) {
    const uint8_t before = g_matrix_context;
    g_matrix_context = context;
    return before;
}

void decode_commands(const uint8_t* bytes, size_t size) {
    static Cpu c = rt::new_cpu();
    consume(c, bytes, size);
}

Stats gpu_stats() {
    std::lock_guard l(g_stats_lock);
    return g_gpu_threaded ? g_stats_seen : g_stats;
}

int bench_handover(const char* dff_path, unsigned times) {
    if (!g_gpu_threaded) rt::fatal(nullptr, "--bench-pipe: the GPU thread is off (MKDD_GPU_THREAD=0)");
    const LoadedDff dff = load_dff(dff_path);
    const std::vector<uint8_t>& commands = dff.commands;
    watch_memory();
    Cpu c = rt::new_cpu();
    gx::set_rendering(true);
    // The game's own FIFO, as the log has it, linked to the GPU.
    const uint64_t frame_at = [&] { uint64_t v = 0; std::memcpy(&v, dff.file.data() + 60, 8); return v; }();
    const uint32_t base = dff.u32(frame_at + 12) & kFifoAddress, end = dff.u32(frame_at + 16) & kFifoAddress;
    if (!(end > base) || !gx::in_memory(base, end - base + 32)) rt::fatal(nullptr, "--bench-pipe: %s has no FIFO", dff_path);
    g_pi[kPiFifoBase] = base, g_pi[kPiFifoEnd] = end, g_pi[kPiFifoWrite] = base;
    g_cp[kCpControl] |= 0x10, set_room();
    // Until the GPU thread has decoded everything handed over (taking the frames it makes).
    const auto drained = [] {
        for (;;) {
            while (auto f = gx::next_frame(0)) gx::recycle_frame(std::move(f));
            std::unique_lock l(g_gpu_lock);
            if (incoming() == 0 && !g_gpu_busy) return;
            l.unlock();
            std::this_thread::yield();
        }
    };
    // The stores as the game's code makes them (GX's GXCmd1u8, GXCmd1u32 and the like): an opcode by itself, a
    // register's number, then its value; vertices and matrices a word at a time.
    struct Store {
        uint32_t value, size;
    };
    std::vector<Store> stores;
    {
        ListScan sizes;
        sizes.cp = {};
        for (unsigned reg = 0; reg < 256; ++reg) sizes.cp[reg] = cp_register_value(reg, dff.word(dff.cp, reg));
        const uint8_t* const p = commands.data();
        for (size_t at = 0; at < commands.size();) {
            const uint8_t op = p[at];
            const size_t left = commands.size() - at, h = head_size(op);
            if (h == 0 || left < h) rt::fatal(nullptr, "--bench-pipe: %s has a damaged command at byte %zu", dff_path, at);
            size_t n = h;
            if (op == 0x10) n += 4u * ((p[at + 2] & 0xFu) + 1);
            else if (op >= 0x80) n += size_t{static_cast<uint32_t>(p[at + 1] << 8 | p[at + 2])} * sizes.vertex(op & 7);
            if (op == 0x08) sizes.set_cp(p[at + 1], be32(p + at + 2));
            const size_t end_of_it = at + std::min(n, left);
            stores.push_back({op, 1}), ++at;
            if (op == 0x08) stores.push_back({p[at++], 1});
            if (op >= 0x80) stores.push_back({uint32_t(p[at] << 8 | p[at + 1]), 2}), at += 2;
            for (; at + 4 <= end_of_it; at += 4) stores.push_back({be32(p + at), 4});
            for (; at < end_of_it; ++at) stores.push_back({p[at], 1});
        }
    }
    std::vector<double> guest_ms, all_ms, decode_ms, guest_ticks;
    uint64_t waited = 0;
    for (unsigned i = 0; i < times + 5; ++i) {
        drained();
        dff.registers();
        gx::state_changed();
        const uint64_t c0 = thread_cpu_ticks(), w0 = fifo_wait_ns();
        const uint64_t t0 = gx::now_ns(), r0 = gx::recorder_stats().record_ns.load();
        for (const Store& s : stores) {  // (as lifted code stores)
            if (s.size == 4) rt::write_slow<4>(c, 0xCC008000u, s.value);
            else if (s.size == 1) rt::write_slow<1>(c, 0xCC008000u, s.value);
            else rt::write_slow<2>(c, 0xCC008000u, s.value);
        }
        while (gathered() % 32) pipe_write(c, 0, 1);  // (the last burst out, as GXFlush pads it)
        hand_over();
        const uint64_t t1 = gx::now_ns();
        if (i >= 5) guest_ticks.push_back(double(thread_cpu_ticks() - c0) / 1e6), waited += fifo_wait_ns() - w0;
        drained();
        const uint64_t t2 = gx::now_ns();
        if (i >= 5) guest_ms.push_back(double(t1 - t0) / 1e6), all_ms.push_back(double(t2 - t0) / 1e6), decode_ms.push_back(double(gx::recorder_stats().record_ns.load() - r0) / 1e6);
    }
    std::sort(guest_ms.begin(), guest_ms.end()), std::sort(all_ms.begin(), all_ms.end()), std::sort(decode_ms.begin(), decode_ms.end()), std::sort(guest_ticks.begin(), guest_ticks.end());
    std::printf("pipe %s, %u times, %llu bytes: the guest's stores and hand-over median %.3f ms (fastest %.3f); "
                "until decoded median %.3f ms (fastest %.3f); the GPU thread decoding median %.3f ms\n",
                dff_path, times, static_cast<unsigned long long>(commands.size()), guest_ms[guest_ms.size() / 2], guest_ms.front(),
                all_ms[all_ms.size() / 2], all_ms.front(), decode_ms[decode_ms.size() / 2]);
    std::printf("the guest's thread: CPU time median %.3f M%s, fastest %.3f M; waiting for room %.3f ms a frame\n", guest_ticks[guest_ticks.size() / 2],
                thread_cpu_unit(), guest_ticks.front(), double(waited) / 1e6 / double(times));
    return 0;
}

}  // namespace mkdd
