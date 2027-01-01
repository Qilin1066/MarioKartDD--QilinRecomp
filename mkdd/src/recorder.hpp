// The guest's side of drawing (recorder.cpp): gpu.cpp's decoder calls these
// as commands arrive, and frames go to the renderer.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>

#include "gx.hpp"

namespace mkdd::gx {

// The command processor's, XF's and BP's registers as gpu.cpp keeps them.
struct Registers {
    const uint32_t* cp;  // 256
    const uint32_t* xf;  // 0x1058
    const uint32_t* bp;  // 256
};

// A primitive: opcode 0x80-0xBF (type in bits 3-5, vertex format in 0-2),
// `count` vertices of raw data at `data`.
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count);
// The same for the command decoder, numbered `serial` (set_primitive_serial) in the same call.
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count, uint32_t serial);

// ---- display lists of primitives alone, kept (list_store.hpp says how a list is known to be the same)
//
// The vertices such a list makes depend on its bytes, the CP's registers, the last normal sent and
// the vertex array elements its indices name. ListShapes keeps them for the registers it was drawn
// with (up to four sets of them), with a copy of the arrays' bytes it read: as long as the arrays
// still hold those bytes, compared at each batch of commands, the list is drawn from what was kept
// and its commands aren't read. In a frame that already has its vertices (another player's view),
// the draw names those again: nothing is decoded, written or uploaded a second time.
struct ListShapes;
struct ListShapesDelete {
    void operator()(ListShapes* s) const;
};
using ListShapesPtr = std::unique_ptr<ListShapes, ListShapesDelete>;
struct ListTotals {
    uint32_t primitives = 0, vertices = 0;
};
// Draw the list from what `shapes` keeps; false if that can't be (nothing is done then).
// `format`: the vertex format of its primitives; `serial`: its first primitive's number.
bool draw_kept_list(const Registers& r, const ListShapesPtr& shapes, unsigned format, uint32_t serial, ListTotals& totals);
// Decode and draw the list's primitives (all of vertex format `format`, `vertex_size` bytes a
// vertex) and keep what they made in `shapes`; false if they aren't of the kind that can be (nothing
// is done then: the caller decodes the list as it comes).
bool draw_and_keep_list(const Registers& r, ListShapesPtr& shapes, const uint8_t* bytes, size_t size, unsigned format, unsigned vertex_size,
                        uint32_t serial, ListTotals& totals);
// MKDD_CHECK_DECODE: the bytes of the list draw_kept_list is about to draw, for its check.
void check_kept_list(const uint8_t* bytes, size_t size, unsigned vertex_size);
// The decoder begins another batch of commands: all of them were sent before now, so memory the
// kept lists read is looked at once a batch at most (any later look could only see later writes,
// which the console's GPU needn't see either).
void new_command_batch();

// State changed (all of it, as far as the recorder knows, the CP's registers
// too): the next draw snapshots it again.
void state_changed();
// Vertex descriptors or array bindings changed, or the CP was reset.
void cp_changed();
// Only one vertex attribute table or the shared matrix indices changed.
void cp_vat_changed(unsigned vat);
void cp_matrices_changed();
// Only the vertex arrays' bases or strides (arrays 0-11) changed: their places are worked out again.
void cp_arrays_changed();
// XF memory or registers [address, address + count) changed: the next draw
// snapshots what that affects.
void xf_changed(uint32_t address, uint32_t count);
// A position matrix was loaded: twelve words at XF `address` (now in `words`),
// by `tag` (gx.hpp's Load; 0 unknown) under the view matrix `view` (twelve
// floats; null: the one last given, as for an indexed load, which comes from
// the model whose shapes were just tagged). `view_number`: the same number, the same matrix (0: not known). Besides xf_changed.
void matrix_loaded(uint32_t address, const uint32_t* words, uint32_t tag, const float* view, uint32_t id = 0, uint8_t context = 0,
                   uint32_t view_number = 0);
// A BP register was written (the TEV colour registers latch by which half is written).
// `changed`: the value differs from before (else only commands it triggers matter).
void bp_written(uint32_t reg, uint32_t value, bool changed = true);
// What the registers were written for since the last state was built (recorder.cpp): whether anything the
// state holds, which parts of it, and the BP registers by bit.
enum StatePart : uint32_t {
    kPartPos = 1,       // XF 0x000-0x0FF
    kPartNormal = 2,    // XF 0x400-0x45F
    kPartPost = 4,      // XF 0x500-0x5FF
    kPartLights = 8,    // XF 0x600-0x67F
    kPartXfRegs = 16,   // XF 0x1000 on (and the fog, which reads the viewport)
    kPartBp = 32,       // BP, the TEV colour registers and konstants
    kPartAll = 63,
};
inline bool g_dirty = true;
inline uint32_t g_parts = kPartAll;
inline uint64_t g_bp_dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
void tev_register_written(uint32_t reg, uint32_t value);  // 0xE0-0xE7
// bp_written for a register that is no command (gpu.cpp's bp_is_command) and whose value changed: thousands a
// frame, so the decoder does it in place.
inline void bp_changed(uint32_t reg, uint32_t value) {
    g_dirty = true, g_parts |= kPartBp;
    g_bp_dirty[(reg & 0xFF) / 64] |= 1ull << (reg % 64);
    if (reg - 0xE0u < 8u) tev_register_written(reg, value);
}
// BP 0x52: an EFB copy (to a texture, or to the external frame buffer, which
// ends the frame).
void record_copy(const Registers& r, uint32_t command);
// BP 0x43 changed the EFB's pixel format (its low three bits, `from` to `to`).
void record_pixel_format(uint32_t from, uint32_t to);
// BP 0x65: a palette load.
void record_tlut_load(const Registers& r, uint32_t command);

// Counters for the five-second stats line, since boot. The main thread
// writes rendered, render_ns, gpu_wait_ns, gpu_textures, gpu_spares and
// images_made; the guest's thread the rest.
struct RecorderStats {
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> record_ns{0};    // decoding commands and recording them (wait_ns not included)
    std::atomic<uint64_t> wait_ns{0};      // ... waiting for the main thread to take a frame
    std::atomic<uint64_t> texture_lookups{0}, hash_ns{0};  // textures bound, and checking them for changes
    std::atomic<uint64_t> hashed_bytes{0};                 // ... the bytes read to check them
    std::atomic<uint64_t> textures_decoded{0}, texture_bytes{0}, decode_ns{0};  // decoding new ones (bytes of guest data)
    std::atomic<uint64_t> rendered{0}, render_ns{0};  // the main thread drawing frames
    std::atomic<uint64_t> render_ticks{0};            // ... its own processor time (profile.hpp's thread_cpu_ticks), whatever else the machine does
    std::atomic<uint64_t> gpu_wait_ns{0};             // ... of which waiting for the GPU to finish an older frame
    std::atomic<uint64_t> gpu_ns{0}, gpu_timed{0};    // the GPU's own time on frames (timestamps), and how many were timed
    std::atomic<uint64_t> gpu_textures{0}, gpu_spares{0};  // images the renderer holds now: in use, and kept to reuse
    std::atomic<uint64_t> left_out{0};                // frames whose picture wasn't drawn (Renderer::leave_out), not in `rendered`
    std::atomic<uint64_t> confirmed{0};               // ... of `rendered`, those with nothing to draw: a real copy as foretold
    std::atomic<uint64_t> images_made{0};             // images created since boot (the rest are reused)
    std::atomic<uint64_t> own_geometry{0}, own_frames{0};  // bytes of vertices and indices of the frames' own (not kept for all frames), and those frames
    std::atomic<uint64_t> kept_room{0}, kept_used{0}, kept_beside{0};  // bytes of kept geometry (kept_geometry.hpp), of them written, and the kept lists' own
};
RecorderStats& recorder_stats();
// The game's thread is in JFWDisplay::endRender (vi.cpp): the frame ends at the draw done
// it issues, with the copy to the frame buffer the next pass will make (MKDD_EARLY_END=0: not).
// `vfilter`: the copy filter the next copy will use, its three weights (above, the line,
// below) a byte each from the lowest; -1 if unknown (the one set now is foretold).
void request_frame_end(int vfilter = -1);
// Whether the real copy is kept after a foretold one (the main thread, each pass: true at the
// game's own frame rate, where the picture shown must be the console's; false between frames).
void set_copy_kept(bool on);
// Not kept (between frames), a foretold copy that was wrong (a movie's start or end changes the
// copy filter or the EFB's format after the frame ended): the real one, and the frame it should
// have ended (Frame::serial), for the renderer to show that frame's pictures with it. The latest
// such; serial 0 and no copy when there has been none.
struct RealCopy {
    uint64_t serial = 0;
    Copy copy{};
};
RealCopy real_copy();
// The frame whose real copy is certain to be the one foretold though it hasn't been made yet
// (vi.cpp's beginRender wrapper, which finds it so): shown without waiting for it. `serial` is
// its Frame::serial (0: none yet), `start_ns` the retrace its pass began at (steady clock).
struct CertainFrame {
    uint64_t serial = 0, start_ns = 0;
};
CertainFrame certain_frame();
inline std::atomic<uint64_t> g_certain_serial{0};  // certain_frame's serial, for a waiter's look
// From the game's thread, in beginRender with everything it has sent decoded (sync_decoder), the
// next copy going to frame buffer `dest` with the same settings as the last one: whether nothing
// recorded since the early end can change it either; the frame is then the certain one.
bool copy_certain(uint32_t dest, uint64_t start_ns);
bool early_frame_end();  // on (MKDD_EARLY_END=0: off, and the pictures shown are VI's, as before it)

// The TEV colour registers and konstants as BP writes (sixteen: register in the
// top byte, value below), for a frame capture's start: BP memory keeps only
// whichever of the two was written last at each address.
void tev_register_writes(const Registers& r, uint32_t out[16]);

// Nanoseconds on a steady clock, for the counters.
uint64_t now_ns();

}  // namespace mkdd::gx
