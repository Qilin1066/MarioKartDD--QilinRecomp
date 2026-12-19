#include "android_touch.hpp"
#include "build.hpp"
#include "touch.hpp"
#include "qilin/rt/system.hpp"
#include <algorithm>
#include <atomic>
#if defined(QILIN_ANDROID)
#include <jni.h>
#endif

namespace mkdd::android_touch {
namespace {
std::atomic<uint32_t> g_input{0};
std::atomic<bool> g_enabled{false}, g_driving{false}, g_resumed{false}, g_blocked{true}, g_settings{false}, g_request{false};
bool in_ram(uint32_t p, unsigned size) { return p >= 0x80000000u && p <= 0x81800000u - size; }
TouchRace race_state() {
    namespace rt = qilin::rt;
    TouchRace out;
    // USA rev 0: getRacePhase at 8018A1BC loads RaceMgr+18, then
    // RaceDirector+C. tstPause at 80127158 loads r13-5D44 (PauseManager::mIsPause).
    // Read the other race fields on this same guest thread, never the UI.
    // The managers' places are the running build's (builds.cpp).
    struct Places {
        const qilin::Build* build = nullptr;
        uint32_t manager = 0;
        uint32_t pause = 0;
    };
    static thread_local Places places;
    const auto& build = mkdd::build::current();
    if (places.build != &build)
        places = {&build, mkdd::build::at("sRaceManager__7RaceMgr"), mkdd::build::at("mIsPause__12PauseManager")};
    const uint32_t race = rt::peek32(places.manager);
    if (!in_ram(race, 0x3c)) return out;
    const uint32_t director = rt::peek32(race + 0x18);
    if (!in_ram(director, 0x48) || rt::peek32(director + 0xc) != kDrivingRacePhase) return out;
    const uint32_t info = rt::peek32(race + 0x38);
    if (!in_ram(info, 0x2c)) return out;
    out.phase = kDrivingRacePhase;
    out.mode = rt::peek32(info + 8);
    out.finished = *rt::guest_ptr(director + 0x2a) != 0;
    out.replay = (rt::peek16(race + 0x2c) & 1) != 0;
    out.demo = rt::peek32(info + 0x28) != 0;
    out.paused = *rt::guest_ptr(places.pause) != 0;
    return out;
}
}
void apply(GcPad& pad) {
    if (!g_enabled.load(std::memory_order_acquire) || !g_resumed.load() || g_blocked.load()) return;
    const uint32_t word = g_input.load(std::memory_order_acquire);
    const bool on_track = touch_can_accelerate(race_state());
    if (g_driving.load(std::memory_order_relaxed) != on_track) g_driving.store(on_track);
    if (!word) {
        pad = compose_touch(pad, GcPad{}, on_track);
    } else {
        const GcPad touch{true, uint16_t(word), int8_t(word >> 16), int8_t(word >> 24), 0, 0, 0, 0};
        pad = compose_touch(pad, touch, on_track);
    }
}
void update_ui(bool settings, bool blocked) {
    if (g_settings.load(std::memory_order_relaxed) != settings) g_settings.store(settings);
    const bool block_input = blocked || g_request.load();
    if (g_blocked.load(std::memory_order_relaxed) != block_input) g_blocked.store(block_input);
    if (settings) g_input.store(0);
}
bool take_menu_request() {
    return g_request.load(std::memory_order_relaxed) && g_request.exchange(false);
}
bool manual_held() { return g_enabled.load() && g_input.load() != 0; }
void set_input(int buttons, int x, int y) {
    const uint32_t word = uint16_t(buttons) | (uint32_t(uint8_t(std::clamp(int(x), -100, 100))) << 16)
                          | (uint32_t(uint8_t(std::clamp(int(y), -100, 100))) << 24);
    g_input.store(word, std::memory_order_release);
}
void configure(bool touch) {
    g_input.store(0);
    g_driving.store(false);
    g_enabled.store(touch, std::memory_order_release);
}
void set_resumed(bool resumed) {
    g_input.store(0);
    g_resumed.store(resumed);
}
bool settings_open() { return g_settings.load(); }
bool driving() { return g_driving.load(); }
void request_menu() {
    g_input.store(0); g_blocked.store(true); g_request.store(true);
}
}

#if defined(QILIN_ANDROID)
extern "C" {
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeTouch(JNIEnv*, jclass, jint buttons, jint x, jint y) {
    mkdd::android_touch::set_input(buttons, x, y);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeConfigure(JNIEnv*, jclass, jboolean touch) {
    mkdd::android_touch::configure(touch);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeResumed(JNIEnv*, jclass, jboolean resumed) {
    mkdd::android_touch::set_resumed(resumed);
}
JNIEXPORT jint JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeUiState(JNIEnv*, jclass) {
    return (mkdd::android_touch::settings_open() ? 1 : 0) | (mkdd::android_touch::driving() ? 2 : 0);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeSettings(JNIEnv*, jclass) {
    mkdd::android_touch::request_menu();
}
}
#endif
