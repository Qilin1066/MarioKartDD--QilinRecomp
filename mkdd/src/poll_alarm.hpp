// An alarm one thread sleeps on and another sets, without waking it: only the time itself does. (The poll clock's:
// os.cpp. With a wait of the sleeper's own, each new time woke it, to go back to sleep until that.)
//
// Windows: a waitable timer. Linux, Android: a timerfd. Elsewhere a condition variable, where only a time sooner than
// the one slept for wakes the sleeper.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <sys/timerfd.h>
#include <unistd.h>
#endif

namespace mkdd {

class PollAlarm {
public:
    PollAlarm() {
#if defined(_WIN32)
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // (before Windows 10 1803)
#elif defined(__linux__)
        timer_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
#endif
    }
    ~PollAlarm() {
#if defined(_WIN32)
        if (timer_) CloseHandle(timer_);
#elif defined(__linux__)
        if (timer_ >= 0) close(timer_);
#endif
    }
    PollAlarm(const PollAlarm&) = delete;
    PollAlarm& operator=(const PollAlarm&) = delete;

    // To go off in `ns` (0 and less: at once), in place of any time set before.
    void set(int64_t ns) {
        if (ns < 1) ns = 1;
#if defined(_WIN32)
        LARGE_INTEGER due;
        due.QuadPart = -((ns + 99) / 100);
        if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) return;
#elif defined(__linux__)
        itimerspec at{};
        at.it_value.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
        at.it_value.tv_nsec = static_cast<long>(ns % 1'000'000'000);
        if (timer_ >= 0 && timerfd_settime(timer_, 0, &at, nullptr) == 0) return;
#endif
        const auto at_time = Clock::now() + std::chrono::nanoseconds(ns);
        bool sooner;
        {
            const std::lock_guard l(lock_);
            at_ = at_time;
            sooner = at_ < sleeping_until_;
        }
        if (sooner) changed_.notify_one();
    }
    // Not at all, until the next set().
    void clear() {
#if defined(_WIN32)
        if (timer_) {
            CancelWaitableTimer(timer_);
            return;
        }
#elif defined(__linux__)
        const itimerspec none{};
        if (timer_ >= 0) {
            timerfd_settime(timer_, 0, &none, nullptr);
            return;
        }
#endif
        const std::lock_guard l(lock_);
        at_ = Clock::time_point::max();
    }
    // Sleeps until it goes off (one that went off before the call counts). It may return early.
    void wait() {
#if defined(_WIN32)
        if (timer_) {
            if (WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return;
        }
#elif defined(__linux__)
        if (timer_ >= 0) {
            uint64_t times = 0;
            if (read(timer_, &times, sizeof times) < 0 && errno != EINTR) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return;
        }
#endif
        std::unique_lock l(lock_);
        while (at_ > Clock::now()) {
            sleeping_until_ = at_;
            if (at_ == Clock::time_point::max()) changed_.wait(l);
            else changed_.wait_until(l, at_);
            sleeping_until_ = Clock::time_point::min();
        }
        at_ = Clock::time_point::max();
    }

private:
    using Clock = std::chrono::steady_clock;
#if defined(_WIN32)
    HANDLE timer_ = nullptr;
#elif defined(__linux__)
    int timer_ = -1;
#endif
    std::mutex lock_;
    std::condition_variable changed_;
    Clock::time_point at_ = Clock::time_point::max(), sleeping_until_ = Clock::time_point::min();
};

}  // namespace mkdd
