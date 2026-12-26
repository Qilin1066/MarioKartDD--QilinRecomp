// The poll clock's alarm (poll_alarm.hpp), the last stretch before a deadline (cpu_rest.hpp), and when Windows' fine
// clock tick is asked for (clock_tick.hpp).
#include "clock_tick.hpp"
#include "cpu_rest.hpp"
#include "poll_alarm.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::microseconds;
using std::chrono::milliseconds;
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) ++failures;
}

struct Sleeper {
    mkdd::PollAlarm alarm;
    std::atomic<int> wakes{0};
    std::atomic<bool> quit{false};
    std::thread thread{[this] {
        while (!quit) {
            alarm.wait();
            ++wakes;
        }
    }};
    ~Sleeper() {
        quit = true;
        alarm.set(0);
        thread.join();
    }
    int after(milliseconds t) {
        std::this_thread::sleep_for(t);
        return wakes.exchange(0);
    }
    // The same, but waiting for the first: a busy machine may come to it long after its time.
    int once() {
        for (const auto end = Clock::now() + std::chrono::seconds(5); !wakes && Clock::now() < end;) std::this_thread::sleep_for(milliseconds(1));
        return after(milliseconds(20));
    }
};

void alarm() {
    Sleeper s;
    check(s.after(milliseconds(30)) == 0, "an alarm never set doesn't go off");
    s.alarm.set(5'000'000);
    check(s.once() == 1, "it goes off once");
    for (int i = 0; i < 200; ++i) s.alarm.set(1'000'000'000 - i * 100'000);
    const int woken = s.after(milliseconds(1));
#if defined(_WIN32) || defined(__linux__)
    check(woken == 0, "setting it again and again wakes nobody");
#else
    (void)woken;
#endif
    s.alarm.clear();
    check(s.after(milliseconds(1100)) <= 1, "cleared, it doesn't go off");
    (void)s.after(milliseconds(1));
    s.alarm.set(10'000'000'000);
    s.alarm.set(1'000'000);
    check(s.once() >= 1, "a sooner time takes the place of a later one");
    s.alarm.set(1'000'000);
    s.alarm.set(10'000'000'000);
    check(s.after(milliseconds(60)) <= 1, "and a later one that of a sooner");
    (void)s.after(milliseconds(1));
    s.alarm.set(-5);
    check(s.once() == 1, "a time past goes off at once");
}

void rest(mkdd::CpuRest kind) {
    std::atomic<bool> flag{false};
    std::vector<int64_t> late;
    bool early = false, told = false;
    for (int i = 0; i < 400; ++i) {
        const auto end = Clock::now() + microseconds(20 + i);
        told |= mkdd::rest_until(flag, end, kind);
        const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - end).count();
        early |= ns < 0;
        late.push_back(ns);
    }
    std::sort(late.begin(), late.end());
    std::printf("late by %lld ns (middle), %lld (nine in ten)\n", static_cast<long long>(late[200]), static_cast<long long>(late[360]));
    check(!early && !told, "a rest ends at its time, not before");
    check(late[100] < 20'000, "and not after it");
    std::thread other([&] {
        std::this_thread::sleep_for(milliseconds(20));
        flag = true;
    });
    const auto began = Clock::now();
    const bool by_flag = mkdd::rest_until(flag, began + std::chrono::seconds(5), kind);
    check(by_flag && Clock::now() - began < std::chrono::seconds(2), "a flag set by another thread ends it");
    other.join();
}
}  // namespace

// The requests the system would count, after each look.
void tick() {
    int held = 0;
    const auto set = [&held](bool on) { return held += on ? 1 : -1, true; };
    mkdd::ClockTick laptop(nullptr, true);
    check(laptop.look(false, set) && held == 1 && !laptop.look(false, set) && held == 1, "on the mains the tick is asked for, once");
    check(laptop.look(true, set) && held == 0 && !laptop.look(std::nullopt, set) && held == 0, "unplugged it is given back, and stays so while the system can't tell");
    check(laptop.look(false, set) && held == 1 && laptop.on(), "plugged in again it is asked for again");
    check(!laptop.look(true, [](bool) { return false; }) && laptop.on() && laptop.look(true, set) && held == 0, "a refusal changes nothing, and it is tried again");
    mkdd::ClockTick old(nullptr, false), always("1", true), never("0", false);
    check(old.look(true, set) && held == 1 && always.look(true, set) && held == 2 && !never.look(false, set) && held == 2,
          "without precise timers on battery as well; MKDD_TIMER_TICK before all");
}

int main() {
    tick();
    alarm();
    rest(mkdd::CpuRest::pause);
    const mkdd::CpuRest own = mkdd::cpu_rest();
    std::printf("this processor: %s\n", own == mkdd::CpuRest::mwaitx ? "MWAITX" : own == mkdd::CpuRest::umwait ? "UMWAIT" : "pauses");
    if (own != mkdd::CpuRest::pause) rest(own);
    return failures ? 1 : 0;
}
