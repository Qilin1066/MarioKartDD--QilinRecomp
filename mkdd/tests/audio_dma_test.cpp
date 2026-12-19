// Exercise the real audio registers and DMA clock with synthetic stereo data.
#include "audio.hpp"
#include "device_harness.hpp"
#include "hw.hpp"
#include "priority.hpp"

namespace {
std::vector<mkdd::MmioRange> ranges;
unsigned interrupts = 0;
std::vector<int16_t> played;
}
namespace mkdd {
void map_mmio(const MmioRange& range) { ranges.push_back(range); }
uint32_t interrupt_mask() { return 0; }
void wake_idle() {}
bool set_this_thread_priority(Priority) { return true; }
bool call_interrupt_handler(qilin::rt::Cpu& c, uint32_t n) {
    harness::check(n == 5, "audio DMA uses interrupt 5");
    ++interrupts;
    ranges[0].write(c, 0xCC00500A, 0x18, 2); // acknowledge AID, retain its enable
    return true;
}
}
int main(int argc, char**) {
    using namespace harness;
    namespace rt = qilin::rt;
    rt::init({{}, {}});
    auto c = rt::new_cpu();
    if (argc > 1) {
        (void)mkdd::dsp::physical(&c, 0x80000004, UINT32_MAX);
        return 1;
    }
    check(mkdd::dsp::physical(&c, 0x817FFFFF, 1) == rt::guest_ptr(0x817FFFFF),
          "the DSP can read the last byte of main memory");
    mkdd::init_audio();
    mkdd::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void*) {
        check(rate == 32000 && frames == 160, "DMA delivers a 5 ms stereo buffer at 32 kHz");
        played.insert(played.end(), lr, lr + 2 * frames);
    }, nullptr);
    const auto write = [&](uint32_t offset, uint32_t v) { ranges[0].write(c, 0xCC005000 + offset, v, 2); };
    constexpr uint32_t a = 0x00100000, b = 0x00101000;
    for (uint32_t i = 0; i < 160; ++i) {
        rt::poke16(0x80000000 + a + i * 4, 200);
        rt::poke16(0x80000000 + a + i * 4 + 2, 100);
        rt::poke16(0x80000000 + b + i * 4, 400);
        rt::poke16(0x80000000 + b + i * 4 + 2, 300);
    }
    write(0x0A, 0x10);
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    write(0x36, 0x8000 | 20);
    deliver(c);
    check(interrupts == 1, "starting DMA requests the next buffer immediately");
    write(0x30, b >> 16); write(0x32, b & 0xFFFF);
    advance(c, ms(5));
    check(played.size() == 320 && played[0] == 100 && played[1] == 200, "DMA preserves left/right order");
    check(interrupts == 2, "a completed buffer requests fresh sound");
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    // A shader compilation or disc stall keeps the guest from polling for 150 ms.
    // Poll once on return: request fresh sound now, without replaying old buffers.
    now += ms(150);
    deliver(c);
    check(interrupts == 3, "a long stall immediately requests fresh sound");
    check(next_deadline() == now + ms(5), "the next DMA period starts at the recovery time");
    const auto recovered = played.size();
    check(recovered == 320, "recovery discards the stale buffer instead of repeating it");
    advance(c, ms(5));
    check(interrupts == 4 && played.size() == recovered + 320 && played[recovered] == 100 && played[recovered + 1] == 200,
          "the reloaded buffer plays normally after recovery");
    write(0x36, 0);
    advance(c, ms(20));
    check(interrupts == 4, "stopping DMA stops its clock");
    const auto ai_write = [&](uint32_t v) { ranges[1].write(c, 0xCC006C00, v, 4); };
    const auto counter = [&] { return ranges[1].read(c, 0xCC006C08, 4); };
    ai_write(0x41); // running, stream at 32 kHz, DMA at 32 kHz
    advance(c, ms(10));
    check(counter() == 320, "the AI stream counter advances at 32 kHz");
    ai_write(0x43); // stream changes to 48 kHz while still running
    check(counter() == 320, "changing stream rate preserves the current sample count");
    advance(c, ms(10));
    check(counter() == 800, "only subsequent time is counted at the new stream rate");
    ai_write(0x42); // stop, retain the stream rate
    advance(c, ms(10));
    check(counter() == 800, "a stopped stream counter keeps its count");
    ai_write(0x63); // restart and reset
    advance(c, ms(3));
    check(counter() == 144, "counter reset starts counting anew at the selected rate");
    ai_write(0x63);
    constexpr uint64_t long_seconds = 200ull * 24 * 60 * 60;
    now += long_seconds * mkdd::kTimerHz;
    check(counter() == static_cast<uint32_t>(long_seconds * 48000), "the AI sample counter tracks long runs modulo 32 bits");

    // A loop polling the running counter (the SDK's AI initialisation, timing one step after a rate
    // change) wakes at its next step: while it is read, that step is a deadline.
    now += ms(1);  // (the reads above are past)
    ai_write(0x63);
    check(next_deadline() == UINT64_MAX, "a counter nobody reads sets no deadline");
    const uint64_t reset_at = now;
    check(counter() == 0 && next_deadline() == reset_at + 844, "a read counter's next step at 48 kHz (20.8 us) is a deadline");
    now = next_deadline();
    check(counter() == 1, "the counter has stepped at that deadline");
    check(next_deadline() == reset_at + 1688, "and the step after it is the next");
    ai_write(0x41);  // the stream at 32 kHz, the count kept
    const uint64_t changed_at = now;
    check(counter() == 1 && next_deadline() == changed_at + 1266, "after a rate change, the step at 32 kHz (31.25 us)");
    now += ms(1);
    check(next_deadline() == UINT64_MAX, "no deadline once the counter isn't being read");
    ai_write(0x40);  // stopped
    (void)counter();
    check(next_deadline() == UINT64_MAX, "a stopped counter's reads set none");

    mkdd::dsp::trace::take_lateness();
    ai_write(0x40);
    write(0x36, 0x8000 | 20);
    deliver(c);
    check(mkdd::dsp::trace::take_lateness().poll_gap_us == 0,
          "the first poll after a DMA restart excludes the stopped interval");
    now += ms(2 * 60 * 60 * 1000);
    deliver(c);
    const auto late = mkdd::dsp::trace::take_lateness();
    check(late.poll_gap_us == UINT32_MAX && late.dma_late_us == UINT32_MAX,
          "long timing diagnostics saturate instead of rolling over");
    const auto remaining = [&] { return ranges[0].read(c, 0xCC00503A, 2); };
    check(remaining() == 19, "the reloaded buffer starts with all blocks remaining");
    now += uint64_t{1} << 58;
    check(remaining() == 0, "a long unpolled interval cannot make DMA blocks reappear");

    write(0x36, 0);
    std::vector<size_t> delivered_frames;
    mkdd::set_audio_sink([](const int16_t*, size_t frames, unsigned rate, void* user) {
        check(rate == 48000, "the active DMA buffer uses the new rate");
        static_cast<std::vector<size_t>*>(user)->push_back(frames);
    }, &delivered_frames);
    write(0x36, 0x8000 | 20);
    const uint64_t started = now;
    ai_write(0);  // keep the stream stopped and change the active DMA rate to 48 kHz
    write(0x36, 0x8000 | 12);  // the current buffer stays at 20 blocks until it finishes
    constexpr uint64_t first_ticks = 160 * mkdd::kTimerHz / 48000;
    constexpr uint64_t second_ticks = 96 * mkdd::kTimerHz / 48000;
    check(next_deadline() == started + first_ticks, "a rate change updates the current DMA deadline");
    advance(c, first_ticks - 1);
    check(delivered_frames.empty(), "the active buffer has not ended one tick before the deadline");
    advance(c, 1);
    check(next_deadline() == now + second_ticks, "reloading a different block count updates the DMA deadline");
    advance(c, second_ticks);
    check(delivered_frames == std::vector<size_t>{160, 96}, "both the current and reloaded DMA buffers play");
    return failures ? 1 : 0;
}
