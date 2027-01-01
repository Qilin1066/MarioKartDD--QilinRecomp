#include "qilin/host/audio.hpp"
#include "qilin/host/vulkan.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace qilin::host {

namespace {
// Through the host's fatal path (vulkan.hpp's die), so the message reaches the log.
[[noreturn]] void fail(const char* what) { die("sound: %s: %s", what, SDL_GetError()); }
// SDL holds this same recursive lock while calling feed(). All producers
// take it first as well: there is no second mutex whose order can invert.
struct StreamLock {
    SDL_AudioStream* stream;
    explicit StreamLock(SDL_AudioStream* s) : stream(SDL_LockAudioStream(s) ? s : nullptr) {}
    ~StreamLock() { if (stream) SDL_UnlockAudioStream(stream); }
    explicit operator bool() const { return stream != nullptr; }
};
// The device `stream` plays on, as it is now. While playing only from its own callback, which has the device
// (playing_device.hpp).
PlayingDevice::Format device_of(SDL_AudioStream* stream) {
    SDL_AudioSpec spec{};
    int frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &spec, &frames)) return {};
    return {spec.freq, frames, spec.channels};
}
// While it lives, the game's thread doesn't wait for the device's lock (AudioOut::leaving_).
struct Leaving {
    std::atomic<bool>& flag;
    explicit Leaving(std::atomic<bool>& f) : flag(f) { flag.store(true, std::memory_order_release); }
    ~Leaving() { flag.store(false, std::memory_order_release); }
    Leaving(const Leaving&) = delete;
    Leaving& operator=(const Leaving&) = delete;
};
// set_shape's three in one word, for the device's thread to read whole.
AudioShape unpack_shape(uint32_t bits) { return {(bits & 256) != 0, (bits & 512) != 0, int(bits & 255) - 100}; }
size_t frames_of(double ms, unsigned rate) { return static_cast<size_t>(ms * double(rate) / 1000.0); }
// SDL failing on a running stream (a driver hiccup, a device gone in the middle
// of a call) doesn't end the game, as in Punch-Out!! QilinRecomp's host: the
// device counts as lost, the sound goes nowhere, and keep_playing opens one
// again on its next look (within half a second). Said once a loss.
void lose(std::atomic<bool>& lost, const char* what) {
    if (!lost.exchange(true, std::memory_order_acq_rel))
        std::fprintf(stderr, "mkdd: sound: %s: %s: opening the device again\n", what, SDL_GetError());
}
// SDL_EVENT_AUDIO_DEVICE_REMOVED: SDL keeps a removed device's streams going (a "zombie" that takes the sound and
// drops it), so the callback never falls silent for keep_playing to see; SDL says so only with this event, which may
// come on any thread: it only sets a flag here.
bool SDLCALL removal_watch(void* self, SDL_Event* event) {
    if (event->type == SDL_EVENT_AUDIO_DEVICE_REMOVED && !event->adevice.recording)
        static_cast<AudioOut*>(self)->device_removed(event->adevice.which);
    return true;
}
}  // namespace

void AudioOut::device_removed(uint32_t which) {
    if (which == 0 || which != stream_device_.load(std::memory_order_acquire)) return;
    if (!lost_.exchange(true, std::memory_order_acq_rel))
        std::fprintf(stderr, "mkdd: sound: the output device was disconnected: opening another\n");
}

// The device at `at` of the system's list, by the name the settings know it by: the second of two of one
// name (two equal monitors or headsets) is "Name (2)", the first keeps its plain name. Empty: no name.
static std::string numbered_name(const SDL_AudioDeviceID* ids, int at) {
    const char* const name = SDL_GetAudioDeviceName(ids[at]);
    if (!name || !*name) return {};
    std::string out = name;  // (the next call may reuse SDL's text)
    unsigned same = 1;
    for (int i = 0; i < at; ++i)
        if (const char* other = SDL_GetAudioDeviceName(ids[i]); other && out == other) ++same;
    if (same > 1) out += " (" + std::to_string(same) + ")";
    return out;
}

std::vector<std::string> AudioOut::playback_devices() {
    std::vector<std::string> out;
    const bool started = SDL_InitSubSystem(SDL_INIT_AUDIO);
    int n = 0;
    if (SDL_AudioDeviceID* ids = started ? SDL_GetAudioPlaybackDevices(&n) : nullptr) {
        for (int i = 0; i < n; ++i)
            if (std::string name = numbered_name(ids, i); !name.empty()) out.push_back(std::move(name));
        SDL_free(ids);
    }
    if (started) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return out;
}

// What one opening asks for and gives. The thread that opens it owns it until `done`.
struct AudioOut::Opening {
    enum class Why { start, stopped, failed, preferred, changed };
    Why why = Why::start;
    std::string was;        // the device before
    std::string wanted;     // the settings' device
    unsigned rate = 32000;
    bool paused = false;
    bool default_first = false;
    // The answer: the stream (null: none), and on what. `refused`: the settings' device is listed but wouldn't open.
    SDL_AudioStream* stream = nullptr;
    unsigned channels = 2;
    std::string name, error;
    bool refused = false;
    std::atomic<bool> done{false};
    std::thread thread;
};
std::atomic<unsigned> AudioOut::open_delay_ms_for_test{0};

AudioOut::AudioOut() : AudioOut(Options{}) {}

AudioOut::AudioOut(const Options& options) : options_(options) {
    rate_ = 32000;
    // No sound device (none connected, its driver stuck) or no sound system at all doesn't stop
    // the game, as in Toy Commander QilinRecomp's host: it plays silent, and keep_playing tries
    // again every few seconds, as it does once the last device is unplugged.
    (void)SDL_AddEventWatch(removal_watch, this);
    started_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
    device_name_ = "none";
    std::string error = started_ ? std::string() : SDL_GetError();
    if (started_) {
        opening_ = std::make_unique<Opening>();
        opening_->wanted = options_.device, opening_->rate = requested_rate_;
        open_all(*opening_);  // (here: the game hasn't started)
        error = opening_->error;
        opening_->done.store(true, std::memory_order_release);
        (void)finish_opening();
    }
    if (!stream_)
        std::fprintf(stderr, "mkdd: no sound output (%s: %s): silent until a device is connected\n",
                     started_ ? "no sound output device" : "SDL audio can't start", error.c_str());
}

static std::vector<SDL_AudioDeviceID> playback_candidates(const std::string& wanted) {
    std::vector<SDL_AudioDeviceID> candidates;
    int n = 0;
    if (SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n)) {
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); (name && wanted == name) || numbered_name(ids, i) == wanted)
                candidates.push_back(ids[i]);
        SDL_free(ids);
    }
    return candidates;
}

SDL_AudioStream* AudioOut::start_shared_stream(uint32_t on, unsigned channels, unsigned rate, bool paused) const {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, static_cast<int>(channels), static_cast<int>(rate)};
    const SDL_AudioStreamCallback feed_it = [](void* self, SDL_AudioStream* stream, int additional, int) {
        static_cast<AudioOut*>(self)->feed(stream, additional);  // (nothing until the stream is adopted)
    };
    void* const self = const_cast<AudioOut*>(this);
    // A latency under the default needs a device that takes less at a time than the system's usual
    // 10 ms (the target is at least twice a period and 10 ms: audio_limits): a period that fits the
    // latency asked for, 2 to 10 ms in whole milliseconds of the device's rate, which WASAPI's shared
    // mode grants down to its driver's least (IAudioClient3) and the other systems' drivers likewise.
    // One that refuses it is opened with its own. (SDL_AUDIO_DEVICE_SAMPLE_FRAMES set by hand wins.)
    // (From Billy Hatcher QilinRecomp.)
    const auto start = [paused](SDL_AudioStream* candidate) -> SDL_AudioStream* {
        if (!candidate || paused || SDL_ResumeAudioStreamDevice(candidate)) return candidate;
        const std::string error = SDL_GetError();
        SDL_DestroyAudioStream(candidate);
        SDL_SetError("%s", error.c_str());
        return nullptr;
    };
    if (options_.latency_ms < kDefaultLatencyMs && !SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES)) {
        SDL_AudioSpec own{};
        const int freq = SDL_GetAudioDeviceFormat(on, &own, nullptr) && own.freq > 0 ? own.freq : 48000;
        const int ms = std::clamp((int(options_.latency_ms) - 10) / 2, 2, 10);
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(freq * ms / 1000).c_str());
        SDL_AudioStream* candidate = SDL_OpenAudioDeviceStream(on, &spec, feed_it, self);
        SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
        if (auto* started = start(candidate)) return started;
    }
    return start(SDL_OpenAudioDeviceStream(on, &spec, feed_it, self));
}

void AudioOut::adopt_shared_stream(SDL_AudioStream* stream, unsigned channels, unsigned rate) {
    // Only the chosen stream can read the queue. Stop the old callback
    // before resetting it, after the replacement has started successfully.
    callback_stream_.store(nullptr, std::memory_order_release);
    if (stream_) SDL_DestroyAudioStream(stream_);
    stream_ = stream;
    stream_device_.store(SDL_GetAudioStreamDevice(stream_), std::memory_order_release);
    channels_ = channels;
    rate_ = rate;
    lost_.store(false, std::memory_order_release);
    // A device that takes its sound in large pieces needs more queued than one that takes 10 ms at a time.
    const PlayingDevice::Format device = device_of(stream_);  // (just opened)
    device_.set(device);
    device_period_ms_ = device.known() ? double(device.frames) * 1000.0 / double(device.rate) : 0;
    device_rate_ = device.rate > 0 ? static_cast<unsigned>(device.rate) : 0;
    band_limit_.set(rate_, device_rate_);
    set_target();
    make_room(frames_of(2.0 * std::max(device_period_ms_, 10.0), rate_) + 1);  // (not on the device's thread, at its first piece)
    surround_.set_rate(rate_);
    transitions_.set_rate(rate_);
    gain_ramp_.set_rate(rate_);
    gain_ramp_.jump(gain_);
    shaper_.set_rate(rate_);
    applied_shape_ = shape_.load(std::memory_order_relaxed);
    shaper_.jump(unpack_shape(applied_shape_));
    pause_ramp_.set_rate(rate_);
    pause_ramp_.jump(paused_ ? 0.0f : 1.0f);
    pause_faded_.store(paused_, std::memory_order_relaxed);
    pushed_ns_ = 0;
    ran_dry_.store(false, std::memory_order_relaxed);
    discontinuity_ = false;
    silent_ = 0;
    opened_ns_ = SDL_GetTicksNS();
    checked_ns_.store(opened_ns_, std::memory_order_relaxed);
    feeds_seen_ = feeds_.load(std::memory_order_relaxed);
    preferred_probe_ns_ = opened_ns_ + (uint64_t{1'000'000'000} << preferred_backoff_);
    callback_stream_.store(stream_, std::memory_order_release);
}

// The settings' device while the default stands in for it: listed again, it is opened (aside), and the
// sound goes back to it. True: an opening was started, or made at once, with `note` for the log.
bool AudioOut::look_for_preferred_device(uint64_t now, std::string& note) {
    if (!stream_ || paused_ || options_.device.empty() || device_name_ != kDefaultName || now < preferred_probe_ns_) return false;
    preferred_probe_ns_ = now + 1'000'000'000;
    if (playback_candidates(options_.device).empty()) {
        // Gone from the list: the next one listed is a fresh connection, looked for every second.
        preferred_backoff_ = 0;
        return false;
    }
    auto o = std::make_unique<Opening>();
    o->why = Opening::Why::preferred;
    note = start_opening(std::move(o));
    return true;
}

bool AudioOut::change(const Options& options) {
    if (opening_) return options == options_;
    const std::lock_guard lock(device_lock_);
    if (options == options_) return true;
    options_ = options;
    preferred_backoff_ = 0;
    if (!started_) return true;  // (no sound system: keep_playing's next try takes them)
    auto o = std::make_unique<Opening>();
    o->why = Opening::Why::changed;
    (void)start_opening(std::move(o));
    return true;
}

// `o` opened on a thread of its own; where the system has none to give, here.
std::string AudioOut::start_opening(std::unique_ptr<Opening> o) {
    o->wanted = options_.device, o->rate = requested_rate_, o->paused = paused_, o->was = device_name_;
    opening_ = std::move(o);
    Opening* const job = opening_.get();
    const auto work = [this, job] {
        if (const unsigned ms = open_delay_ms_for_test.load(std::memory_order_relaxed)) SDL_Delay(ms);
        open_all(*job);
        job->done.store(true, std::memory_order_release);
    };
    try {
        job->thread = std::thread(work);
    } catch (const std::system_error&) {
        work();
        return finish_opening();
    }
    return {};
}

// The opening's answer taken: the stream adopted, or the next try set. Under device_lock_ (but at the start).
std::string AudioOut::finish_opening() {
    const std::unique_ptr<Opening> o = std::move(opening_);
    if (o->thread.joinable()) o->thread.join();
    const bool preferred = o->why == Opening::Why::preferred;
    if (o->refused) {
        // Listed but refusing to open (held by another program, say): the tries come further apart.
        preferred_backoff_ = std::min(preferred_backoff_ + 1, 5u);
        preferred_probe_ns_ = SDL_GetTicksNS() + (uint64_t{1'000'000'000} << preferred_backoff_);
    }
    if (!o->stream) {
        if (preferred) return {};  // (the default goes on)
        if (o->why == Opening::Why::changed && stream_) return "sound: nothing opens as chosen (" + o->error + "): " + device_name_ + " goes on";
        device_name_ = "none";
        return o->was == "none" ? std::string() : "sound: " + o->was + " stopped, and there is no other sound device: silent until one is connected";
    }
    const Leaving leaving(leaving_);
    if (preferred || o->why == Opening::Why::changed) fade_out();  // (the old one is playing: faded out, not cut off)
    device_name_ = o->name;  // (a named device's wait is cleared once it has played: keep_playing)
    adopt_shared_stream(o->stream, o->channels, o->rate);
    if (paused_ != o->paused && !(paused_ ? SDL_PauseAudioStreamDevice(stream_) : SDL_ResumeAudioStreamDevice(stream_)))
        lose(lost_, "the device can't be paused or resumed");
    if (preferred) return "sound: returned to the preferred output " + device_name_;
    const std::string now_on = device_name_ + (channels_ == 6 ? ", 5.1" : ", stereo");
    if (o->why == Opening::Why::changed) {
        char queued[48];
        std::snprintf(queued, sizeof queued, ", %.0f ms queued", target_ms_);
        return "sound: as chosen in the menu: now on " + now_on + queued;
    }
    if (o->was == "none") return "sound: a device is connected: now on " + now_on;
    return "sound: " + o->was + (o->why == Opening::Why::failed ? " failed" : " stopped (unplugged?)") + ": now on " + now_on;
}

unsigned AudioOut::output_channels(uint32_t id) const {
    if (options_.output == SoundOutput::surround) return 6;
    SDL_AudioSpec output{};
    return options_.output == SoundOutput::device &&
           SDL_GetAudioDeviceFormat(id, &output, nullptr) && output.channels >= 6 ? 6 : 2;
}

// The stream on the settings' device (or, `fallback`, the system's default whatever they name).
bool AudioOut::open_one(Opening& o, bool fallback, bool allow_default) const {
    // The device asked for, if it's there; else the system's default, which SDL
    // moves to the new default device when the system's changes.
    auto choices = fallback || o.wanted.empty() ? std::vector<SDL_AudioDeviceID>{} : playback_candidates(o.wanted);
    o.name = kDefaultName;
    if (choices.empty()) {
        if (!fallback && !o.wanted.empty()) {
            if (!allow_default) return false;
            std::fprintf(stderr, "mkdd: the settings' sound device \"%s\" isn't connected: using the system's default\n", o.wanted.c_str());
        }
        choices.push_back(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    } else {
        o.name = o.wanted;
    }
    for (const auto candidate : choices) {
        o.channels = output_channels(candidate);
        if ((o.stream = start_shared_stream(candidate, o.channels, o.rate, o.paused))) return true;
    }
    o.error = SDL_GetError();
    return false;
}

// Every device this opening may end on, in its order. On the opening's thread: only `o` is written.
void AudioOut::open_all(Opening& o) const {
    if (o.why == Opening::Why::preferred) {
        o.refused = !open_one(o, false, false) && !playback_candidates(o.wanted).empty();
        return;
    }
    if (open_one(o, o.default_first)) return;
    if (o.default_first) {
        (void)open_one(o, false, false);
        return;
    }
    if (o.wanted.empty() || o.name != o.wanted) return;
    // The settings' device is connected but won't open (taken by another program in exclusive
    // mode, say): the system's default, as for one that isn't connected (from Billy Hatcher).
    o.refused = true;
    std::fprintf(stderr, "mkdd: the settings' sound device \"%s\" can't be opened (%s): using the system's default\n", o.wanted.c_str(), o.error.c_str());
    (void)open_one(o, true);
}

AudioOut::~AudioOut() {
    SDL_RemoveEventWatch(removal_watch, this);
    if (opening_) {
        if (opening_->thread.joinable()) opening_->thread.join();
        if (opening_->stream) SDL_DestroyAudioStream(opening_->stream);
    }
    fade_out();
    callback_stream_.store(nullptr, std::memory_order_release);
    if (stream_) SDL_DestroyAudioStream(stream_);
    if (started_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

// The queue's target and cap for the latency asked for on this device, the queue emptied (open).
void AudioOut::set_target() {
    const AudioLimits now = limits();
    target_ms_ = now.target_ms, cap_ms_ = now.cap_ms;
    smoothed_ms_ = target_ms_;
    ratio_ = 1.0;
    ratio_ppm_ = 1000000;
    queue_.clear();
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(cap_ms_, rate_));
    queue_.set_crossfade(frames_of(kCrossfadeMs, rate_));
}
// Those for the latency asked for, the device's period and what crackling added (cushion_).
AudioLimits AudioOut::limits() const {
    const double base = audio_limits(double(std::clamp(options_.latency_ms, kLeastLatencyMs, kMostLatencyMs)), device_period_ms_).target_ms;
    return audio_limits(base + double(cushion_ms_), device_period_ms_);
}

// The main thread, each pass: a device that has stopped asking for sound (its
// callback silent for a second while the program ran) was unplugged or lost
// (a Bluetooth headset gone, a USB card pulled, the driver restarted): SDL
// moves a stream on the default device by itself, but one on a device chosen
// by name just goes quiet (or is said to be gone: device_removed). Try the default after a named device is lost.
// If no device can open, retry the configured device first.
std::string AudioOut::keep_playing() {
    if (opening_) {  // (nothing else to look at until it is there or has failed)
        if (!opening_->done.load(std::memory_order_acquire)) return {};
        const std::lock_guard lock(device_lock_);
        return finish_opening();
    }
    constexpr uint64_t kCheckIntervalNs = 500'000'000;
    const uint64_t last = checked_ns_.load(std::memory_order_relaxed);
    if (SDL_GetTicksNS() - last < kCheckIntervalNs) return {};
    const std::lock_guard lock(device_lock_);
    const uint64_t now = SDL_GetTicksNS();
    const uint64_t since = now - checked_ns_.load(std::memory_order_relaxed);
    if (since < kCheckIntervalNs) return {};
    // A stream SDL failed on (lose): opened again now, paused or not.
    const bool lost = lost_.load(std::memory_order_acquire);
    if (std::string note; !lost && look_for_preferred_device(now, note)) return note;
    if (lost) {
        checked_ns_.store(now, std::memory_order_relaxed);
        feeds_seen_ = feeds_.load(std::memory_order_relaxed);
    } else {
        if (paused_ && stream_) {  // (a paused device asks for nothing: that isn't its being lost)
            checked_ns_.store(now, std::memory_order_relaxed);
            feeds_seen_ = feeds_.load(std::memory_order_relaxed), silent_ = 0;
            return {};
        }
        checked_ns_.store(now, std::memory_order_relaxed);
        const uint64_t feeds = feeds_.load(std::memory_order_relaxed);
        const bool moved = feeds != feeds_seen_;
        feeds_seen_ = feeds;
        // A long time since the last look: this thread didn't run either (the PC asleep): not the device's fault.
        if (moved || (stream_ && since > 2'000'000'000)) {
            silent_ = 0;
            // A named device that has played for kPreferredHealthyNs clears its wait (try_preferred_device).
            if (moved && stream_ && !options_.device.empty() && device_name_ == options_.device &&
                now - opened_ns_ >= kPreferredHealthyNs)
                preferred_backoff_ = 0;
            if (!moved) return {};
            if (std::string note = follow_device_format(); !note.empty()) return note;
            return cushion_note();
        }
        if (stream_ && ++silent_ < (device_name_ == kDefaultName ? kSilentLooksOnDefault : kSilentLooks)) return {};
        if (!stream_ && now - retry_ns_ < 3'000'000'000) return {};
    }
    retry_ns_ = now;
    callback_stream_.store(nullptr, std::memory_order_release);
    stream_device_.store(0, std::memory_order_release);
    if (stream_) {
        const Leaving leaving(leaving_);
        SDL_DestroyAudioStream(stream_);
    }
    stream_ = nullptr;
    silent_ = 0;
    lost_.store(false, std::memory_order_release);  // (the old stream is gone: nothing more of it)
    if (!started_) started_ = SDL_InitSubSystem(SDL_INIT_AUDIO);  // (it didn't start with the game)
    auto o = std::make_unique<Opening>();
    o->why = lost ? Opening::Why::failed : Opening::Why::stopped;
    o->default_first = !options_.device.empty() && device_name_ == options_.device;
    // A named device that opened but failed or went quiet waits longer before it is taken back
    // (a listed device that never asks for sound would otherwise swap with the default every ~2 s).
    if (o->default_first && now - opened_ns_ < kPreferredHealthyNs) preferred_backoff_ = std::min(preferred_backoff_ + 1, 5u);
    if (started_) return start_opening(std::move(o));
    const std::string was = std::exchange(device_name_, "none");
    return was == "none" ? std::string() : "sound: " + was + " stopped, and there is no other sound device: silent until one is connected";
}

// What crackling has added to the queue or a calm spell has taken off again, once a change, for the log.
std::string AudioOut::cushion_note() {
    if (cushion_ms_ == cushion_said_) return {};
    const bool more = cushion_ms_ > cushion_said_;
    cushion_said_ = cushion_ms_;
    char note[160];
    std::snprintf(note, sizeof note, "sound: %s: aiming for %.0f ms queued (%d ms of it added)",
                  more ? "the queue keeps running dry, so more is held" : "no gap for a while, so less is held again", target_ms_, cushion_ms_);
    return note;
}

// SDL moves a stream on the system's default device to the new default when the system's
// changes, and that device takes its sound in pieces of its own size: the period asked for at
// open (a short one for a low latency) isn't asked of it. The queue's target follows the period
// read again while the device plays, so a longer one doesn't run it dry until a restart; what is
// queued stays. Returns what changed, for the log. (The period was read only at open.)
std::string AudioOut::follow_device_format() {
    if (!stream_) return {};
    const PlayingDevice::Format device = device_.get();

    std::string layout_note;
    if (options_.output == SoundOutput::device && device.channels > 0) {
        const unsigned channels = device.channels >= 6 ? 6u : 2u;
        if (channels != channels_) {
            const StreamLock stream_lock(stream_);
            if (!stream_lock) {
                lose(lost_, "cannot lock the audio stream");
                return {};
            }
            // SDL queued frames use the old layout. The producer queue is still stereo.
            const SDL_AudioSpec spec{SDL_AUDIO_S16, static_cast<int>(channels), static_cast<int>(rate_)};
            if (!SDL_ClearAudioStream(stream_) || !SDL_SetAudioStreamFormat(stream_, &spec, nullptr)) {
                lose(lost_, "the sound output layout can't change");
                return {};
            }
            channels_ = channels;
            surround_.set_rate(rate_);
            layout_note = channels_ == 6 ? "sound: output layout is now 5.1" : "sound: output layout is now stereo";
        }
    }

    if (!device.known()) return layout_note;
    if (static_cast<unsigned>(device.rate) != device_rate_) {
        const StreamLock stream_lock(stream_);
        device_rate_ = static_cast<unsigned>(device.rate), band_limit_.set(rate_, device_rate_);
    }
    const double period = double(device.frames) * 1000.0 / double(device.rate), was = device_period_ms_;
    if (std::fabs(period - was) < 0.5) return layout_note;
    set_device_period(period);
    char note[160];
    std::snprintf(note, sizeof note, "sound: the device's period is now %.1f ms (was %.1f): aiming for %.1f ms queued", period, was, target_ms_);
    if (layout_note.empty()) return note;
    return layout_note + ". " + note;
}

// The queue's target and cap for a device period, without emptying it.
void AudioOut::set_device_period(double period_ms) {
    device_period_ms_ = period_ms;
    const AudioLimits now = limits();
    if (!stream_) {
        target_ms_ = now.target_ms, cap_ms_ = now.cap_ms;
        return;
    }
    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        lose(lost_, "cannot lock the audio stream");
        return;
    }
    target_ms_ = now.target_ms, cap_ms_ = now.cap_ms;
    const size_t before = queue_.size();
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(cap_ms_, rate_));
    if (const size_t dropped = before - queue_.size()) {
        if (!queue_.crossfaded()) discontinuity_ = true;  // (crossfaded: nothing is left to bridge)
        ++dropped_;
        dropped_us_ += static_cast<uint64_t>(double(dropped) * 1e6 / double(rate_));
        smoothed_ms_ = target_ms_;
    }
}
void AudioOut::set_device_period_for_test(double period_ms) {
    const std::lock_guard lock(device_lock_);
    set_device_period(period_ms);
}

void AudioOut::stop_device_for_test() {
    const std::lock_guard l(device_lock_);
    if (stream_) SDL_PauseAudioStreamDevice(stream_);
}

// Room for `frames` between the queue and SDL.
void AudioOut::make_room(size_t frames) {
    if (feeding_.size() < frames * 2) feeding_.resize(frames * 2);
    if (channels_ == 6 && decoded_.size() < frames * 6) decoded_.resize(frames * 6);
}

// The device's thread: SDL needs `bytes` more of the stream's own format.
void AudioOut::feed(SDL_AudioStream* stream, int bytes) {
    if (callback_stream_.load(std::memory_order_acquire) != stream) return;
    feeds_.fetch_add(1, std::memory_order_relaxed);  // (alive: keep_playing)
    device_.set(device_of(stream));
    if (bytes <= 0) return;
    const size_t frame_bytes = size_t{2} * channels_;
    const size_t frames = (static_cast<size_t>(bytes) + frame_bytes - 1) / frame_bytes;
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    const auto put = [&](const int16_t* data) {
        if (!SDL_PutAudioStreamData(stream, band_limit_.process(data, frames, channels_), static_cast<int>(frames * frame_bytes)))
            lose(lost_, "the sound callback can't queue data");
    };
    if (const uint32_t shape = shape_.load(std::memory_order_relaxed); shape != applied_shape_) {
        applied_shape_ = shape;
        shaper_.set(unpack_shape(shape));
    }
    if (channels_ == 2 && !discontinuity_ && transitions_.can_pass_through() && shaper_.idle() && gain_ramp_.unity() && pause_ramp_.unity() &&
        queue_.drain_contiguous(frames, [&](const int16_t* data) {
            transitions_.remember_last(data + 2 * (frames - 1));
            put(data);  // SDL copies the samples while the callback still holds the stream lock.
        }))
        return;
    // (Made for the device when it was adopted: only one that asks for more than it said comes here for
    // memory. With none to have, this piece is silent: SDL's C code can't pass an exception on.)
    try {
        make_room(frames);
    } catch (const std::bad_alloc&) {
        return;
    }
    bool ran_dry;
    const size_t n = queue_.pull(feeding_.data(), frames, ran_dry);
    if (ran_dry) empty_.fetch_add(1, std::memory_order_relaxed), ran_dry_.store(true, std::memory_order_relaxed);
    transitions_.process(feeding_.data(), n, frames, discontinuity_);
    discontinuity_ = false;
    shaper_.process(feeding_.data(), frames);  // (mono, balance, night mode: the game's two channels, before any surround)
    gain_ramp_.process(feeding_.data(), frames);  // (the volume)
    pause_ramp_.process(feeding_.data(), frames);  // (a pause's or a close's fade)
    pause_faded_.store(pause_ramp_.now() == 0.0f, std::memory_order_relaxed);
    const int16_t* data = feeding_.data();
    if (channels_ == 6) {
        surround_.decode(feeding_.data(), frames, decoded_.data());
        data = decoded_.data();
    }
    put(data);
}

void AudioOut::push(const int16_t* lr, size_t frames, unsigned rate) {
    if (!frames) return;
    if (!lr || rate == 0 || rate > 192000 || frames > size_t(std::numeric_limits<int>::max()) / 4)
        fail("invalid sound buffer or sample rate");
    if (leaving_.load(std::memory_order_acquire)) return;
    const std::lock_guard device_lock(device_lock_);  // (before the stream's: keep_playing takes them in this order)
    // No device for now, or a lost one until keep_playing opens another: the sound goes nowhere.
    requested_rate_ = rate;
    if (paused_) return;
    if (!stream_ || lost_.load(std::memory_order_acquire)) return;
    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        lose(lost_, "cannot lock the audio stream");
        return;
    }
    size_t before, dropped;
    {
        if (rate != rate_) {
            // The game's DMA rate changed (32 <-> 48 kHz). What is queued was made at the old rate: it
            // is made again at the new one (AudioQueue::resample) and plays on, as do the edges' ramp,
            // the surround's delay and filter and the volume's ramp. (All of it was dropped: a gap of
            // the whole queue at every change.) What SDL's stream still holds stays as it is: SDL
            // converts it in the format it was put in.
            const SDL_AudioSpec spec{SDL_AUDIO_S16, static_cast<int>(channels_), static_cast<int>(rate)};
            if (!SDL_SetAudioStreamFormat(stream_, &spec, nullptr)) return lose(lost_, "the sound rate can't change");
            queue_.resample(rate_, rate);
            rate_ = rate;
            surround_.change_rate(rate_);
            transitions_.retime(rate_);
            gain_ramp_.set_rate(rate_);
            shaper_.set_rate(rate_);
            pause_ramp_.set_rate(rate_);
            band_limit_.set(rate_, device_rate_);
            queue_.set_crossfade(frames_of(kCrossfadeMs, rate_));
            // (Trimmed to the cap in frames of the new rate: crossfaded, else bridged.)
            if (queue_.set_limits(frames_of(target_ms_, rate_), frames_of(cap_ms_, rate_)) && !queue_.crossfaded()) discontinuity_ = true;
        }
        // A queue that keeps running dry holds more, and less again once it is calm (AudioCushion).
        const uint64_t now = SDL_GetTicksNS(), since = pushed_ns_ ? now - pushed_ns_ : 0;
        pushed_ns_ = now;
        if (ran_dry_.exchange(false, std::memory_order_relaxed) && since) cushion_.dry(now / 1'000'000, double(since) / 1e6);
        if (const int more = cushion_.ms(now / 1'000'000); more != cushion_ms_) {
            cushion_ms_ = more;
            const AudioLimits held = limits();
            target_ms_ = held.target_ms, cap_ms_ = held.cap_ms;
            queue_.set_limits(frames_of(target_ms_, rate_), frames_of(cap_ms_, rate_));
        }
        before = queue_.size();
        dropped = queue_.push(lr, frames);
    }
    if (dropped) {
        if (!queue_.crossfaded()) discontinuity_ = true;  // (crossfaded: nothing is left to bridge)
        ++dropped_;
        dropped_us_ += static_cast<uint64_t>(double(dropped) * 1e6 / double(rate));
        smoothed_ms_ = target_ms_;
    }
    const double ms = double(before) * 1000.0 / double(rate);
    // Smoothed over about 50 pushes (a quarter second at 5 ms each): the drift is slow.
    smoothed_ms_ += ((dropped ? target_ms_ : ms) - smoothed_ms_) * 0.02;
    const double ratio = audio_rate_ratio(smoothed_ms_, target_ms_);
    if (std::fabs(ratio - ratio_) >= 0.0001) {  // SDL rebuilds its resampler: not for every push
        if (!SDL_SetAudioStreamFrequencyRatio(stream_, static_cast<float>(ratio))) return lose(lost_, "the sound speed can't change");
        ratio_ = ratio;
        ratio_ppm_ = static_cast<uint32_t>(std::lround(ratio * 1e6));
    }
    const auto us = static_cast<uint32_t>(ms * 1000.0);
    sum_us_ += us;
    ++pushes_;
    max_us_ = std::max(max_us_, us);
}

void AudioOut::set_volume(unsigned percent, bool muted) {
    const std::lock_guard device_lock(device_lock_);
    const float gain = muted ? 0.0f : float(std::min(percent, 100u)) / 100.0f;
    if (gain == gain_ || !stream_) {
        gain_ = gain;  // (a device opened later takes it)
        return;
    }
    gain_ = gain;  // (a device opened again takes it)
    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        lose(lost_, "cannot lock the audio stream");
        return;
    }
    gain_ramp_.set(gain);  // (on the samples, over 10 ms: feed)
}

void AudioOut::set_shape(const AudioShape& s) {
    shape_.store(uint32_t(std::clamp(s.balance, -100, 100) + 100) | (s.mono ? 256u : 0u) | (s.night ? 512u : 0u),
                 std::memory_order_relaxed);
}

void AudioOut::set_paused(bool paused) {
    const std::lock_guard device_lock(device_lock_);
    if (paused == paused_) return;
    paused_ = paused;  // a replacement opens in the same state
    silent_ = 0;
    checked_ns_.store(SDL_GetTicksNS(), std::memory_order_relaxed);
    feeds_seen_ = feeds_.load(std::memory_order_relaxed);
    if (!stream_ || (!paused && lost_.load(std::memory_order_acquire))) return;
    if (!paused) {
        (void)follow_device_format();
        if (lost_.load(std::memory_order_acquire)) return;
    }
    std::optional<Leaving> leaving;
    if (paused) leaving.emplace(leaving_);
    // A pause fades the sound out over 10 ms before the device stops, and playing again fades it
    // in: the device stopped and started in the middle of a waveform, a click each way.
    if (paused) {
        fade_out();
    } else if (const StreamLock stream_lock(stream_); stream_lock) {
        pause_ramp_.set(1.0f);
        pause_faded_.store(false, std::memory_order_relaxed);
    }
    if (!(paused ? SDL_PauseAudioStreamDevice(stream_) : SDL_ResumeAudioStreamDevice(stream_))) {
        if (paused) lose(lost_, "cannot pause the device");
        else lose(lost_, "cannot resume the device");
    }
    if (!paused) return;

    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        lose(lost_, "cannot lock the audio stream");
        return;
    }
    // A resumed game starts with fresh samples, including the SDL buffer.
    queue_.clear();
    smoothed_ms_ = target_ms_;
    ratio_ = 1.0;
    ratio_ppm_ = 1000000;
    transitions_.set_rate(rate_);
    gain_ramp_.jump(gain_);
    pause_ramp_.jump(0.0f);
    pause_faded_.store(true, std::memory_order_relaxed);
    pushed_ns_ = 0;
    ran_dry_.store(false, std::memory_order_relaxed);
    discontinuity_ = false;
    surround_.set_rate(rate_);
    if (!SDL_ClearAudioStream(stream_)) lose(lost_, "cannot clear audio on pause");
    if (!SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) lose(lost_, "cannot reset playback speed on pause");
}

// The sound brought to silence by feed over 10 ms, then a device period for that to be heard
// before the caller stops the device: at most about 60 ms, for one that has stopped asking.
// Under device_lock_.
void AudioOut::fade_out() {
    if (!stream_ || lost_.load(std::memory_order_acquire) || pause_faded_.load(std::memory_order_relaxed)) return;
    {
        const StreamLock stream_lock(stream_);
        if (!stream_lock) return;
        pause_ramp_.set(0.0f);
        pause_faded_.store(false, std::memory_order_relaxed);
    }
    const uint64_t start = SDL_GetTicksNS();
    while (!pause_faded_.load(std::memory_order_relaxed) && SDL_GetTicksNS() - start < 40'000'000) SDL_Delay(1);
    if (pause_faded_.load(std::memory_order_relaxed)) SDL_DelayNS(static_cast<uint64_t>(std::clamp(device_period_ms_, 1.0, 20.0) * 1e6));
}

AudioOut::Stats AudioOut::take_stats() {
    const std::lock_guard device_lock(device_lock_);
    Stats s;
    s.pushes = std::exchange(pushes_, 0);
    const uint64_t sum = std::exchange(sum_us_, 0);
    s.average_ms = s.pushes ? double(sum) / double(s.pushes) / 1000.0 : 0;
    s.max_ms = std::exchange(max_us_, 0) / 1000.0;
    s.empty = empty_.exchange(0, std::memory_order_relaxed);
    s.dropped = std::exchange(dropped_, 0);
    s.callbacks = callbacks_.exchange(0, std::memory_order_relaxed);
    s.dropped_ms = double(std::exchange(dropped_us_, 0)) / 1000.0;
    s.ratio = ratio_ppm_ / 1e6;
    return s;
}

}  // namespace qilin::host
