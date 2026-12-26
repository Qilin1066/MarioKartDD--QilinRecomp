// Stacks to switch between on one host thread: what each guest thread runs on (threads.cpp).
//
// Exactly one guest thread runs at a time, so they need no host threads of their own. As host
// threads, every switch between two of them went through the system's scheduler: a wake of one (a
// system call), a wait of the other (another), and whatever time the woken one took to get a core,
// tens of microseconds on an idle PC, more on a phone whose cores sleep, and as long as a time slice
// where other programs keep every core busy. Here a switch is a function call that exchanges the
// stack pointer and the registers a call must keep: tens of nanoseconds, on the same core, with its
// caches as they were.
//
// Windows: the system's own fibers, which keep what its exception handling and stack guards need.
// Elsewhere: a mapped stack with a guard page below it, and a few lines of assembly.
#pragma once

#include <cstddef>

namespace mkdd {

struct Fiber;

// The calling thread as a fiber (it must be one to switch to another and be switched back to).
// Called again on the same thread, the same one.
Fiber* fiber_of_this_thread();
// A stack of `size` bytes on which fn(arg) runs once it is switched to. fn never returns: it
// switches away for good, and whoever runs next frees it. Null where the system has no memory for one.
Fiber* make_fiber(std::size_t size, void (*fn)(void*), void* arg);
// From the running fiber `from` to `to`; returns when something switches back to `from`.
// `last`: `from` never runs again.
void switch_fiber(Fiber* from, Fiber* to, bool last = false);
// Not the running one, nor the thread's own. What is on its stack is not unwound.
void free_fiber(Fiber* fiber);
// Whether the caller is on a stack made here rather than on its thread's own.
bool on_made_stack();

// Run fn(arg) on a thread's own stack: at once where the caller is on one, else on a thread started
// for it, waited for. For what a system library ties to the thread's stack (Android's Java calls).
void on_thread_stack(void (*fn)(void*), void* arg);

}  // namespace mkdd
