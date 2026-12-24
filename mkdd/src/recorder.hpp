// The guest's side of drawing (recorder.cpp): gpu.cpp's decoder calls these
// as commands arrive, and frames go to the renderer.
#pragma once

#include <atomic>

#include <cstdint>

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
// the model whose shapes were just tagged). Besides xf_changed.
void matrix_loaded(uint32_t address, const uint32_t* words, uint32_t tag, const float* view, uint32_t id = 0, uint8_t context = 0);
// A BP register was written (the TEV colour registers latch by which half is written).
// `changed`: the value differs from before (else only commands it triggers matter).
void bp_written(uint32_t reg, uint32_t value, bool changed = true);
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
    std::atomic<uint64_t> gpu_wait_ns{0};             // ... of which waiting for the GPU to finish an older frame
    std::atomic<uint64_t> gpu_ns{0}, gpu_timed{0};    // the GPU's own time on frames (timestamps), and how many were timed
    std::atomic<uint64_t> gpu_textures{0}, gpu_spares{0};  // images the renderer holds now: in use, and kept to reuse
    std::atomic<uint64_t> confirmed{0};               // ... of `rendered`, those with nothing to draw: a real copy as foretold
    std::atomic<uint64_t> images_made{0};             // images created since boot (the rest are reused)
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
bool early_frame_end();  // on (MKDD_EARLY_END=0: off, and the pictures shown are VI's, as before it)

// The TEV colour registers and konstants as BP writes (sixteen: register in the
// top byte, value below), for a frame capture's start: BP memory keeps only
// whichever of the two was written last at each address.
void tev_register_writes(const Registers& r, uint32_t out[16]);

// Nanoseconds on a steady clock, for the counters.
uint64_t now_ns();

}  // namespace mkdd::gx
