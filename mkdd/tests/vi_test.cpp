// The video interface's replacements (vi.cpp): which frame buffer they answer
// for, with the rest of the runtime stood in for below.
#include <cstdio>
#include <cstring>

#include "builds.hpp"
#include "audio.hpp"
#include "boot.hpp"
#include "gpu.hpp"
#include "os.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "threads.hpp"
#include "video.hpp"

namespace rt = qilin::rt;

namespace mkdd {
namespace gx {
RecorderStats& recorder_stats() {
    static RecorderStats s{};
    return s;
}
void request_frame_end(int) {}
PackStats texture_pack_stats() { return {}; }
}  // namespace gx
const AudioStats& audio_stats() {
    static const AudioStats s{};
    return s;
}
Stats gpu_stats() { return {}; }
uint64_t fifo_wait_ns() { return 0; }
void show_frame(uint32_t, uint32_t, uint32_t) {}
void post_interrupt(std::function<void(rt::Cpu&)>) {}
void add_timer_source(std::function<void()>, std::function<uint64_t()>, bool) {}
uint64_t idle_time_ns() { return 0; }
uint64_t idle_spin_ns() { return 0; }
uint64_t time_base() { return 0; }
uint64_t steady_ns_at(uint64_t) { return 0; }
void park_if_requested() {}
uint64_t poll_point_count() { return 0; }
uint64_t poll_clock_count() { return 0; }
void guest_callback(rt::Cpu&, uint32_t, uint32_t, uint32_t) {}
void wait_on(rt::Cpu&, uint32_t) {}
void wake_all(rt::Cpu&, uint32_t) {}
void log_threads() {}
void log_dvd_state() {}
bool sram_eurgb60() { return false; }  // (os.cpp's: a console saved at 50 Hz)
}  // namespace mkdd

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    rt::init({{}, {}});
    auto cpu = rt::new_cpu();
    const auto vi = [&](const char* name, uint32_t a = 0) {
        cpu.r[3] = a;
        for (const auto& r : mkdd::vi_replacements())
            if (std::strcmp(name, r.name) == 0) {
                r.fn(cpu);
                return cpu.r[3];
            }
        std::fprintf(stderr, "unknown replacement: %s\n", name);
        ++failures;
        return 0xDEADBEEFu;
    };
    constexpr uint32_t a = 0x80400000u, b = 0x80500000u;

    // The SDK's VIGetNextFrameBuffer (800B0514) reads NextBufAddr, which only VIFlush
    // (800B0480) sets from the buffer VISetNextFrameBuffer (800B04CC) noted.
    vi("VISetNextFrameBuffer", a);
    check(vi("VIGetNextFrameBuffer") == 0, "a buffer set but not flushed isn't the next one");
    vi("VIFlush");
    check(vi("VIGetNextFrameBuffer") == a, "the flush makes it the next one");
    vi("VISetNextFrameBuffer", b);
    check(vi("VIGetNextFrameBuffer") == a, "a new buffer set waits for its flush");
    vi("VIFlush");
    check(vi("VIGetNextFrameBuffer") == b, "and is the next one after it");
    check(vi("VIGetCurrentFrameBuffer") == 0, "nothing is shown before a retrace");
    return failures ? 1 : 0;
}
