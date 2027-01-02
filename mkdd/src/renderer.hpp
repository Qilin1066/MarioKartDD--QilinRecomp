// The renderer (renderer.cpp): the guest's frames (gx.hpp) drawn with Vulkan
// on the main thread.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "gx.hpp"
#include "interp.hpp"
#include "qilin/host/vulkan.hpp"

namespace mkdd {

// What one draw of a frame cost the GPU, counted (Renderer::draw_costs).
struct DrawCost {
    uint32_t packet, shape, stages, textures;       // its place in the frame; TEV stages, texture reads a pixel
    bool blended, writes_depth;
    uint64_t vertices, shaded, kept;                // shader runs, and the samples written
    double vertex_instructions, pixel_instructions;  // of one run, as the driver counts them (0: it doesn't say)
};

class Renderer {
public:
    // `scale`: the EFB's resolution as a multiple of the console's 640x528. `msaa`: set_msaa's.
    Renderer(qilin::host::Gpu& gpu, unsigned scale, unsigned anisotropy = 1, unsigned msaa = 1);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Draw a frame's work (submitted to the GPU on return).
    void render(gx::Frame& frame);
    // The frame isn't drawn: the GPU is behind and a newer one is waiting (picture_skip.hpp). Its textures and its
    // releases are taken as ever, what the game copies of its picture stays as the frame before made it, and its
    // frame buffer keeps its older picture; the real copy of it, when it comes (Frame::confirming), only clears.
    // False, and nothing done, where that can't be: the frame is to be rendered.
    bool leave_out(gx::Frame& frame);
    bool leaves_out() const;  // whether leave_out may say yes at all (not with FSR 3, which needs each picture)
    // The same, and what each of its draws cost, whatever the GPU's clock did meanwhile (waits for the GPU;
    // nothing without QILIN_COUNTERS=1).
    std::vector<DrawCost> draw_costs(gx::Frame& frame);
    // For pictures between frames (interp.hpp; docs/graphics.md, "Pictures between frames").
    // render_held: render(), and the frame is kept (with the one before it; the one before
    // that goes back to the recorder). Its own picture is xfb()'s as ever.
    void render_held(std::unique_ptr<gx::Frame> frame);
    // The held frame's picture at `phase`, above 0 (the frame before it) and up to 1 (itself),
    // submitted to the GPU on return; in TRANSFER_SRC_OPTIMAL layout like xfb()'s, and good
    // until the third call after this one. Null when this frame can't be blended (the first
    // frame, a frame that doesn't start from a cleared EFB, a change of scene): show xfb()'s.
    // At 1 it draws the frame again as it is, the same picture as xfb()'s: callers show that.
    const qilin::host::Image* render_between(float phase);
    // Between frames, a foretold copy that was wrong (recorder.hpp's real_copy): once the real one
    // has come, the held frame's own picture (xfb()) and its pictures between are drawn with it.
    // Each pass (render_between does it too); nothing waits for it.
    bool take_real_copy();  // (true: the held frame's own picture was drawn again)
    // The frame held (the newer), what the pairing of its matrices with the frame before's
    // found, and the GPU's time for a picture between, averaged over those timed so far.
    const gx::Frame* held() const;
    // The own picture of the frame before it, where it was made and its frame buffer still
    // holds it (else null: render_between(0) draws it).
    const qilin::host::Image* before_held() const;
    // A frame-rate mode or sampler change ends replay history; waits for its GPU work.
    void discard_held();
    const interp::Blender::Counts& pairing() const;
    double between_gpu_ms() const;
    uint64_t between_timed() const;   // pictures between timed since the start
    uint64_t between_gpu_ns() const;  // ... and all of it since the start
    uint64_t between_draw_ns() const, between_drawn() const;  // the drawing thread's time for them, and how many, since the start
    // The EFB's scale from the next frame drawn (1 to 8): it is made again at
    // the new size between two frames, with the picture it held (its depth
    // starts at the far plane, as the game's own clear leaves it). Copies made
    // before keep their size until the game makes them again. scale(): the
    // one in use.
    void request_scale(unsigned scale);
    unsigned scale() const;
    // Made in place of one whose device was lost (device_loss.hpp): what comes may name textures only that one had.
    void after_device_loss();
    VkPipelineCache pipeline_cache() const;  // the one kept on disk, for the window's pipelines as well
    // The scale last asked for: scale() is lower where the GPU can't make an EFB that large.
    unsigned requested_scale() const;
    // The picture is shown `times` as wide as the game drew it for (1 to 3; enhance::widening()):
    // from the next frame drawn the EFB has enough whole columns for each of the console's that
    // the stretch doesn't blur it (scale x times, rounded up; width_scale() says how many).
    // Lines stay `scale`. As request_scale, it remakes the EFB between two frames.
    void request_widening(float times);
    unsigned width_scale() const;
    // What the graphics memory had no room for since the last call, to be told on the screen (empty: nothing).
    std::string take_notice();
    // The latest external frame buffer copied to `address` (in
    // TRANSFER_SRC_OPTIMAL layout, sampled usage), or null if there's none.
    const qilin::host::Image* xfb(uint32_t address);  // (a held frame's is made now, if nobody has asked for it yet)
    // The picture last given to Display::present_image (xfb()'s or render_between()'s), which the
    // display draws again under the settings menu and for a capture (present_again, capture): it
    // isn't reused or destroyed until another takes its place. Null: the display shows its own.
    void set_shown(const qilin::host::Image* image);
    // The CPU has written the frame buffer at ddress since the last copy to it, and no copy
    // has come for a tenth of a second (JUTException's crash screen, JUTDirectPrint): show the
    // frame buffer in guest memory (video.hpp's take_frame), not xfb()'s picture.
    bool cpu_wrote_xfb(uint32_t address);
    // EFB copies the CPU reads (the small ones: gx::Copy::to_memory) reach
    // guest memory when a later render() finds their frame drawn; this waits
    // for the GPU and writes them now (the tests; the end of a replay).
    void finish_copies();
    // Anisotropic filtering for the game's textures: 1 (the console's), 2, 4,
    // 8 or 16, up to what the GPU allows. Waits for the GPU.
    void set_anisotropy(unsigned level);
    // Added to the LOD bias of each texture with mipmaps (the game's own, 1/32 steps), -2 to 2:
    // below 0 sharper in the distance. 0, the game's alone. Waits for the GPU when it changes.
    void set_lod_bias(float bias);
    void set_field_rate(double hz);  // the game's own: 50 on a console showing PAL (FSR 3's time between pictures)
    void set_texture_filtering(unsigned level, float bias);
    // True colour: an EFB with alpha (six bits a channel on the console, dithered) keeps all
    // eight bits, with no dither. Off, the console's own colour depth. From the next frame.
    void set_true_color(bool on);
    // Multisampling (MSAA), an enhancement: `samples` a pixel, 1 (none, the console's), 2, 4 or 8,
    // at most what the device has (the most below or at it). Polygons' edges are smoothed; what the
    // game reads of the EFB (its copies) is the samples resolved. Applied as request_scale is,
    // between two frames (the GPU idle, the EFB made again with its picture).
    void set_msaa(unsigned samples);
    unsigned msaa() const;      // what set_msaa asked for, after the device's limit
    // Whether a cut-out whose depth is tested before texturing has its alpha test made for each sample too
    // (smoothed edges). Not on Apple's: with the early tests on, an M1 leaves the edges hard with it too.
    // MKDD_EARLY_COVER=0 takes their way elsewhere, to test it.
    static bool early_cover();
    unsigned max_msaa() const;  // the device's most (1: none)
    uint64_t efb_passes() const;  // rendering passes into the EFB begun since the start (tests)
    // AMD FSR 3 (docs/graphics.md, "FSR 3"): `ratio` 0 off, 1 anti-aliasing alone (native), 1.5,
    // 1.7 or 2 the 3D scene drawn that many times smaller and upscaled; `frame_generation` a
    // frame made between each two (take_made); `sharpness` RCAS's, 0 to 1 (below 0: none). From
    // the next frame; the caller asks for it at the game's own frame rate, without multisampling.
    void set_fsr3(float ratio, bool frame_generation, float sharpness);
    // Tried, and not to be had on this device (or it failed): said by take_notice, and MSAA is the one to use.
    bool fsr3_refused() const;
    bool fsr3_frames_refused() const;
    void lose_fsr3_for_test();
    // The frame render() just drew, handed back: kept for FSR 3's motion (the next frame's
    // matrices pair with its) while FSR 3 draws scenes; otherwise it, and the one kept before,
    // go back to the recorder.
    void keep_for_motion(std::unique_ptr<gx::Frame> frame);
    // Frame generation: the picture made between the frame before and the one whose copy to the
    // frame buffer at `address` was drawn last, to be shown before that one's (TRANSFER_SRC_OPTIMAL,
    // as xfb()'s). Given once: null after, and when none was made.
    const qilin::host::Image* take_made(uint32_t address);
    // Write the pipeline cache and the keys met since the last save, now (the
    // program is about to end without its destructors).
    void save_now();
    // Whether a race is on, told before each frame: the pipeline cache's periodic save waits for its end.
    void set_racing(bool on);
    // The same as save_now, by the saver's own thread and not waited for (the app goes to the background).
    void save_soon();
    // The system is short of memory: the images nothing uses just now are given back, rather than kept for the next use.
    void give_back_memory();
    // (Tests.) Pipelines the driver refuses: 1 the general shader's, 2 those of the draws' shapes, 4 the clears'.
    static std::atomic<unsigned> refuse_pipelines_for_test;
    uint64_t draws_undrawn() const;  // draws left out, for want of any pipeline
    // Whether draws may use pipelines specialised to their shape (on unless
    // MKDD_UBERSHADER is set); off, everything draws with the ubershader.
    void set_specialization(bool on);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mkdd


