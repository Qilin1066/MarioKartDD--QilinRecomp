// Actual SDL callbacks run concurrently with producers; ctest bounds hangs. Then the latency
// setting: how much sound is queued for each, measured with the game's own cadence (5 ms of
// sound at a time), and that running dry is counted.
#include "qilin/host/audio.hpp"
#include "qilin/host/device_names.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
// Pushes 5 ms of sound every 5 ms by the clock (as the game's AX frames come) until `stop`,
// leaving out `gap_ms` once after `gap_at` pushes.
void play(qilin::host::AudioOut& out, const std::atomic<bool>& stop, int gap_at = -1, int gap_ms = 0) {
    std::vector<int16_t> samples(160 * 2, 0);
    uint64_t next = SDL_GetTicksNS();
    for (int i = 0; !stop.load(); ++i) {
        if (i == gap_at) next += uint64_t(gap_ms) * 1'000'000;
        out.push(samples.data(), 160, 32000);
        next += 5'000'000;
        // (SDL_DelayPrecise: to the tenth of a millisecond; a plain sleep on Windows can come 15 ms late.)
        if (const uint64_t now = SDL_GetTicksNS(); next > now) SDL_DelayPrecise(next - now);
    }
}
// The stats from now on, added up: over at least `least_ms`, then until the device has called back,
// at most 5 s more. (A fixed wait failed under load: the device's thread can get no time for 100 ms
// and more, so the callbacks read 0. Nothing is pushed here: the pushes are counted, and pushing
// with no callback for a second would take the device for lost.)
qilin::host::AudioOut::Stats stats_after(qilin::host::AudioOut& out, unsigned least_ms) {
    qilin::host::AudioOut::Stats total{};
    double queued_ms = 0;
    const uint64_t start = SDL_GetTicksNS(), least = uint64_t(least_ms) * 1'000'000, most = least + 5'000'000'000;
    for (uint64_t waited = 0; waited < least || (total.callbacks == 0 && waited < most); waited = SDL_GetTicksNS() - start) {
        SDL_Delay(10);
        const auto s = out.take_stats();
        queued_ms += s.average_ms * s.pushes;
        total.max_ms = s.max_ms > total.max_ms ? s.max_ms : total.max_ms;
        total.ratio = s.ratio;
        total.dropped_ms += s.dropped_ms;
        total.pushes += s.pushes, total.empty += s.empty, total.dropped += s.dropped, total.callbacks += s.callbacks;
    }
    total.average_ms = total.pushes ? queued_ms / total.pushes : 0;
    return total;
}
// Multiple samples in one reporting interval must describe the same pushes.
bool consistent_audio_stats() {
    constexpr unsigned pushes = 8000;
    qilin::host::AudioOut out;
    std::vector<int16_t> samples(2048 * 2, 0);
    std::atomic<bool> done{false};
    std::thread producer([&] {
        for (unsigned i = 0; i < pushes; ++i) out.push(samples.data(), 2048, 32000);
        done.store(true, std::memory_order_release);
    });
    bool consistent = true;
    unsigned total = 0;
    const auto collect = [&] {
        const auto stats = out.take_stats();
        consistent &= stats.average_ms <= stats.max_ms + 1e-9 &&
                      (stats.pushes > 0 || stats.max_ms == 0.0) &&
                      (stats.dropped > 0 || stats.dropped_ms == 0.0);
        total += stats.pushes;
    };
    while (!done.load(std::memory_order_acquire)) {
        collect();
        std::this_thread::yield();
    }
    producer.join();
    collect();
    if (consistent && total == pushes) return true;
    std::printf("FAIL inconsistent audio queue snapshots (%u/%u pushes)\n", total, pushes);
    return false;
}
}  // namespace

// keep_playing's note about the device. (More sound held because the queue keeps running dry, on a busy
// computer, is another matter: audio_transition_test has that.)
static std::string device_note(qilin::host::AudioOut& out) {
    std::string note = out.keep_playing();
    return note.find("is held") == std::string::npos ? note : std::string();
}
// The queue's target for the least latency and `period`, whatever was added for running dry.
static bool target_follows(const qilin::host::AudioOut& out, double period) {
    const double base = qilin::host::audio_limits(qilin::host::AudioOut::kLeastLatencyMs, period).target_ms;
    for (int more = 0; more <= qilin::host::AudioCushion::kMostMs; more += qilin::host::AudioCushion::kStepMs)
        if (std::fabs(out.target_ms() - (base + more)) < 1e-9) return true;
    return false;
}

int main(int argc, char** argv) {
    using qilin::host::AudioOut;
    if (argc == 2 && std::string_view(argv[1]) == "--stats-only") {
        if (!consistent_audio_stats()) return 1;
        std::puts("concurrent audio queue snapshots: passed");
        return 0;
    }
    if (qilin::host::distinct_device_names({"Output", "Output", "", "Output (2)", "Output", "Other", "Other"}) !=
        std::vector<std::string>{"Output", "Output (3)", "", "Output (2)", "Output (4)", "Other", "Other (2)"}) {
        std::puts("FAIL duplicate device names should leave the original numbered name available");
        return 1;
    }
    {
        AudioOut::Options options;
        options.device = "the system's default device";
        AudioOut out(options);
        if (out.device_name() != options.device || out.on_named_device_for_test()) {
            std::puts("FAIL the fallback display name should not make it a named device");
            return 1;
        }
    }
    // The surround decoder's rear band limit: 3 dB down at 7 kHz, at either of the game's rates.
    for (const unsigned rate : {32000u, 48000u}) {
        const auto rear_peak = [rate](double hz) {
            qilin::host::SurroundDecoder dec;
            dec.set_rate(rate);
            const size_t n = rate / 10;
            std::vector<int16_t> in(n * 2), out(n * 6);
            for (size_t i = 0; i < n; ++i) {
                const auto v = static_cast<int16_t>(std::lround(8000.0 * std::sin(2.0 * 3.14159265358979 * hz * double(i) / double(rate))));
                in[2 * i] = v, in[2 * i + 1] = static_cast<int16_t>(-v);
            }
            dec.decode(in.data(), n, out.data());
            int most = 0;
            for (size_t i = n / 5; i < n; ++i) most = std::max(most, std::abs(int(out[i * 6 + 4])));
            return double(most);
        };
        const double ratio = rear_peak(7000.0) / rear_peak(200.0);
        if (ratio < 0.66 || ratio > 0.75) {
            std::printf("FAIL the rear at 7 kHz is %.3f of its level at 200 Hz (%u Hz), not 3 dB down\n", ratio, rate);
            return 1;
        }
    }
    for (int cycle = 0; cycle < 3; ++cycle) {
        AudioOut::Options options;
        if (cycle == 2) options.output = qilin::host::SoundOutput::surround;
        AudioOut out(options);
        if (out.surround() != (cycle == 2)) return 1;
        std::vector<int16_t> samples(8192 * 2, 1000);
        std::thread producer([&] {
            for (int i = 0; i < 300; ++i) {
                const unsigned rate = i % 2 ? 48000u : 32000u;
                out.push(samples.data(), 4096, rate);
                SDL_Delay(1);
            }
        });
        std::thread second([&] { for (int i = 0; i < 100; ++i) { out.push(samples.data(), 160, 32000); SDL_Delay(2); } });
        for (unsigned i = 0; i < 200; ++i) { out.set_volume(i % 101, i % 3 == 0); SDL_Delay(1); }
        producer.join(); second.join();
        out.push(samples.data(), 8192, 32000);
        const auto stats = stats_after(out, 60);
        if (stats.callbacks == 0 || stats.dropped == 0 || stats.pushes != 401 || stats.ratio < .995 || stats.ratio > 1.005) {
            std::printf("FAIL callbacks=%u drops=%u pushes=%u ratio=%f\n", stats.callbacks, stats.dropped, stats.pushes, stats.ratio);
            return 1;
        }
        out.push(nullptr, 0, 0);
    }
    std::puts("concurrent callbacks, format changes, volume and shutdown: passed");
    {
        // Another latency, output and device from the menu, while the game pushes on: taken without a restart.
        AudioOut out;
        std::vector<int16_t> samples(160 * 2, 1000);
        std::atomic<bool> stop{false};
        std::thread producer([&] {
            while (!stop.load()) {
                out.push(samples.data(), 160, 32000);
                SDL_Delay(5);
            }
        });
        const auto changed = [&](const AudioOut::Options& o) {  // the note, once it is there
            std::string note;
            const uint64_t by = SDL_GetTicks() + 5000;
            while (!out.change(o) && SDL_GetTicks() < by) (void)out.keep_playing(), SDL_Delay(5);
            while ((note = out.keep_playing()).empty() && SDL_GetTicks() < by) SDL_Delay(5);
            return note;
        };
        AudioOut::Options o;
        o.latency_ms = 150;
        const std::string longer = changed(o);
        const bool held = out.target_ms() == 150 && longer.contains("as chosen");
        o.output = qilin::host::SoundOutput::surround;
        (void)changed(o);
        const bool wide = out.surround();
        o.device = "a device that isn't there";
        (void)changed(o);
        const bool fell_back = out.on_default() && !out.silent();
        const auto before = stats_after(out, 1).callbacks;
        const auto after = stats_after(out, 200);
        stop = true;
        producer.join();
        if (!held || !wide || !fell_back || !after.callbacks || !out.change(o)) {
            std::printf("FAIL a change from the menu: latency %d, surround %d, default %d, callbacks %u then %u (%s)\n", held, wide, fell_back, before,
                        after.callbacks, longer.c_str());
            return 1;
        }
        std::puts("another latency, output and device while playing: passed");
    }
    {
        // A device that stops asking for sound (unplugged) is left for the default, while the game pushes on.
        AudioOut out;
        std::vector<int16_t> samples(160 * 2, 1000);
        std::atomic<bool> stop{false};
        std::thread producer([&] {
            while (!stop.load()) {
                out.push(samples.data(), 160, 32000);
                SDL_Delay(5);
            }
        });
        std::string note;
        for (int i = 0; i < 120 && note.empty(); ++i) note = device_note(out), SDL_Delay(10);  // 1.2 s of a live device
        if (!note.empty()) {
            std::printf("FAIL a playing device was taken for lost: %s\n", note.c_str());
            return 1;
        }
        out.stop_device_for_test();
        for (int i = 0; i < 400 && note.empty(); ++i) note = device_note(out), SDL_Delay(10);
        if (note.find("now on") == std::string::npos) {
            std::printf("FAIL a silent device wasn't replaced (%s)\n", note.c_str());
            return 1;
        }
        out.take_stats();
        const auto stats = stats_after(out, 300);
        stop.store(true);
        producer.join();
        if (stats.callbacks == 0 || stats.pushes == 0) {
            std::printf("FAIL the new device doesn't play: callbacks=%u pushes=%u\n", stats.callbacks, stats.pushes);
            return 1;
        }
        std::printf("a lost device: %s; then %u callbacks in 300 ms or more\n", note.c_str(), stats.callbacks);
    }
    {
        AudioOut out;
        const auto original = out.stream_device_for_test();
        if (!original) return 1;
        out.device_removed(original);
        for (int i = 0; i < 600 && !out.opening_for_test(); ++i) {
            (void)out.keep_playing();
            SDL_Delay(5);
        }
        for (int i = 0; i < 600 && !out.opened_device_for_test(); ++i) SDL_Delay(5);
        const auto pending = out.opened_device_for_test();
        if (!pending || out.stream_device_for_test()) {
            std::puts("FAIL the replacement wasn't ready for the handoff");
            return 1;
        }
        out.device_removed(pending);
        for (int i = 0; i < 600 && out.opening_for_test(); ++i) {
            (void)out.keep_playing();
            SDL_Delay(5);
        }
        if (out.stream_device_for_test()) {
            std::puts("FAIL a disconnected replacement was adopted even briefly");
            return 1;
        }
        bool recovered = false;
        for (int i = 0; i < 800 && !recovered; ++i) {
            (void)out.keep_playing();
            const auto active = out.stream_device_for_test();
            recovered = active && active != original && active != pending;
            SDL_Delay(5);
        }
        if (!recovered) {
            std::puts("FAIL a replacement disconnected before adoption was still used");
            return 1;
        }
    }
    // A device by name that stays listed and opens but never asks for sound: each time it is taken
    // back it goes quiet again, so it is taken back further apart (2, 4, 8 s... on the default), not every 2-3 s.
    {
        const auto devices = AudioOut::playback_devices();
        if (devices.empty()) {
            std::puts("FAIL no playback device listed");
            return 1;
        }
        AudioOut::Options options;
        options.device = devices.front();
        AudioOut out(options);
        if (!out.on_named_device_for_test()) {
            std::printf("FAIL the device by name didn't open (%s)\n", out.device_name().c_str());
            return 1;
        }
        std::vector<int16_t> silence(160 * 2, 0);
        int returns = 0;
        bool was_named = true;
        const uint64_t until = SDL_GetTicksNS() + 8'000'000'000;
        while (SDL_GetTicksNS() < until) {
            const bool named = out.on_named_device_for_test();
            if (named) out.stop_device_for_test();  // (again on each reopen: a device that stays quiet)
            returns += named && !was_named;
            was_named = named;
            out.push(silence.data(), 160, 32000), (void)out.keep_playing(), SDL_Delay(5);
        }
        if (returns > 1) {  // (every 2-3 s before: quiet 1 s, then 1 s on the default)
            std::printf("FAIL a quiet listed device was taken back %d times in 8 s\n", returns);
            return 1;
        }
        std::printf("a quiet listed device: taken back %d time(s) in 8 s\n", returns);
    }
    {
        const auto devices = AudioOut::playback_devices();
        if (devices.empty()) return 1;
        AudioOut::Options options;
        options.device = devices.front();
        AudioOut out(options);
        const auto original = out.stream_device_for_test();
        out.device_removed(original);
        for (int i = 0; i < 600 && out.on_named_device_for_test(); ++i)
            (void)out.keep_playing(), SDL_Delay(5);
        for (int i = 0; i < 600 && !out.stream_device_for_test(); ++i)
            (void)out.keep_playing(), SDL_Delay(5);
        const auto fallback = out.stream_device_for_test();
        if (!fallback || fallback == original || out.on_named_device_for_test()) return 1;
        out.device_added();
        (void)out.keep_playing();
        for (int i = 0; i < 600 && !out.opened_device_for_test(); ++i) SDL_Delay(5);
        const auto pending = out.opened_device_for_test();
        if (!pending) {
            std::puts("FAIL a returning preferred device didn't open promptly");
            return 1;
        }
        out.device_removed(pending);
        for (int i = 0; i < 600 && out.opening_for_test(); ++i)
            (void)out.keep_playing(), SDL_Delay(5);
        if (out.opening_for_test() || out.stream_device_for_test() != fallback || out.on_named_device_for_test()) {
            std::puts("FAIL a preferred output lost before adoption interrupted the working fallback");
            return 1;
        }
        std::puts("a preferred output lost during opening leaves the fallback playing");
    }
    {
        // No sound output at start (here no sound system at all: a driver SDL doesn't have) doesn't
        // stop the program: it runs silent, takes what is pushed, and plays once there is a device.
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "no-such-driver", SDL_HINT_OVERRIDE);
        AudioOut out;
        if (out.device_name() != "none") {
            std::printf("FAIL sound started with no driver (%s)\n", out.device_name().c_str());
            return 1;
        }
        std::vector<int16_t> samples(160 * 2, 1000);
        out.push(samples.data(), 160, 32000);
        out.set_volume(50);
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        out.device_added();
        std::string note = device_note(out);
        if (!out.opening_for_test() && note.empty()) {
            std::puts("FAIL adding an output didn't wake the retry immediately");
            return 1;
        }
        for (int i = 0; i < 800 && note.empty(); ++i) note = device_note(out), SDL_Delay(10);
        if (note.find("now on") == std::string::npos || out.device_name() == "none") {
            std::printf("FAIL sound didn't start once there was a device (%s)\n", note.c_str());
            return 1;
        }
        out.take_stats();
        // 300 ms of the game's pushes, then on until the device has called back (at most 5 s more: under
        // load the device's thread can get no time for 100 ms and more).
        qilin::host::AudioOut::Stats stats{};
        for (int i = 0; i < 1060 && (i < 60 || stats.callbacks == 0); ++i) {
            out.push(samples.data(), 160, 32000), SDL_Delay(5);
            const auto s = out.take_stats();
            stats.callbacks += s.callbacks, stats.pushes += s.pushes;
        }
        if (stats.callbacks == 0 || stats.pushes == 0) {
            std::printf("FAIL the device found later doesn't play: callbacks=%u pushes=%u\n", stats.callbacks, stats.pushes);
            return 1;
        }
        std::printf("no sound output at start: %s\n", note.c_str());
    }
    // The queue's limits for a latency and a device's period ([sound] latency, from Billy Hatcher's).
    {
        using qilin::host::audio_limits;
        const auto a = audio_limits(40, 10), b = audio_limits(10, 2.7), c = audio_limits(15, 0), d = audio_limits(40, 21.3);
        if (a.target_ms != 40 || a.cap_ms != 80 || std::fabs(b.target_ms - 15.4) > 1e-9 || c.target_ms != 15 || c.cap_ms != 35 ||
            std::fabs(d.target_ms - 52.6) > 1e-9) {
            std::printf("FAIL audio_limits: %f/%f %f %f/%f %f\n", a.target_ms, a.cap_ms, b.target_ms, c.target_ms, c.cap_ms, d.target_ms);
            return 1;
        }
        std::puts("the queue's limits: 40 ms as before; less down to twice the device's period and 10 ms");
    }
    // SDL moves a stream on the default device to the new default when the system's changes, and
    // that device takes its sound in pieces of its own size: the queue's target follows the period
    // keep_playing reads again. Here the limits are set as for a device of 1024 frames at 48 kHz, and
    // the next look reads the dummy device's own short one (the latency's) and goes back to it.
    {
        AudioOut::Options options;
        options.latency_ms = AudioOut::kLeastLatencyMs;
        AudioOut out(options);
        std::atomic<bool> stop{false};
        std::thread producer([&] { play(out, stop); });
        SDL_Delay(300);
        const double own = out.device_period_ms(), own_target = out.target_ms();
        out.set_device_period_for_test(21.3);
        const bool followed = out.device_period_ms() == 21.3 && target_follows(out, 21.3);
        std::string note;
        for (int i = 0; i < 120 && note.empty(); ++i) note = device_note(out), SDL_Delay(10);
        stop.store(true);
        producer.join();
        if (own <= 0 || own > 10 || !followed || note.find("period is now") == std::string::npos || out.device_period_ms() != own ||
            !target_follows(out, own)) {
            std::printf("FAIL the device's period isn't followed: %.1f ms (target %.1f), then %s, %.1f ms (target %.1f)\n", own, own_target,
                        followed ? "followed" : "not followed", out.device_period_ms(), out.target_ms());
            return 1;
        }
        std::printf("a device's period read again: %s\n", note.c_str());
    }
    // Devices that take their sound in pieces of every size phones have, from 2 ms to 93 (Bluetooth): each
    // plays, at the period it says, with at least two of its pieces aimed for.
    for (const int piece : {96, 192, 441, 1024, 4096}) {
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(piece).c_str(), SDL_HINT_OVERRIDE);
        AudioOut::Options options;
        if (piece == 1024) options.output = qilin::host::SoundOutput::surround;
        AudioOut out(options);
        std::atomic<bool> stop{false};
        std::thread producer([&] { play(out, stop); });
        const auto stats = stats_after(out, 250);
        stop.store(true);
        producer.join();
        const double period = out.device_period_ms();
        if (stats.callbacks == 0 || stats.pushes == 0 || period < double(piece) / 48.5 || period > double(piece) / 43.0 || out.target_ms() < 2.0 * period) {
            std::printf("FAIL pieces of %d: %u callbacks, a %.1f ms period, aiming for %.1f ms\n", piece, stats.callbacks, period, out.target_ms());
            return 1;
        }
    }
    SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
    std::puts("devices with pieces of 96 to 4096 frames: passed");
    // The latency setting: what is queued at each push (how far the device's output trails the
    // game's mixing, the device's own period after it), over 2 s once settled. A busy computer that
    // holds one of the threads up for a moment moves the average: a wrong one is measured again, twice
    // at most. A queue that is really held at the wrong length is wrong each time. (Without the
    // environment's period, set for the tests above: a latency under the default asks for its own.)
    SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "SDL_AUDIO_DEVICE_SAMPLE_FRAMES");
    for (const unsigned latency : {AudioOut::kDefaultLatencyMs, 30u, 20u, 16u, AudioOut::kLeastLatencyMs}) {
        AudioOut::Options options;
        options.latency_ms = latency;
        AudioOut out(options);
        std::atomic<bool> stop{false};
        std::thread producer([&] { play(out, stop); });
        SDL_Delay(1000);
        out.take_stats();
        SDL_Delay(2000);
        auto s = out.take_stats();
        // (The dummy device sleeps whole milliseconds a period, at 44.1 kHz: a period under 10 ms isn't
        // a whole number of them, and it plays up to 25% fast, running dry whatever is queued. The
        // queue is only held to account where the device keeps time.)
        const bool keeps_time = out.device_period_ms() >= 10.0;
        const auto off = [&] { return keeps_time && std::fabs(s.average_ms - out.target_ms()) > out.target_ms() * 0.5; };
        for (int again = 0; again < 2 && off(); ++again) {
            std::printf("latency %u: %.1f ms queued on average, aiming for %.1f: measured again\n", latency, s.average_ms, out.target_ms());
            SDL_Delay(500);
            out.take_stats();
            SDL_Delay(2000);
            s = out.take_stats();
        }
        stop.store(true);
        producer.join();
        std::printf("latency %u: aiming for %.1f ms, %.1f ms queued on average, %.1f at most, a %.1f ms device period "
                    "(about %.0f ms behind the game); ran dry %u times, dropped %u times, played at %.4fx\n",
                    latency, out.target_ms(), s.average_ms, s.max_ms, out.device_period_ms(), s.average_ms + out.device_period_ms(),
                    s.empty, s.dropped, s.ratio);
        if (s.pushes < 300 || s.callbacks == 0 || off()) {
            std::printf("FAIL latency %u: %u pushes, %u callbacks, %.1f ms queued against %.1f\n", latency, s.pushes, s.callbacks,
                        s.average_ms, out.target_ms());
            return 1;
        }
        if (latency < AudioOut::kDefaultLatencyMs && out.device_period_ms() > std::clamp((double(latency) - 10.0) / 2.0, 2.0, 10.0) + 0.5) {
            std::printf("FAIL latency %u: the device wasn't asked for a shorter period (%.1f ms)\n", latency, out.device_period_ms());
            return 1;
        }
    }
    {
        // SDL opens a new default device with the old one held, for as long as that takes (a Bluetooth headset): the thread
        // that feeds the sound mustn't wait for it, nor take the output for lost. (Here a second stream on the same device
        // whose mix takes 1.8 s: SDL holds the device meanwhile.)
        AudioOut out;
        const std::vector<int16_t> silence(160 * 2, 0);
        std::string lost;
        const auto play_for = [&](Uint64 ms) {  // the longest turn
            Uint64 longest = 0;
            for (const Uint64 end = SDL_GetTicks() + ms; SDL_GetTicks() < end; SDL_DelayPrecise(5'000'000)) {
                const Uint64 from = SDL_GetTicks();
                out.push(silence.data(), 160, 32000);
                if (const std::string note = out.keep_playing(); !note.empty()) lost = note;
                longest = std::max(longest, SDL_GetTicks() - from);
            }
            return longest;
        };
        play_for(400);
        static std::atomic<bool> held{false};
        SDL_AudioStream* other = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr, nullptr, nullptr);
        const bool set = other && SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(other), [](void*, const SDL_AudioSpec*, float*, int) {
            if (!held.exchange(true)) SDL_Delay(1800);
        }, nullptr) && SDL_ResumeAudioStreamDevice(other);
        const Uint64 longest = play_for(2100);
        SDL_DestroyAudioStream(other);
        if (!set || !held.load() || longest > 700 || !lost.empty()) {
            std::printf("FAIL a device held for 1.8 s: %sheld, the longest turn %d ms, \"%s\"\n", held.load() ? "" : "not ", static_cast<int>(longest),
                        lost.c_str());
            return 1;
        }
        std::printf("a device held for 1.8 s: the longest turn %d ms\n", static_cast<int>(longest));
    }
    // The game stalls for 200 ms (more than the queue ever holds here): the device runs dry, and that is counted (the log's 5-second report says it).
    {
        AudioOut out;
        std::atomic<bool> stop{false};
        std::thread producer([&] { play(out, stop, 200, 200); });
        SDL_Delay(500);
        out.take_stats();
        SDL_Delay(1000);
        const auto s = out.take_stats();
        stop.store(true);
        producer.join();
        if (s.empty == 0) {
            std::printf("FAIL a 200 ms stall ran the queue dry without its being counted\n");
            return 1;
        }
        std::printf("a 200 ms stall: ran dry %u times, counted\n", s.empty);
    }
    return 0;
}
