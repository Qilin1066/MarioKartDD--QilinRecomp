// Host thread priorities: the threads that pace frames (the game's, the GPU
// command thread, the main loop that presents) ahead of the ones that only
// need to finish eventually (shader compiles, cache saves), so background work
// never takes the core a frame is waiting on.
//
// Best effort: Linux lets anyone lower a thread (nice) but raising one needs
// CAP_SYS_NICE or an RLIMIT_NICE allowance, so there `high` usually stays
// normal and the gap comes from the background threads alone.
#pragma once

#include <cstdint>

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
// How many background compile threads to run on a machine with `cores` (at least one).
unsigned background_workers(unsigned cores);

// Once, at start, on Windows: the process at above-normal priority
// (MKDD_PRIORITY=normal leaves it normal), so other programs' busy threads
// don't hold the game's back; and no throttling when the window is hidden or
// covered (Windows 11: slower cores, its timer request ignored; the game's
// clock runs regardless). Elsewhere nothing.
void tune_process();

// The display's last vblank and refresh period, on the steady clock (ns), from
// the compositor (Windows: DwmGetCompositionTimingInfo). False where there are none.
bool display_vblank(uint64_t& vblank_ns, uint64_t& period_ns);

}  // namespace mkdd
