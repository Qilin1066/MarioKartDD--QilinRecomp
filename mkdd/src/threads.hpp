// The thread model (threads.cpp).
#pragma once

#include <cstdint>
#include <span>

#include "qilin/rt/system.hpp"

namespace mkdd {

// The main thread: the OS's default thread, running on `main_cpu`.
// What the recorder keeps for each guest thread (gpu.hpp's set_matrix_context: sets it, returns
// the one before), exchanged as they switch. Null: nothing. Set before the game runs (hw.cpp).
inline uint8_t (*g_drawing_context)(uint8_t) = nullptr;

void init_threads(qilin::rt::Cpu& main_cpu);
std::span<const qilin::rt::Provided> thread_replacements();

// Sleep the running thread on a queue (a guest OSThreadQueue's address, or a
// key of the runtime's own below 0x80000000), and wake every thread on one.
void wait_on(qilin::rt::Cpu& c, uint32_t queue);
void wake_all(qilin::rt::Cpu& c, uint32_t queue);

// Development: log every guest thread with its state, priority, what it
// sleeps on and its call stack (the return addresses up its back chain). Call
// from the guest's running thread. MKDD_THREADS=<seconds>[,<seconds>...] does it at
// that much game time (vi.cpp), to see what a game that stands still waits for.
void log_threads();

// Run fn(arg) on a new host thread with a stack big enough for lifted code
// (16 MB), detached.
void run_on_host_thread(void (*fn)(void*), void* arg);

// A guest thread's function returned or it called OSExitThread: hand the guest
// CPU on. It does not return: its stack is let go of by the thread that runs next.
void finish_thread(qilin::rt::Cpu& c, uint32_t value);

}  // namespace mkdd
