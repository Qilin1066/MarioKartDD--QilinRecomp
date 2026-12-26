// A sampling profiler for development (profile.cpp).
#pragma once

#include <cstdint>

namespace mkdd {

// With MKDD_PROFILE=<file> set, sample the instruction address every
// millisecond of CPU time and write the counts to <file> every five seconds.
// Without it, nothing.
void start_profiler();

// The CPU time this thread has had so far, in the finest unit the system counts: CPU cycles on
// Windows (QueryThreadCycleTime), nanoseconds elsewhere (thread_cpu_unit says which). For timings
// that time taken by other programs on a busy machine doesn't move, as a clock's does.
uint64_t thread_cpu_ticks();
const char* thread_cpu_unit();

// The program's memory: what is in RAM (Windows; elsewhere the most there has been), and the page
// faults so far (memory the system had to hand over or map again: each costs a microsecond or so).
struct ProcessMemory {
    uint64_t bytes = 0, faults = 0;
};
ProcessMemory process_memory();

}  // namespace mkdd
