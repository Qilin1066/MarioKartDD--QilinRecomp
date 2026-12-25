// Host thread priorities: the threads that pace frames (the game's, the GPU
// command thread, the main loop that presents) ahead of the ones that only
// need to finish eventually (shader compiles, cache saves), so background work
// never takes the core a frame is waiting on.
//
// Best effort: Linux lets anyone lower a thread (nice) but raising one needs
// CAP_SYS_NICE or an RLIMIT_NICE allowance, so there `high` usually stays
// normal and the gap comes from the background threads alone.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#if defined(__ANDROID__)
#include <sched.h>
#endif

namespace mkdd {

enum class Priority { background, high };

// Sets the calling thread's priority. True if the system took it. On Windows
// `high` also joins the multimedia scheduler's "Games" class (MMCSS), so the
// thread isn't held back behind background work.
bool set_this_thread_priority(Priority p);

// On a phone whose cores aren't all alike (big.LITTLE): the calling thread is kept to the
// slower ones, so background work (shader compiles) never takes a fast core from the game.
// True if it was; false where every core is the same, or elsewhere than Android.
bool keep_off_fastest_cores();
// The other way round, for the threads that pace everything else (the game's): kept to the cores
// faster than the slowest kind, so the scheduler can't put one back on a slow core after a wait.
// Only where there are at least two of those.
bool keep_on_fast_cores();
// A thread takes the cores of the one that starts it: a worker the game's thread may start calls
// this first, so it isn't kept to the game's cores. (Here: the tests of its callers link no
// priority.cpp.)
inline void run_on_any_core() {
#if defined(__ANDROID__)
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < CPU_SETSIZE; ++i) CPU_SET(i, &set);
    (void)sched_setaffinity(0, sizeof set, &set);  // (the system leaves out those there aren't)
#endif
}
// The choice itself, from each core's top clock (kHz; 0: unknown): the cores to run on, a bit each,
// or 0 to leave the thread alone (one kind of core, too few of them, or clocks that can't be read).
constexpr uint64_t slower_cores(std::span<const unsigned long> clocks) {
    unsigned long top = 0;
    for (const unsigned long khz : clocks) top = khz > top ? khz : top;
    uint64_t set = 0;
    for (size_t i = 0; i < clocks.size() && i < 64; ++i)
        if (clocks[i] != 0 && clocks[i] < top) set |= uint64_t{1} << i;
    return set;
}
constexpr uint64_t faster_cores(std::span<const unsigned long> clocks) {
    unsigned long low = 0;
    for (const unsigned long khz : clocks) {
        if (khz == 0) return 0;
        low = low == 0 || khz < low ? khz : low;
    }
    uint64_t set = 0;
    unsigned n = 0;
    for (size_t i = 0; i < clocks.size() && i < 64; ++i)
        if (clocks[i] > low) set |= uint64_t{1} << i, ++n;
    return n >= 2 ? set : 0;
}
// How many background compile threads to run on a machine with `cores` (at least one).
unsigned background_workers(unsigned cores);

// Android 13 and up (ADPF, the performance hint API): the calling thread joins the game's session, so
// the system gives its threads the cores and clocks the work they report needs, rather than
// finding out by itself after a slow frame. The game's threads, the GPU thread, the DSP's and the
// main loop join it. Elsewhere, and where the system has no such session, nothing.
void join_performance_session();
// The game's work in the last retrace (its threads' time not idle) against the retrace's length.
void report_game_work(uint64_t busy_ns, uint64_t target_ns);
// The threads in the session (0: none yet; -1: the system has no session for the game, or elsewhere).
int performance_session_threads();
// The memory the system has (bytes; 0: not known). Android and Linux only.
uint64_t physical_memory_bytes();
// Android 11 and up: the refresh this game's frames want of the display (`native_window` an
// ANativeWindow; hz 0: no wish), which lets a 90 Hz screen run at 60 for a game at 60. Asked again
// only when the window or the rate changes: 1 asked, 0 not asked again, -1 the system has no such
// call, -2 it refused. Elsewhere 0.
int ask_display_rate(void* native_window, float hz);
// The display's refresh as Android last said it (GameActivity's display listener), 0 if not known
// or elsewhere.
float display_refresh_hz();

// Once, at start, on Windows: the process at above-normal priority
// (MKDD_PRIORITY=normal leaves it normal), so other programs' busy threads
// don't hold the game's back; and no throttling when the window is hidden or
// covered (Windows 11: slower cores, its timer request ignored; the game's
// clock runs regardless). Elsewhere nothing.
void tune_process();

// The display's last vblank and refresh period, on the steady clock (ns), from
// the compositor (Windows: DwmGetCompositionTimingInfo). False where there are none.
bool display_vblank(uint64_t& vblank_ns, uint64_t& period_ns);

// How long the computer has slept since it started, in seconds, on the clocks that tell (one that
// counts sleep against one that doesn't); 0 where there are none. A growth is a sleep.
double slept_seconds();

// Whether the screens were turned off by the system since the last call, having been on (Windows; elsewhere
// never). Told from watch_screen_dark on, called once.
void watch_screen_dark();
bool take_screen_dark();

}  // namespace mkdd
