// Host thread priorities (priority.hpp).
#include "priority.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>  // the types only: the function is looked up at run time
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#include <time.h>
#else
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <cstdio>
#include <vector>
#endif
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <jni.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#endif

namespace mkdd {

#if defined(_WIN32)
namespace {
// Looked up when first needed, so the program needs neither avrt.dll nor
// dwmapi.dll to start (both are always there on Windows 10 and 11).
template <class F>
F from_dll(const wchar_t* dll, const char* name) {
    // (From System32 only: by name alone, a file of that name in the game's or the current folder was loaded first.)
    HMODULE m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}
}  // namespace
#endif

bool set_this_thread_priority(Priority p) {
#if defined(_WIN32)
    // A task belongs to the calling thread. Keep its handle for a later demotion
    // and avoid registering the same thread again on a repeated high request.
    thread_local HANDLE task = nullptr;
    if (p == Priority::high) {
        if (!task) {
            using Join = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
            static const Join join = from_dll<Join>(L"avrt.dll", "AvSetMmThreadCharacteristicsW");
            DWORD index = 0;
            if (join) task = join(L"Games", &index);
        }
    } else if (task) {
        using Revert = BOOL(WINAPI*)(HANDLE);
        static const Revert revert = from_dll<Revert>(L"avrt.dll", "AvRevertMmThreadCharacteristics");
        if (revert && revert(task)) task = nullptr;
    }
    const bool changed = SetThreadPriority(GetCurrentThread(),
                                           p == Priority::high ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_BELOW_NORMAL) != 0;
    return changed && (p == Priority::high || task == nullptr);
#elif defined(__APPLE__)
    return pthread_set_qos_class_self_np(p == Priority::high ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_UTILITY, 0) == 0;
#else
    const id_t tid = static_cast<id_t>(syscall(SYS_gettid));  // per thread on Linux
    return setpriority(PRIO_PROCESS, tid, p == Priority::high ? -5 : 10) == 0;
#endif
}

#if defined(__ANDROID__)
namespace {
// Each core's top clock (cpufreq's cpuinfo_max_freq, kHz), 0 where it can't be read.
std::vector<unsigned long> core_clocks() {
    std::vector<unsigned long> clocks;
    const long n = sysconf(_SC_NPROCESSORS_CONF);
    for (long i = 0; i < n && i < CPU_SETSIZE; ++i) {
        char path[96];
        std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", i);
        unsigned long khz = 0;
        if (FILE* f = std::fopen(path, "r")) {
            if (std::fscanf(f, "%lu", &khz) != 1) khz = 0;
            std::fclose(f);
        }
        clocks.push_back(khz);
    }
    return clocks;
}
}  // namespace
#endif

#if defined(__ANDROID__)
namespace {
const std::vector<unsigned long>& known_clocks() {
    static const std::vector<unsigned long> clocks = core_clocks();
    return clocks;
}
bool run_on(uint64_t cores) {
    if (!cores) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < 64; ++i)
        if (cores >> i & 1) CPU_SET(i, &set);
    return sched_setaffinity(0, sizeof set, &set) == 0;  // (0: the calling thread)
}
}  // namespace
#endif

bool keep_off_fastest_cores() {
#if defined(__ANDROID__)
    return run_on(slower_cores(known_clocks()));
#else
    return false;
#endif
}

bool keep_on_fast_cores() {
#if defined(__ANDROID__)
    return run_on(faster_cores(known_clocks()));
#else
    return false;
#endif
}

unsigned background_workers(unsigned cores) {
#if defined(__ANDROID__)
    // A phone's few fast cores run the game, the GPU commands' decoder and the drawing; more
    // compiling threads than that heat the chip and lower every core's clock, and each compile
    // takes memory a 4 GB phone hasn't to spare (issue #8: Redmi 14C, two fast cores of eight).
    return cores >= 6 ? 2u : 1u;
#else
    // Leave a core each for the game and the drawing thread; at most 8.
    return cores > 2 ? (cores - 2 < 8 ? cores - 2 : 8u) : 1u;
#endif
}

#if defined(__ANDROID__)
namespace {
// libandroid's functions newer than some phones' Android, looked up when first needed.
template <class F>
bool look_up(F& f, const char* name) {
    static void* const lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    f = lib ? reinterpret_cast<F>(dlsym(lib, name)) : nullptr;
    return f != nullptr;
}
// The performance hint session (Android 13's APerformanceHint_*; setThreads is Android 14's).
struct Hint {
    void* (*get_manager)() = nullptr;
    void* (*create)(void*, const int32_t*, size_t, int64_t) = nullptr;
    int (*update_target)(void*, int64_t) = nullptr;
    int (*report)(void*, int64_t) = nullptr;
    void (*close)(void*) = nullptr;
    int (*set_threads)(void*, const int32_t*, size_t) = nullptr;
    std::mutex lock;
    void* manager = nullptr;
    void* session = nullptr;
    std::vector<int32_t> tids;
    int64_t target = 0;
    unsigned refused = 0;
    bool changed = false, tried = false, usable = false;
};
Hint& hint() {
    static Hint& h = *new Hint;  // never destroyed: threads may join or report as the process ends
    return h;
}
bool thread_alive(int32_t tid) {
    char path[48];
    std::snprintf(path, sizeof path, "/proc/self/task/%d", int(tid));
    return access(path, F_OK) == 0;
}
std::atomic<int> g_session_threads{0};
std::atomic<float> g_display_hz{0.0f};
}  // namespace
#endif

void join_performance_session() {
#if defined(__ANDROID__)
    Hint& h = hint();
    const auto tid = static_cast<int32_t>(syscall(SYS_gettid));
    std::lock_guard l(h.lock);
    if (std::find(h.tids.begin(), h.tids.end(), tid) != h.tids.end()) return;
    h.tids.push_back(tid);
    h.changed = true;
#endif
}

void report_game_work(uint64_t busy_ns, uint64_t target_ns) {
#if defined(__ANDROID__)
    Hint& h = hint();
    std::unique_lock l(h.lock, std::try_to_lock);  // (never held up behind a thread joining: next time)
    if (!l.owns_lock() || target_ns == 0 || busy_ns == 0) return;
    if (!h.tried) {
        h.tried = true;
        h.usable = look_up(h.get_manager, "APerformanceHint_getManager") && look_up(h.create, "APerformanceHint_createSession") &&
                   look_up(h.update_target, "APerformanceHint_updateTargetWorkDuration") &&
                   look_up(h.report, "APerformanceHint_reportActualWorkDuration") && look_up(h.close, "APerformanceHint_closeSession");
        (void)look_up(h.set_threads, "APerformanceHint_setThreads");
        h.manager = h.usable ? h.get_manager() : nullptr;  // (null where the system has no hint service)
        h.usable = h.manager != nullptr;
        if (!h.usable) g_session_threads.store(-1, std::memory_order_relaxed);
    }
    if (!h.usable) return;
    if (h.changed) {
        h.changed = false;
        std::erase_if(h.tids, [](int32_t t) { return !thread_alive(t); });  // (a thread that ended can't be in one)
        if (!(h.session && h.set_threads && h.set_threads(h.session, h.tids.data(), h.tids.size()) == 0)) {
            if (h.session) h.close(h.session), h.session = nullptr;
            if (!h.tids.empty()) h.session = h.create(h.manager, h.tids.data(), h.tids.size(), static_cast<int64_t>(target_ns));
            h.target = static_cast<int64_t>(target_ns);
            if (!h.session && ++h.refused >= 3) h.usable = false, g_session_threads.store(-1, std::memory_order_relaxed);
        }
        if (h.session) g_session_threads.store(int(h.tids.size()), std::memory_order_relaxed);
    }
    if (!h.session) return;
    if (h.target != static_cast<int64_t>(target_ns) && h.update_target(h.session, static_cast<int64_t>(target_ns)) == 0)
        h.target = static_cast<int64_t>(target_ns);
    (void)h.report(h.session, static_cast<int64_t>(busy_ns));
#else
    (void)busy_ns, (void)target_ns;
#endif
}

int performance_session_threads() {
#if defined(__ANDROID__)
    return g_session_threads.load(std::memory_order_relaxed);
#else
    return -1;
#endif
}

uint64_t physical_memory_bytes() {
#if defined(__linux__)
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? uint64_t(pages) * uint64_t(size) : 0;
#else
    return 0;
#endif
}

int ask_display_rate(void* native_window, float hz) {
#if defined(__ANDROID__)
    static void* asked_window = nullptr;
    static float asked_hz = -1.0f;
    if (!native_window) asked_window = nullptr;  // (the surface gone: its next one, wherever it is, is asked anew)
    if (!native_window || (native_window == asked_window && hz == asked_hz)) return 0;
    asked_window = native_window, asked_hz = hz;
    using WithStrategy = int32_t (*)(void*, float, int8_t, int8_t);  // Android 12
    using Plain = int32_t (*)(void*, float, int8_t);                 // Android 11
    static WithStrategy with = nullptr;
    static Plain plain = nullptr;
    static const bool found = [] {
        const bool newer = look_up(with, "ANativeWindow_setFrameRateWithChangeStrategy");
        const bool older = look_up(plain, "ANativeWindow_setFrameRate");
        return newer || older;
    }();
    if (!found) return -1;
    // ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE (1): the frames come at this rate whatever the
    // display does, so a refresh it divides is wanted. ANATIVEWINDOW_CHANGE_FRAME_RATE_ALWAYS (1): even a
    // switch that isn't seamless (a moment's black, once, as the game's screen opens).
    const int32_t r = with ? with(native_window, hz, 1, 1) : plain(native_window, hz, 1);
    return r == 0 ? 1 : -2;
#else
    (void)native_window, (void)hz;
    return 0;
#endif
}

float display_refresh_hz() {
#if defined(__ANDROID__)
    return g_display_hz.load(std::memory_order_relaxed);
#else
    return 0.0f;
#endif
}

void tune_process() {
#if defined(_WIN32)
    // Above normal (MKDD_PRIORITY=normal: not), so that a busy machine's other programs at
    // normal priority (a build, say) don't take the core from the game's threads: their
    // threads at normal or above outrank anything of a normal process, and the retrace or a
    // frame then waits for them. The background threads stay below the high ones as before.
    const char* e = std::getenv("MKDD_PRIORITY");
    if (!(e && std::strcmp(e, "normal") == 0) && !SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        std::fprintf(stderr, "mkdd: the process's priority stays normal (error %lu)\n", static_cast<unsigned long>(GetLastError()));
#endif
#if defined(_WIN32) && defined(PROCESS_POWER_THROTTLING_CURRENT_VERSION)
    PROCESS_POWER_THROTTLING_STATE t{};
    t.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
#if defined(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
    t.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
#else
    t.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4;  // ..._IGNORE_TIMER_RESOLUTION
#endif
    t.StateMask = 0;  // neither: full speed, the timer as asked
    // Looked up at run time: the headers declare it only for Windows 8 and up.
    using Set = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    if (auto set = from_dll<Set>(L"kernel32.dll", "SetProcessInformation"))
        set(GetCurrentProcess(), ProcessPowerThrottling, &t, sizeof t);  // before Windows 10: refused, harmless
#endif
}

bool display_vblank(uint64_t& vblank_ns, uint64_t& period_ns) {
#if defined(_WIN32)
    using Get = HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*);
    static const Get get = from_dll<Get>(L"dwmapi.dll", "DwmGetCompositionTimingInfo");
    if (!get) return false;
    DWM_TIMING_INFO ti{};
    ti.cbSize = sizeof ti;
    if (FAILED(get(nullptr, &ti)) || ti.qpcRefreshPeriod == 0) return false;
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    const auto steady = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    const double ns_per_tick = 1e9 / double(freq.QuadPart);
    const double ago = double(int64_t(now.QuadPart) - int64_t(ti.qpcVBlank)) * ns_per_tick;  // negative: a vblank ahead
    vblank_ns = uint64_t(int64_t(steady) - int64_t(ago));
    period_ns = uint64_t(double(ti.qpcRefreshPeriod) * ns_per_tick);
    return period_ns > 0;
#else
    (void)vblank_ns, (void)period_ns;
    return false;
#endif
}

#if defined(_WIN32)
namespace {
// Told by the system, on a thread of its own, as the screens go dark or light up, from Windows 8 on.
// (WM_POWERBROADCAST goes to the window's procedure alone, SDL's.)
std::atomic<bool> g_screen_dark{false};
ULONG CALLBACK on_power(void*, ULONG type, void* setting) {
    const auto* const now = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (type == PBT_POWERSETTINGCHANGE && now && now->DataLength >= sizeof(DWORD)) {
        DWORD state = 1;  // 0: off, 1: on, 2: dimmed
        std::memcpy(&state, now->Data, sizeof state);
        // (How it is now comes at once: dark from the start, it isn't one gone dark.)
        static std::atomic<bool> lit{false};
        const bool was = lit.exchange(state != 0);
        g_screen_dark.store(state == 0 && was);
    }
    return 0;
}
}  // namespace
void watch_screen_dark() {
    // GUID_SESSION_DISPLAY_STATUS, and what powrprof.h has (not linked: it is there on every Windows).
    static constexpr GUID kDisplay{0x2B84C20E, 0xAD23, 0x4DDF, {0x93, 0xDB, 0x05, 0xFF, 0xBD, 0x7E, 0xFC, 0xA5}};
    struct Subscribe {
        ULONG(CALLBACK* callback)(void*, ULONG, void*);
        void* context;
    };
    static Subscribe subscribe{on_power, nullptr};
    static bool asked = false;
    if (std::exchange(asked, true)) return;
    const HMODULE lib = LoadLibraryExA("powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return;
    using Register = DWORD(WINAPI*)(const GUID*, DWORD, HANDLE, void**);
    const auto ask = reinterpret_cast<Register>(reinterpret_cast<void*>(GetProcAddress(lib, "PowerSettingRegisterNotification")));
    void* registered = nullptr;  // (for as long as the program runs)
    constexpr DWORD kCallback = 2;  // DEVICE_NOTIFY_CALLBACK
    if (ask) (void)ask(&kDisplay, kCallback, &subscribe, &registered);
}
bool take_screen_dark() { return g_screen_dark.exchange(false); }
#else
void watch_screen_dark() {}
bool take_screen_dark() { return false; }
#endif

double slept_seconds() {
#if defined(_WIN32)
    ULONGLONG awake = 0;  // 100 ns
    if (!QueryUnbiasedInterruptTime(&awake)) return 0;
    return double(GetTickCount64()) / 1000.0 - double(awake) / 1e7;
#elif defined(__APPLE__)
    // (Darwin's monotonic clock goes on through a sleep, its uptime one doesn't. The raw one of each: the
    // other is slewed to the time servers', and the difference grew without a sleep.)
    return (double(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)) - double(clock_gettime_nsec_np(CLOCK_UPTIME_RAW))) / 1e9;
#elif defined(CLOCK_BOOTTIME)
    timespec all{}, awake{};
    if (clock_gettime(CLOCK_BOOTTIME, &all) != 0 || clock_gettime(CLOCK_MONOTONIC, &awake) != 0) return 0;
    return double(all.tv_sec - awake.tv_sec) + double(all.tv_nsec - awake.tv_nsec) / 1e9;
#else
    return 0;
#endif
}

}  // namespace mkdd

#if defined(__ANDROID__)
// GameActivity's display listener: the refresh the display runs at now (after a mode change too).
extern "C" JNIEXPORT void JNICALL Java_io_github_qilin1066_mkdd_GameActivity_nativeDisplayRefresh(JNIEnv*, jclass, jfloat hz) {
    mkdd::g_display_hz.store(hz > 1.0f && hz < 1000.0f ? float(hz) : 0.0f, std::memory_order_relaxed);
}
#endif
