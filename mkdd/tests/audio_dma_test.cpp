// Exercise the real audio registers and DMA clock with synthetic stereo data.
#include "audio.hpp"
#include "device_harness.hpp"
#include "hw.hpp"
#include "priority.hpp"

namespace {
std::vector<mkdd::MmioRange> ranges;
unsigned interrupts = 0;
unsigned aram_interrupts = 0;
unsigned ai_interrupts = 0;
uint32_t os_mask = 0;
std::vector<int16_t> played;
}
namespace mkdd {
void map_mmio(const MmioRange& range) { ranges.push_back(range); }
uint32_t interrupt_mask() { return os_mask; }
void wake_idle() {}
bool set_this_thread_priority(Priority) { return true; }
void join_performance_session() {}
bool call_interrupt_handler(qilin::rt::Cpu& c, uint32_t n) {
    if (n == 6) {
        ++aram_interrupts;
        ranges[0].write(c, 0xCC00500A, 0x60, 2); // acknowledge ARAM, retain its enable
        return true;
    }
    if (n == 8) {
        ++ai_interrupts;
        const uint32_t control = ranges[1].read(c, 0xCC006C00, 4);
        ranges[1].write(c, 0xCC006C00, control | 8, 4);
        return true;
    }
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
    const auto ai_write_raw = [&](uint32_t v) { ranges[1].write(c, 0xCC006C00, v, 4); };
    const auto ai_write = [&](uint32_t v) { ai_write_raw(v | 0x10); }; // hold compare while testing the other clocks
    const auto counter = [&] { return ranges[1].read(c, 0xCC006C08, 4); };
    now = 0;
    ai_write(0x63);
    check(counter() == 0 && next_deadline() == 844, "a sample-counter read at time-base zero starts a watch");
    ai_write(0x40);
    now = 1000;
    mkdd::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void*) {
        check(rate == 32000 && frames == 160, "DMA delivers a 5 ms stereo buffer at 32 kHz");
        played.insert(played.end(), lr, lr + 2 * frames);
    }, nullptr);
    const auto write = [&](uint32_t offset, uint32_t v) { ranges[0].write(c, 0xCC005000 + offset, v, 2); };
    const auto read = [&](uint32_t offset) { return ranges[0].read(c, 0xCC005000 + offset, 2); };
    check(read(0x16) == 1 && read(0x1A) == 156, "ARAM starts ready with the default refresh rate");
    write(0x16, 0xFFFF);
    check(read(0x16) == 1, "the ARAM mode register is read-only");
    write(0x12, 0xFFFF);
    write(0x1A, 0xFFFF);
    check(read(0x12) == 0x7F && read(0x1A) == 0x7FF, "ARAM info and refresh writes discard reserved bits");
    write(0x12, 0);
    write(0x1A, 156);

    constexpr uint32_t a = 0x00100000, b = 0x00101000;
    std::memset(rt::guest_ptr(0x80000000 + a), 0x12, 32);
    std::memset(rt::guest_ptr(0x80000000 + a + 32), 0x34, 32);
    write(0x20, (a >> 16) | 0x0400);
    write(0x22, (a & 0xFFFF) | 0x11);
    write(0x24, 0x04FF);
    write(0x26, 0xFFFF);
    write(0x28, 0x0400);
    write(0x0A, 0x40); // ARAM completion interrupt enabled
    const uint64_t aram_start = now;
    write(0x2A, 0x47);
    check(std::memcmp(mkdd::aram_base() + mkdd::kAramSize - 32, rt::guest_ptr(0x80000000 + a), 32) == 0 &&
              std::memcmp(mkdd::aram_base(), rt::guest_ptr(0x80000000 + a + 32), 32) == 0,
          "DSP ARAM register masks and wrapping match the native DMA path");
    check((read(0x0A) & 0x220) == 0x200 && last_noted_deadline == aram_start + 41,
          "a 64-byte ARAM transfer sets busy and schedules completion 41 ticks later");
    advance(c, 40);
    check(aram_interrupts == 0 && (read(0x0A) & 0x220) == 0x200,
          "the ARAM transfer is still busy one tick before completion");
    advance(c, 1);
    check(aram_interrupts == 1 && (read(0x0A) & 0x220) == 0 && next_deadline() == UINT64_MAX,
          "ARAM completion clears busy and raises one acknowledged interrupt");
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
    // A shorter stall, past a whole buffer (12 ms against 5): the finished buffer plays and the clock
    // starts again from now, as the retraces do, instead of asking for the missed buffer at once.
    const auto restarts = mkdd::audio_stats().dma_restarts;
    now += ms(12);
    deliver(c);
    check(interrupts == 5 && played.size() == recovered + 640 && next_deadline() == now + ms(5) &&
              mkdd::audio_stats().dma_restarts == restarts + 1,
          "a stall of more than a buffer plays the finished one and starts again from now, without catching up");
    now += ms(8);  // 3 ms late, under a buffer: kept on its schedule
    deliver(c);
    check(interrupts == 6 && next_deadline() == now + ms(2) && mkdd::audio_stats().dma_restarts == restarts + 1,
          "a buffer less than a period late keeps the clock's schedule");
    advance(c, ms(2));  // to the buffer's end, so the stop below has no prefix to play
    write(0x36, 0);
    advance(c, ms(20));
    check(interrupts == 7, "stopping DMA stops its clock");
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
    last_noted_deadline = UINT64_MAX;
    check(counter() == 0 && next_deadline() == reset_at + 844, "a read counter's next step at 48 kHz (20.8 us) is a deadline");
    check(last_noted_deadline == reset_at + 844, "opening a counter watch publishes the first step before the next timer poll");
    now = next_deadline();
    check(counter() == 1, "the counter has stepped at that deadline");
    check(next_deadline() == reset_at + 1688, "and the step after it is the next");
    ai_write(0x41);  // the stream at 32 kHz, the count kept
    const uint64_t changed_at = now;
    check(counter() == 1 && next_deadline() == changed_at + 1266, "after a rate change, the step at 32 kHz (31.25 us)");
    last_noted_deadline = UINT64_MAX;
    ai_write(0x43);
    check(last_noted_deadline == changed_at + 844, "a faster live counter publishes the retimed step");
    last_noted_deadline = UINT64_MAX;
    ranges[1].write(c, 0xCC006C08, 12, 4);
    check(counter() == 12 && last_noted_deadline == changed_at + 844, "overwriting a watched counter publishes its new phase");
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

    ranges[1].write(c, 0xCC006C04, 0xCAFE3421, 4);
    check(ranges[1].read(c, 0xCC006C04, 4) == 0x3421, "AI volume retains only the two channel bytes");

    write(0x36, 0);
    write(0x30, 0xF410);
    check(read(0x30) == 0x0010, "the GameCube audio DMA address discards reserved upper bits");
    struct Chunk { unsigned rate; size_t frames; int16_t first, last; };
    std::vector<Chunk> chunks;
    mkdd::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void* out) {
        static_cast<std::vector<Chunk>*>(out)->push_back({rate, frames, lr[0], lr[2 * (frames - 1)]});
    }, &chunks);
    for (uint32_t i = 0; i < 160; ++i) rt::poke16(0x80000000 + a + i * 4 + 2, static_cast<uint16_t>(1000 + i));
    const auto before = mkdd::audio_stats();
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    write(0x36, 0x8000 | 20);
    deliver(c);
    const unsigned irq_before_change = interrupts;
    write(0x30, b >> 16); write(0x32, b & 0xFFFF);
    advance(c, 40502); // 32 frames and two time-base ticks at 32 kHz
    ai_write(0);      // change the live AID clock to 48 kHz
    check(chunks.size() == 1 && chunks[0].rate == 32000 && chunks[0].frames == 32 && chunks[0].first == 1000 && chunks[0].last == 1031,
          "a live DMA rate change delivers the played prefix at its original rate");
    check(remaining() == 15 && next_deadline() == now + 107999 && last_noted_deadline == now + 107999,
          "the new DMA deadline preserves the elapsed blocks and fractional frame");
    advance(c, 107998);
    check(interrupts == irq_before_change, "a retimed buffer does not complete before its remaining frames play");
    advance(c, 1);
    check(interrupts == irq_before_change + 1 && chunks.size() == 2 && chunks[1].rate == 48000 && chunks[1].frames == 128 &&
              chunks[1].first == 1032 && chunks[1].last == 1159,
          "completion delivers the remaining latched samples at the new rate and requests a fresh buffer");
    check(mkdd::audio_stats().dma_periods == before.dma_periods + 1 && mkdd::audio_stats().frames == before.frames + 160,
          "a split buffer still counts as one DMA period and delivers every frame once");

    write(0x36, 0);
    const auto ai_control = [&] { return ranges[1].read(c, 0xCC006C00, 4); };
    const auto ai_compare = [&](uint32_t target) { ranges[1].write(c, 0xCC006C0C, target, 4); };
    ai_write_raw(0x60);
    ai_compare(4);
    ai_write_raw(0x41); // run at 32 kHz with the device interrupt masked
    check(next_deadline() == now + 5063 && last_noted_deadline == now + 5063, "the AI compare publishes its exact fourth-sample deadline");
    advance(c, 5062);
    check((ai_control() & 8) == 0 && ai_interrupts == 0, "AI compare stays clear until the target sample arrives");
    advance(c, 1);
    check((ai_control() & 8) != 0 && ai_interrupts == 0, "AI compare latches while the device interrupt is masked");

    os_mask = 0x80000000u >> 8;
    ai_write_raw(0x45); // enable the device line while the OS still masks it
    deliver(c);
    check((ai_control() & 0xC) == 0xC && ai_interrupts == 0, "the OS mask also suppresses delivery of a latched AI interrupt");
    mkdd::ai_interrupt_enable(false);
    check((ai_control() & 0xC) == 8, "OS masking clears the AI enable and preserves the pending flag");
    os_mask = 0;
    mkdd::ai_interrupt_enable(true);
    deliver(c);
    check(ai_interrupts == 1 && (ai_control() & 0xC) == 4, "OS unmasking delivers IRQ 8 and a write-one acknowledgment clears it");

    ai_write_raw(0x75); // reset and run with the comparison flag held
    ai_compare(3);
    advance(c, ms(1));
    check(ai_interrupts == 1 && (ai_control() & 8) == 0 && next_deadline() == UINT64_MAX,
          "AI hold leaves the flag clear while the counter passes the comparison value");

    ai_write_raw(0x44);
    ranges[1].write(c, 0xCC006C08, UINT32_MAX - 1, 4);
    ai_compare(0);
    ai_write_raw(0x45);
    check(next_deadline() == now + 2532, "a comparison beyond counter wrap is exactly two samples away");
    now += ms(1); // a host stall skips the exact matching value
    deliver(c);
    check(ai_interrupts == 2 && (ai_control() & 8) == 0, "a late poll delivers a wrapped comparison once even after the counter passes it");

    ai_write_raw(0x65);
    ai_compare(6);
    advance(c, 2532);
    ai_write_raw(0x47); // two samples elapsed at 32 kHz; switch to 48 kHz
    check(next_deadline() == now + 3375 && last_noted_deadline == now + 3375, "a stream clock change retimes the remaining AI samples");
    advance(c, 3375);
    check(ai_interrupts == 3 && (ai_control() & 8) == 0, "the retimed comparison delivers once at the new rate");
    ai_write(0x40);  // stopped stream, 32 kHz DMA
    chunks.clear();
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    write(0x36, 0x8000 | 20);
    advance(c, ms(1));
    const unsigned stop_irqs = interrupts;
    const auto stop_stats = mkdd::audio_stats();
    write(0x36, 0);
    check(chunks.size() == 1 && chunks[0].rate == 32000 && chunks[0].frames == 32 &&
              chunks[0].first == 1000 && chunks[0].last == 1031,
          "stopping DMA delivers only the samples already played in the current buffer");
    const auto chunks_at_stop = chunks.size();
    write(0x36, 0);
    advance(c, ms(10));
    check(chunks.size() == chunks_at_stop && interrupts == stop_irqs && next_deadline() == UINT64_MAX &&
              mkdd::audio_stats().dma_periods == stop_stats.dma_periods,
          "a DMA stop sends the prefix once and does not complete the unfinished buffer");

    chunks.clear();
    write(0x30, b >> 16); write(0x32, b & 0xFFFF);
    write(0x36, 0x8000 | 20);
    advance(c, ms(2));
    write(0x0A, 0x11);  // DSP reset also disables DMA
    check(read(0x36) == 0 && next_deadline() == UINT64_MAX && chunks.size() == 1 &&
              chunks[0].frames == 64 && chunks[0].first == 300 && chunks[0].last == 300,
          "DSP reset delivers the new buffer's elapsed prefix before disabling DMA");

    chunks.clear();
    write(0x36, 0x8000 | 20);
    deliver(c);
    now += ms(150);
    write(0x36, 0);
    check(chunks.empty(), "stopping after a host stall does not output stale audio");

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
