// The phone's heat, battery mode and clocks (phone.hpp).
#include "phone.hpp"

#if defined(QILIN_ANDROID)
#include <android/performance_hint.h>
#include <android/thermal.h>
#include <time.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#include <cstdlib>
#include <string_view>
#elif defined(QILIN_IOS)
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#include <atomic>

namespace mkdd::phone {

#if defined(QILIN_IOS)
namespace {
id process_info() {
    static const id info = [] {
        const auto type = objc_getClass("NSProcessInfo");
        return type ? reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(type, sel_registerName("processInfo")) : id{};
    }();
    return info;
}

bool low_power_mode() {
    const id info = process_info();
    return info && reinterpret_cast<BOOL (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("isLowPowerModeEnabled"));
}
}  // namespace
#endif

int thermal_status() {
#if defined(QILIN_ANDROID)
    static AThermalManager* const manager = AThermal_acquireManager();  // (for as long as the program runs)
    const int status = manager ? static_cast<int>(AThermal_getCurrentThermalStatus(manager)) : 0;
    return status > 0 ? status : 0;
#elif defined(QILIN_IOS)
    // [NSProcessInfo.processInfo thermalState]: 0 nominal, 1 fair, 2 serious, 3 critical.
    const id info = process_info();
    if (!info) return 0;
    const long state = reinterpret_cast<long (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("thermalState"));
    return state <= 0 ? 0 : state == 1 ? 1 : static_cast<int>(state) + 1;  // serious: Android's severe
#else
    return 0;
#endif
}

#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
namespace {
std::atomic<bool> g_hot{false}, g_saving{false};
}
bool look() {
    const bool was = g_hot.load(std::memory_order_relaxed), now = hot_after(was, thermal_status());
    g_hot.store(now, std::memory_order_relaxed);
#if defined(QILIN_IOS)
    const bool saving_now = low_power_mode();
    g_saving.store(saving_now, std::memory_order_relaxed);
#endif
    return now != was;
}
bool hot() { return g_hot.load(std::memory_order_relaxed); }
bool saving() { return g_saving.load(std::memory_order_relaxed); }
void set_saving(bool on) { g_saving.store(on, std::memory_order_relaxed); }
#endif

#if defined(QILIN_ANDROID)
void rumble(bool on, unsigned strength) {
    static SDL_Haptic* motor = nullptr;  // (for as long as the program runs)
    static bool asked = false, playing = false;
    static uint64_t again = 0;
    if (!on && !playing) return;
    if (!asked) {
        asked = true;
        int count = 0;
        SDL_HapticID* ids = SDL_InitSubSystem(SDL_INIT_HAPTIC) ? SDL_GetHaptics(&count) : nullptr;
        for (int i = 0; ids && i < count && !motor; ++i) {
            motor = SDL_OpenHaptic(ids[i]);
            if (motor && !SDL_InitHapticRumble(motor)) SDL_CloseHaptic(motor), motor = nullptr;
        }
        SDL_free(ids);
    }
    if (!motor) return;
    const uint64_t now = SDL_GetTicks();
    if (!on || strength == 0) {
        if (playing) SDL_StopHapticRumble(motor);
        playing = false;
    } else if (!playing || now >= again) {  // (each call reaches the system's vibrator service: five a second while it goes on)
        SDL_PlayHapticRumble(motor, float(strength) / 100.0f, 300);
        playing = true, again = now + 200;
    }
}
namespace {
int64_t clock_ns(clockid_t which) {
    timespec t{};
    clock_gettime(which, &t);
    return int64_t(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
}
struct Hints {
    APerformanceHintSession* session = nullptr;
    int64_t wall = 0, cpu = 0;
    bool asked = false, relaxed = false;
    ~Hints() {
        if (session) APerformanceHint_closeSession(session);
    }
};
// Work for a sixtieth of a second, and what it should take: half of it, so a frame is ready early
// (what is shown answers the input sooner) with room for a heavier one. A hot or saving phone: most of it.
constexpr int64_t kFrame = 16'683'333, kTarget = 8'000'000, kSparingTarget = 12'000'000;
}  // namespace
void frame_work() {
    static thread_local Hints h;
    if (!h.asked) {
        h.asked = true;
        const char* option = std::getenv("MKDD_PHONE_HINTS");
        if (option && std::string_view(option) == "0") return;
        APerformanceHintManager* const manager = APerformanceHint_getManager();
        const int32_t thread = gettid();
        if (manager) h.session = APerformanceHint_createSession(manager, &thread, 1, kTarget);  // (null: a phone without them)
        if (h.session) h.wall = clock_ns(CLOCK_MONOTONIC), h.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        return;
    }
    if (!h.session) return;
    const int64_t wall = clock_ns(CLOCK_MONOTONIC);
    const int64_t passed = wall - h.wall;
    if (passed < kFrame - 1'000'000) return;
    const int64_t cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID), worked = cpu - h.cpu;
    h.wall = wall, h.cpu = cpu;
    if (passed > 1'000'000'000) return;  // (parked, or away in the background: nothing to say of it)
    if (const bool sparing = hot() || saving(); sparing != h.relaxed) {
        h.relaxed = sparing;
        APerformanceHint_updateTargetWorkDuration(h.session, sparing ? kSparingTarget : kTarget);
    }
    // (A longer frame's work for a sixtieth of a second: races of three and four players run at 30.)
    const int64_t share = worked * kFrame / passed;
    if (share > 0) APerformanceHint_reportActualWorkDuration(h.session, share);
}
#endif

}  // namespace mkdd::phone
