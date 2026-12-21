#include "android_touch.hpp"
#include "build.hpp"
#include "touch.hpp"
#include "qilin/rt/system.hpp"
#include <algorithm>
#include <atomic>
#include <mutex>
#if defined(QILIN_ANDROID)
#include <jni.h>
#endif

namespace mkdd::android_touch {
namespace {
std::mutex g_mutex;
std::atomic<bool> g_input_active{false};
GcPad g_touch{};
uint16_t g_pending_presses = 0;
bool g_enabled = false, g_driving = false, g_resumed = false;
bool g_blocked = true, g_settings = false, g_request = false;

bool accepts_input() { return g_enabled && g_resumed && !g_blocked; }
void publish_input_state() { g_input_active.store(accepts_input(), std::memory_order_release); }
void suppress_input() {
    g_pending_presses = 0;
    g_driving = false;
}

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
    if (!g_input_active.load(std::memory_order_acquire)) return;
    std::lock_guard lock(g_mutex);
    if (!accepts_input()) return;
    GcPad touch = g_touch;
    touch.buttons |= g_pending_presses;
    g_pending_presses = 0;
    g_driving = touch_can_accelerate(race_state());
    pad = compose_touch(pad, touch, g_driving);
}
void update_ui(bool settings, bool blocked) {
    std::lock_guard lock(g_mutex);
    g_settings = settings;
    g_blocked = blocked || settings || g_request;
    if (g_blocked) suppress_input();
    if (settings) g_touch = {};
    publish_input_state();
}
bool take_menu_request() {
    std::lock_guard lock(g_mutex);
    const bool pending = g_request;
    g_request = false;
    return pending;
}
bool manual_held() {
    std::lock_guard lock(g_mutex);
    return g_enabled && g_resumed && (g_touch.buttons || g_touch.stick_x || g_touch.stick_y);
}
void set_input(int buttons, int x, int y) {
    std::lock_guard lock(g_mutex);
    // Retain a new digital press until PADRead, including a tap that has already been released.
    // The current level is still needed while blocked so the menu can wait for a finger to lift.
    const auto button_mask = static_cast<uint16_t>(buttons);
    if (accepts_input()) g_pending_presses |= button_mask & ~g_touch.buttons;
    g_touch.buttons = button_mask;
    g_touch.stick_x = static_cast<int8_t>(std::clamp(x, -100, 100));
    g_touch.stick_y = static_cast<int8_t>(std::clamp(y, -100, 100));
}
void cancel_input() {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    g_pending_presses = 0;
}
void configure(bool touch) {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    suppress_input();
    g_enabled = touch;
    publish_input_state();
}
void set_resumed(bool resumed) {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    suppress_input();
    g_resumed = resumed;
    publish_input_state();
}
bool settings_open() {
    std::lock_guard lock(g_mutex);
    return g_settings;
}
bool driving() {
    std::lock_guard lock(g_mutex);
    return g_driving;
}
#if defined(QILIN_ANDROID)
int ui_state() {
    std::lock_guard lock(g_mutex);
    return (g_settings ? 1 : 0) | (g_driving ? 2 : 0);
}
#endif
void request_menu() {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    suppress_input();
    g_blocked = true;
    g_request = true;
    publish_input_state();
}
}

#if defined(QILIN_ANDROID)
extern "C" {
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeTouch(JNIEnv*, jclass, jint buttons, jint x, jint y) {
    mkdd::android_touch::set_input(buttons, x, y);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeCancelTouch(JNIEnv*, jclass) {
    mkdd::android_touch::cancel_input();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeConfigure(JNIEnv*, jclass, jboolean touch) {
    mkdd::android_touch::configure(touch);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeResumed(JNIEnv*, jclass, jboolean resumed) {
    mkdd::android_touch::set_resumed(resumed);
}
JNIEXPORT jint JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeUiState(JNIEnv*, jclass) {
    return mkdd::android_touch::ui_state();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeSettings(JNIEnv*, jclass) {
    mkdd::android_touch::request_menu();
}
}
#endif
