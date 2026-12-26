// precise_sleep.hpp: each system's own timer.
#include "qilin/host/precise_sleep.hpp"

#include <algorithm>
#include <cstdint>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace qilin::host {

bool has_precise_timers() {
#if defined(_WIN32)
    static const bool has = [] {
        const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
        if (timer) CloseHandle(timer);
        return timer != nullptr;
    }();
    return has;
#else
    return true;
#endif
}

void sleep_until(std::chrono::steady_clock::time_point until) {
    using namespace std::chrono;
#if defined(_WIN32)
    struct Timer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        Timer() = default;
        Timer(const Timer&) = delete;
        Timer& operator=(const Timer&) = delete;
        ~Timer() {
            if (handle) CloseHandle(handle);
        }
    };
    static thread_local const Timer timer;
    while (timer.handle) {
        const int64_t left = duration_cast<nanoseconds>(until - steady_clock::now()).count();
        if (left <= 0) return;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, (left + 99) / 100);  // relative, in 100 ns units
        if (!SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer.handle, INFINITE) != WAIT_OBJECT_0) break;
    }
#elif defined(__APPLE__)
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b{};
        mach_timebase_info(&b);
        return b;
    }();
    while (base.numer) {
        const int64_t left = duration_cast<nanoseconds>(until - steady_clock::now()).count();
        if (left <= 0) return;
        if (mach_wait_until(mach_absolute_time() + uint64_t(left) * base.denom / base.numer) != KERN_SUCCESS) break;
    }
#endif
    std::this_thread::sleep_until(until);  // (Linux, Android; and Windows before 10 1803)
}

}  // namespace qilin::host
