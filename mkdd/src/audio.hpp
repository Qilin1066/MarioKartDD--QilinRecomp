// Sound: the DSP's and the audio interface's registers and ARAM (dsp.cpp),
// under the game's own DSP microcode, lifted (dsp_core.hpp; docs/audio.md).
// The game's JAudio, AI and DSP libraries are lifted and drive this hardware
// unchanged.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "qilin/rt/system.hpp"

namespace mkdd {

// Map the DSP (0xCC005000) and AI (0xCC006C00) registers; init_hardware calls it.
void init_audio();

// The OS's interrupt mask changed: set the DSP control register's enables
// for interrupts 5, 6 and 7 (AI DMA, ARAM, DSP) to match, as the OS does.
void dsp_interrupt_enables(uint32_t os_mask);
// The OS's mask for IRQ 8 is reflected in the AI streaming control register.
void ai_interrupt_enable(bool enabled);

// Where the audio DMA's samples go: interleaved left, right, host byte
// order, at `rate` Hz. Called on a guest thread. Without a sink, sound is
// computed and discarded (headless).
using AudioSink = void (*)(const int16_t* left_right, size_t frames, unsigned rate, void* user);
void set_audio_sink(AudioSink sink, void* user);

// command_lists: times the CPU interrupted the DSP (a command or a release of channels).
struct AudioStats {
    uint64_t dma_restarts = 0;  // DMA buffers started again from now after a stall of a buffer or more
    uint64_t dma_periods = 0, frames = 0, command_lists = 0, voices = 0, mails_in = 0, mails_out = 0, dsp_runs = 0;
    uint64_t dsp_ns = 0;  // host time spent in the microcode (measured only while tracing: dsp_trace.cpp)
    // With the DSP on its own thread: the game thread's time waiting on it (while tracing), the
    // times it had to be woken from sleep, and the longest wait (ns).
    uint64_t settle_ns = 0, wakes = 0, settle_worst_ns = 0;
    uint32_t ucode_crc = 0;
};
const AudioStats& audio_stats();

// ARAM: the 16 MB of audio memory behind the DSP, as bytes at their ARAM
// addresses. The DSP's accelerator reads sample data from it; the AR library
// (or its replacement) fills it. Zeroed at start; valid for the program's life.
inline constexpr size_t kAramSize = 16u << 20;
uint8_t* aram_base();

// The 26-bit DMA address and count registers are aligned to 32 bytes.
inline constexpr uint32_t kAramDmaMask = 0x03FFFFE0u;

// ARAM transfers take 246 cycles of the 486 MHz CPU per 32-byte block.
inline constexpr uint64_t aram_dma_ticks(uint32_t bytes, uint64_t timer_hz) {
    return uint64_t{bytes / 32} * 246 * timer_hz / 486000000u;
}

// (MKDD_DSP_RECORD: told of what the CPU puts in ARAM.)
inline void (*g_aram_written)(uint32_t at, const uint8_t* data, uint32_t bytes) = nullptr;

// Both the native AR API and the DSP registers use the same physical ARAM.
inline void copy_aram_dma(std::span<uint8_t> main, uint32_t aram_address, bool from_aram) {
    if (main.empty()) return;
    auto* const aram = aram_base();
    size_t offset = aram_address % kAramSize;
    while (!main.empty()) {
        const size_t bytes = std::min(main.size(), kAramSize - offset);
        if (from_aram) std::memcpy(main.data(), aram + offset, bytes);
        else {
            std::memcpy(aram + offset, main.data(), bytes);
            if (g_aram_written) [[unlikely]] g_aram_written(static_cast<uint32_t>(offset), main.data(), static_cast<uint32_t>(bytes));
        }
        main = main.subspan(bytes);
        offset = 0;
    }
}

namespace dsp {
// Guest memory at a physical address (the segment bits are ignored).
uint8_t* physical(qilin::rt::Cpu* c, uint32_t address, uint32_t size);

// Development: MKDD_AUDIO_DUMP and MKDD_AUDIO_TRACE (dsp_trace.cpp). init() is true if either is set.
namespace trace {
bool init();
void event(const char* what, uint32_t value);
void samples(const int16_t* left_right, size_t frames, unsigned rate);
void dma(unsigned control, unsigned at, unsigned words, const uint8_t* main);
void mail_from_dsp(uint32_t mail);
void mail_to_dsp(uint32_t mail, bool lifted);
void interrupt_dsp(uint32_t waiting_mail);
// The worst, in microseconds, since last asked (dsp.cpp): the timers not polled; a finished DMA
// buffer noticed late; from the AI DMA interrupt to JAudio's request for the next frame.
struct Lateness {
    uint32_t poll_gap_us, dma_late_us, request_us;
};
Lateness take_lateness();
}  // namespace trace
}  // namespace dsp

}  // namespace mkdd
