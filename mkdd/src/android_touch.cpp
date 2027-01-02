#include "android_touch.hpp"
#include "build.hpp"
#include "touch.hpp"
#include "qilin/rt/system.hpp"
#if defined(QILIN_ANDROID)
#include "phone.hpp"
#include "qilin/host/display.hpp"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#if defined(QILIN_ANDROID)
#include <jni.h>
#endif

namespace mkdd::android_touch {
namespace {
std::mutex g_mutex;
std::atomic<bool> g_input_active{false}, g_configured{false};
GcPad g_touch{};
uint16_t g_pending_presses = 0;
bool g_enabled = false, g_driving = false, g_resumed = false;
bool g_blocked = true, g_settings = false, g_request = false;
int g_wishes = 0;
std::condition_variable g_ui_changed;
int g_ui_told = 0;
unsigned g_ui_wakes = 0;

int ui_state_locked() { return (g_settings ? kUiMenu : 0) | (g_driving ? kUiDriving : 0) | g_wishes; }
// After anything the app's screen shows may have changed (g_mutex held).
void tell_ui() {
    const int state = ui_state_locked();
    if (state == g_ui_told) return;
    g_ui_told = state;
    g_ui_changed.notify_all();
}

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
    out.counting = rt::peek32(director + 0x30) != 0;  // (RaceDirector::doRunning, 8019FC38: 1 once Lakitu counts, 2 once the karts may go)
    out.paused = *rt::guest_ptr(places.pause) != 0;
    return out;
}
}
TouchRace race_now() { return race_state(); }
void apply(GcPad& pad) {
    if (!g_input_active.load(std::memory_order_acquire)) return;
    // (The game's memory is looked at before the lock, which the finger's thread waits for.)
    const bool driving = touch_can_accelerate(race_state());
    std::lock_guard lock(g_mutex);
    if (!accepts_input()) return;
    GcPad touch = g_touch;
    touch.buttons |= g_pending_presses;
    g_pending_presses = 0;
    g_driving = driving;
    tell_ui();
    pad = compose_touch(pad, touch, g_driving);
}
void update_ui(bool settings, bool blocked) {
    static int last = -1;  // (the main thread's, each pass: the same again only matters once a request is in or a finger down)
    const int now = (settings ? 1 : 0) | (blocked ? 2 : 0);
    if (now == last && !g_configured.load(std::memory_order_acquire)) return;
    last = now;
    std::lock_guard lock(g_mutex);
    g_settings = settings;
    g_blocked = blocked || settings || g_request;
    if (g_blocked) suppress_input();
    if (settings) g_touch = {};
    publish_input_state();
    tell_ui();
}
bool take_menu_request() {
    std::lock_guard lock(g_mutex);
    const bool pending = g_request;
    g_request = false;
    return pending;
}
bool configured() { return g_configured.load(std::memory_order_acquire); }
bool manual_held() {
    if (!g_configured.load(std::memory_order_acquire)) return false;  // (no touch controls: asked for each sample)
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
    g_configured.store(touch, std::memory_order_release);
    publish_input_state();
    tell_ui();
}
void set_resumed(bool resumed) {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    suppress_input();
    g_resumed = resumed;
    publish_input_state();
    tell_ui();
}
bool settings_open() {
    std::lock_guard lock(g_mutex);
    return g_settings;
}
bool driving() {
    std::lock_guard lock(g_mutex);
    return g_driving;
}
int ui_state() {
    std::lock_guard lock(g_mutex);
    return ui_state_locked();
}
void set_wishes(bool between, bool quick, bool hot, bool lan, bool fifty, unsigned number) {
    static int last = 0;  // (the main thread's; asked every pass)
    const int wishes = (between ? kUiBetween : 0) | (quick ? kUiQuick : 0) | (hot ? kUiHot : 0) | (lan ? kUiLan : 0) |
                       (fifty ? kUiFifty : 0) | static_cast<int>(between ? std::min(number, 1023u) : 0u) * kUiNumber;
    if (wishes == last) return;
    last = wishes;
    std::lock_guard lock(g_mutex);
    g_wishes = wishes;
    tell_ui();
}
int wait_ui_state(int known, int most_ms) {
    std::unique_lock lock(g_mutex);
    const unsigned wakes = g_ui_wakes;
    const auto due = [&] { return ui_state_locked() != known || g_ui_wakes != wakes; };
    if (most_ms < 0) g_ui_changed.wait(lock, due);
    else g_ui_changed.wait_for(lock, std::chrono::milliseconds(most_ms), due);
    return ui_state_locked();
}
void wake_ui() {
    std::lock_guard lock(g_mutex);
    ++g_ui_wakes;
    g_ui_changed.notify_all();
}
void request_menu() {
    std::lock_guard lock(g_mutex);
    g_touch = {};
    suppress_input();
    g_blocked = true;
    g_request = true;
    publish_input_state();
    tell_ui();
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
JNIEXPORT jint JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeWaitUiState(JNIEnv*, jclass, jint known) {
    return mkdd::android_touch::wait_ui_state(known);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeWakeUi(JNIEnv*, jclass) {
    mkdd::android_touch::wake_ui();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeSparing(JNIEnv*, jclass, jboolean sparing) {
    mkdd::phone::set_saving(sparing);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeNewSurface(JNIEnv*, jclass) {
    qilin::host::Display::surface_renewed();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeSettings(JNIEnv*, jclass) {
    mkdd::android_touch::request_menu();
}
}
#endif
