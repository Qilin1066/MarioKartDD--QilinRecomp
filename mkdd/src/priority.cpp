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
#include <jni.h>
#include <atomic>
#endif

namespace mkdd {

#if defined(_WIN32)
namespace {
// Looked up when first needed, so the program doesn't need dwmapi.dll
// to start (it is always there on Windows 10 and 11).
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
    // Highest within the process's class: 12 with tune_process's. At 11 (above normal in both), a thread whose time
    // had come waited for any other program's threads of that same level to use up their turns, 16 ms each: another
    // game started the same way, on a busy computer, held a picture up for 30 ms.
    // Not the multimedia scheduler's "Games" class: its 17 was taken back by this very call, or not, by chance;
    // and a thread of it that works most of a frame is put at priority 1 for 2 ms of every 10.
    return SetThreadPriority(GetCurrentThread(), p == Priority::high ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_BELOW_NORMAL) != 0;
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
std::atomic<float> g_refresh_said{0.0f};  // (nativeDisplayRefresh)
}  // namespace
#endif

uint64_t physical_memory_bytes() {
#if defined(__linux__)
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? uint64_t(pages) * uint64_t(size) : 0;
#else
    return 0;
#endif
}

float display_refresh_hz() {
#if defined(__ANDROID__)
    return g_refresh_said.load(std::memory_order_relaxed);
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
    mkdd::g_refresh_said.store(hz > 1.0f && hz < 1000.0f ? float(hz) : 0.0f, std::memory_order_relaxed);
}
#endif
