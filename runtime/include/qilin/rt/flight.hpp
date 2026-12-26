// A flight recorder for stutter: each thread that has a part in a picture notes what it begins, and
// when, in a small ring of its own (no locks, no allocation past the first note). When a picture comes
// late, what every thread did in that time goes to the log as one block, with a line that says why:
// work of ours, a wait for another thread or the GPU, or the system not running us (another program
// busy). Told apart by the processor time each thread had against the time that passed.
//
// MKDD_FLIGHT=0 turns it off; MKDD_FLIGHT=<ms> sets how late a picture has to be (12).
#pragma once

#include <atomic>
#include <cstdint>

namespace qilin::rt::flight {

enum class Kind : uint8_t {
    work,     // should be running all the while: time without the processor is time taken from it
    background,  // work no picture waits for, on a thread that comes last: without the processor for long, and that is as it should be
    idle,     // nothing to do, or waiting for a time of its own choosing: never why a picture is late
    wait,     // held up by another thread, the GPU or the driver: `what` says which
    starved,  // its time had come and the system hadn't run it yet
    test,     // a development tool's work (dumps, captures, the profiler): not a player's
};
// What a thread can be doing. Lives as long as the program (static or constexpr).
struct Stage {
    const char* what;
    Kind kind;
};

// This thread begins `stage`: what it did before ends.
void begin(const Stage& stage);
// The same as of a moment that has passed (steady clock, ns), not before the last note's.
void begin_at(const Stage& stage, uint64_t at_ns);
// `stage` for as long as this lives, then what the thread did before.
class Scope {
public:
    explicit Scope(const Stage& stage);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    const Stage* before_;
};
// A wait's time was up at `due_ns` and the thread runs only now: noted if it is over 2 ms late.
void woke(uint64_t due_ns);

// A number that only grows, whose growth over a late picture goes into the block ("disc reads"). A few
// of them; before start(). `scale` divides it.
void count(const char* what, const std::atomic<uint64_t>& number, uint64_t scale = 1);
// The process's page faults so far.
void count_faults(uint64_t (*faults)());

// The pictures of one kind ("the game's pictures"), each noted by the thread that makes it; a gap of
// `period` and the threshold more, that the thread didn't spend idle, is a late one.
class Pictures {
public:
    explicit constexpr Pictures(const char* what) : what_(what) {}
    void came(uint64_t period_ns);
    void restart() { last_ = 0; }  // (a pause, a menu: the next one isn't late)

private:
    const char* what_;
    uint64_t last_ = 0, idle_ = 0, faults_ = 0;
    uint64_t counts_[4] = {};
};

// The thread that writes the blocks. Nothing is noted before.
void start();
bool on();
// (set_thread_role calls it: the thread's name in the blocks.)
void name_thread(const char* role);
// (tests) Called with each block instead of the log.
void set_writer(void (*to)(const char* block));

}  // namespace qilin::rt::flight
