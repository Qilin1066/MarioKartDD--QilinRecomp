// Frames from the guest to the window (video.hpp).
//
// VI names an external frame buffer; the renderer's EFB copy to that address
// is shown (main.cpp). Without one (no renderer, or a frame buffer the CPU
// wrote), the frame buffer in guest memory is converted on the CPU: YUV
// 4:2:2 (Y0 U Y1 V per pair of pixels, BT.601 studio range).
#include "video.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

#include "gx.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd {
namespace rt = qilin::rt;

namespace {
std::mutex g_lock;
std::condition_variable g_cv;
uint64_t g_sequence = 0;
std::atomic<uint64_t> g_sequence_seen{0};  // g_sequence, for xfb_sequence
uint32_t g_xfb = 0, g_width = 0, g_height = 0;

uint8_t clamp(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

#if defined(__aarch64__) || defined(_M_ARM64)
// Keep the same BT.601 coefficients and rounding as the scalar edge.
uint8x8x4_t yuv_to_rgba(uint8x8_t y, uint8x8_t u, uint8x8_t v) {
    const auto centered = [](uint8x8_t pixels, int16_t center) {
        return vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(pixels)), vdupq_n_s16(center));
    };
    const int16x8_t luma = centered(y, 16), cb = centered(u, 128), cr = centered(v, 128);
    const int32x4_t low = vaddq_s32(vmull_n_s16(vget_low_s16(luma), 298), vdupq_n_s32(128));
    const int32x4_t high = vaddq_s32(vmull_n_s16(vget_high_s16(luma), 298), vdupq_n_s32(128));
    const auto narrow = [](int32x4_t lo, int32x4_t hi) {
        return vqmovn_u16(vcombine_u16(vqshrun_n_s32(lo, 8), vqshrun_n_s32(hi, 8)));
    };
    return {{
        narrow(vmlal_n_s16(low, vget_low_s16(cr), 409), vmlal_n_s16(high, vget_high_s16(cr), 409)),
        narrow(vmlsl_n_s16(vmlsl_n_s16(low, vget_low_s16(cb), 100), vget_low_s16(cr), 208),
               vmlsl_n_s16(vmlsl_n_s16(high, vget_high_s16(cb), 100), vget_high_s16(cr), 208)),
        narrow(vmlal_n_s16(low, vget_low_s16(cb), 516), vmlal_n_s16(high, vget_high_s16(cb), 516)),
        vdup_n_u8(255)
    }};
}
#endif

void decode_xfb(const uint8_t* src, uint8_t* out, size_t pixels) {
#if defined(__aarch64__) || defined(_M_ARM64)
    for (; pixels >= 16; pixels -= 16, src += 32, out += 64) {
        const uint8x8x4_t pairs = vld4_u8(src);
        const uint8x8x2_t y = vzip_u8(pairs.val[0], pairs.val[2]);
        const uint8x8x2_t u = vzip_u8(pairs.val[1], pairs.val[1]);
        const uint8x8x2_t v = vzip_u8(pairs.val[3], pairs.val[3]);
        vst4_u8(out, yuv_to_rgba(y.val[0], u.val[0], v.val[0]));
        vst4_u8(out + 32, yuv_to_rgba(y.val[1], u.val[1], v.val[1]));
    }
#endif
    for (; pixels; pixels -= 2, src += 4, out += 8) {
        const int u = src[1] - 128, v = src[3] - 128;
        const int r = 409 * v + 128, g = 128 - 100 * u - 208 * v, b = 516 * u + 128;
        for (int k = 0; k < 2; ++k) {
            const int y = 298 * (src[2 * k] - 16);  // 1.164 in 8.8
            out[4 * k] = clamp((y + r) >> 8);
            out[4 * k + 1] = clamp((y + g) >> 8);
            out[4 * k + 2] = clamp((y + b) >> 8);
            out[4 * k + 3] = 255;
        }
    }
}
}  // namespace

void show_frame(uint32_t xfb, uint32_t width, uint32_t height) {
    {
        std::lock_guard l(g_lock);
        g_xfb = xfb;
        g_width = width;
        g_height = height;
        ++g_sequence;
        g_sequence_seen.store(g_sequence, std::memory_order_release);
    }
    g_cv.notify_one();
    // The main thread may be waiting for the renderer's next frame, not for this (main.cpp): it
    // shows this picture now, not when a frame comes or its wait ends (up to 4 ms later).
    gx::wake_frame_waiter();
}

uint64_t xfb_sequence() { return g_sequence_seen.load(std::memory_order_acquire); }

bool take_xfb(uint64_t* sequence, unsigned timeout_ms, uint32_t& xfb, uint32_t& width, uint32_t& height) {
    if (timeout_ms == 0 && xfb_sequence() == *sequence) return false;
    std::unique_lock l(g_lock);
    if (g_sequence == *sequence &&
        (timeout_ms == 0 || !g_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return g_sequence != *sequence; })))
        return false;
    *sequence = g_sequence;
    xfb = g_xfb;
    width = g_width;
    height = g_height;
    return true;
}

static uint32_t pitch_of(uint32_t width) { return ((width + 15) / 16) * 32; }
// Whether a frame buffer of at most 65535x65535 lies in MEM1, to its last visible pixel.
static bool in_mem1(uint32_t xfb, uint32_t width, uint32_t height) {
    const uint32_t va = (xfb & 0x3FFFFFFFu) | 0x80000000u;
    return uint64_t{va} + uint64_t{pitch_of(width)} * (height - 1) + ((width + 1) / 2) * 4 <= 0x81800000u;
}

bool take_frame(uint64_t* sequence, unsigned timeout_ms, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    uint32_t xfb;
    if (!take_xfb(sequence, timeout_ms, xfb, width, height)) return false;
    // What isn't in memory is shown black, told once, and the next frame buffer as ever: a stale address or size ended the game.
    const bool too_large = width > UINT16_MAX || height > UINT16_MAX;
    if (too_large || (xfb && width && height && !in_mem1(xfb, width, height))) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed))
            rt::log("video: a %ux%u frame buffer at %08X isn't in MEM1: shown black (said once)", width, height, xfb);
        xfb = 0;
        if (too_large) width = height = 0;
    }
    if (xfb == 0 || width == 0 || height == 0) {  // black
        width = width ? width : 640;
        height = height ? height : 480;
        constexpr uint8_t opaque_black[] = {0, 0, 0, 255};
        rgba.resize(size_t{width} * height * 4);
        for (size_t i = 0; i < rgba.size(); i += 4)
            std::memcpy(rgba.data() + i, opaque_black, sizeof opaque_black);
        return true;
    }
    const uint32_t va = (xfb & 0x3FFFFFFFu) | 0x80000000u;  // physical or uncached: the cached view
    // VI stores scanlines in 32-byte words. The last visible pixel can share its
    // chroma with a padding pixel, so read a complete pair at the edge.
    const uint32_t pitch = pitch_of(width);
    rgba.resize(size_t{width} * height * 4);
    const uint8_t* const base = rt::guest_ptr(va);
    if (pitch == width * 2) {
        decode_xfb(base, rgba.data(), size_t{width} * height);
    } else {
        const uint32_t paired = width & ~1u;
        for (uint32_t row = 0; row < height; ++row) {
            const uint8_t* src = base + size_t{row} * pitch;
            uint8_t* out = rgba.data() + size_t{row} * width * 4;
            decode_xfb(src, out, paired);
            if (paired != width) {
                uint8_t last_pair[8];
                decode_xfb(src + paired * 2, last_pair, 2);
                std::memcpy(out + paired * 4, last_pair, 4);
            }
        }
    }
    return true;
}

}  // namespace mkdd
