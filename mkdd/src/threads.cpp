// Threads, mutexes, message queues and alarms (dolphin/os's OSThread,
// OSMutex, OSMessage, OSAlarm), natively.
//
// Each guest thread runs on a stack of its own, with its own registers (a Cpu),
// all on one host thread, and exactly one of them runs at a time: the scheduler
// hands the guest CPU over (fiber.hpp) where the guest OS would switch, namely when
// the running thread blocks or yields, or when it wakes a thread of higher priority. Interrupts
// arrive at safe points (os.hpp), so preemption by an interrupt's wake-up
// happens there too. The rules are the OS's: priorities 0 (highest) to 31,
// first come first served within one, suspend counts, threads created
// suspended.
//
// Guest structures stay up to date where the game can read them: an OSThread's
// state, suspend count, priority and exit value, the current thread at
// 0x800000E4 and its context at 0x800000D4, the list of active threads from
// 0x800000DC, a mutex's owner and count, a message queue's ring. Who waits on
// what is kept here, by the guest address of the queue waited on.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX  // windows.h's min and max macros would break std::min
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "boot.hpp"
#include "build.hpp"
#include "fiber.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "priority.hpp"
#include "qilin/rt/report.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// OSThread (0x318 bytes), as OSCreateThread (800EB780) and __OSThreadInit
// (800EB010) fill it: its OSContext (0x2C8 bytes), then these.
constexpr uint32_t kState = 0x2C8, kAttr = 0x2CA, kSuspend = 0x2CC, kPriority = 0x2D0, kBase = 0x2D4, kVal = 0x2D8,
                   kQueue = 0x2DC, kQueueJoin = 0x2E8, kActiveNext = 0x2FC, kActivePrev = 0x300, kStackBase = 0x304,
                   kStackEnd = 0x308;
enum : uint16_t { kReady = 1, kRunning = 2, kWaiting = 4, kMoribund = 8 };
constexpr uint32_t kCurrentThread = 0x800000E4u, kDefaultThreadPtr = 0x800000D8u;
constexpr uint32_t kCurrentContext = 0x800000D4u, kCurrentContextPhysical = 0x800000C0u;
constexpr uint32_t kActiveHead = 0x800000DCu, kActiveTail = 0x800000E0u;
// The running build's (builds.cpp): OSThread.c's default thread, OSExitThread (a new thread's
// return address, OSCreateThread 800EB80C), and the floating-point error handler's slot of
// __OSErrorTable (OSCreateThread fills FPRs with -1 when one is set).
uint32_t default_thread() { return build::at("DefaultThread"); }
uint32_t os_exit_thread() { return build::at("OSExitThread"); }
uint32_t fpe_handler() { return build::at("__OSErrorTable") + 4 * 16; }
constexpr size_t kHostStack = 16u << 20;

uint32_t cached_object_address(uint32_t address, unsigned size) {
    // Guest synchronization objects have one host identity across MEM1 views.
    if (const uint32_t cached = rt::plain_memory(address, size)) return cached;
    return address;
}

struct ThreadCancelled {};

struct ThreadExit {
    uint32_t value;
};

struct Thread {
    uint32_t guest = 0;
    int priority = 16;           // the one it runs at: its own, or a higher one lent by a mutex's waiter
    int wanted_priority = 16;
    int base = 16;               // its own
    int suspend = 0;
    uint16_t state = kReady;
    bool detached = false;
    bool enabled = true;         // its interrupt-enable flag while it isn't running
    bool queued = false;         // on its priority's run queue, through `next` and `previous`
    uint8_t drawing = 0;         // its drawing context (g_drawing_context) while it isn't running
    bool cancelled = false;      // switched to once more, only to unwind what is on its stack
    bool cancel_pending = false;  // cancelled by an interrupt's handler while it ran: it ends when the interrupt is over
    uint32_t waiting_on = 0;     // the queue it sleeps on, or 0
    uint32_t entry = 0;
    Thread* next = nullptr;
    Thread* previous = nullptr;
    Fiber* fiber = nullptr;      // its stack: none before it first runs, nor once it has ended
    Cpu* cpu = nullptr;          // the main thread's lives in start_game
    std::unique_ptr<Cpu> own;    // other threads' here
    uint64_t ran_ns = 0;         // the time it has had the guest CPU, less idle waits (log_threads)
    ~Thread() { free_fiber(fiber); }
};

// By guest address. A dozen in this game: a look through the addresses, side by side, costs less than a tree's.
struct Listed {
    uint32_t guest;
    std::unique_ptr<Thread> thread;
};
std::vector<Listed>& g_threads = *new std::vector<Listed>;  // (never destroyed: the program ends with threads on their stacks)
Thread* g_current = nullptr;
struct RunQueue {  // first come, first served
    Thread* first = nullptr;
    Thread* last = nullptr;
};
RunQueue g_ready[32];
uint32_t g_ready_mask = 0;  // bit 31 - p: somebody is on priority p's queue
// Who sleeps on what, by the queue's guest address, in the order they went to sleep: one short list for
// every queue, with no memory asked for at each sleep and wake (a tree of queues, each a list, was).
struct Sleeper {
    uint32_t queue;
    Thread* thread;
};
std::vector<Sleeper>& g_sleepers = *new std::vector<Sleeper>;
// The mutexes that have an owner, in the order they were locked.
struct Held {
    uint32_t mutex;
    Thread* owner;
};
std::vector<Held>& g_held_mutexes = *new std::vector<Held>;
bool g_lent = false;         // a thread runs at another priority than its own
int g_scheduler_off = 0;     // OSDisableScheduler's count: no switch while it's above 0
// What the thread switched away from for good left behind, let go of by whoever runs next: its stack,
// and the thread itself where its guest address was taken by a new one while it was still on it.
Fiber* g_left_stack = nullptr;
std::vector<std::unique_ptr<Thread>>& g_replaced = *new std::vector<std::unique_ptr<Thread>>;

// The OS's list of active threads (__OSActiveThreadQueue), through each
// thread's link at +0x2FC: appended on creation, left on exit once detached.
void active_add(uint32_t t) {
    const uint32_t tail = rt::peek32(kActiveTail);
    if (tail) rt::poke32(tail + kActiveNext, t);
    else rt::poke32(kActiveHead, t);
    rt::poke32(t + kActivePrev, tail);
    rt::poke32(t + kActiveNext, 0);
    rt::poke32(kActiveTail, t);
}
void active_remove(uint32_t t) {
    const uint32_t next = rt::peek32(t + kActiveNext), prev = rt::peek32(t + kActivePrev);
    if (next) rt::poke32(next + kActivePrev, prev);
    else rt::poke32(kActiveTail, prev);
    if (prev) rt::poke32(prev + kActiveNext, next);
    else rt::poke32(kActiveHead, next);
}

void store(Thread* t) {
    // A finished thread reads as moribund until it's detached, then as 0.
    rt::poke16(t->guest + kState, t->state == kMoribund && t->detached ? 0 : t->state);
    rt::poke32(t->guest + kSuspend, static_cast<uint32_t>(t->suspend));
    rt::poke32(t->guest + kPriority, static_cast<uint32_t>(t->priority));
    rt::poke32(t->guest + kQueue, t->waiting_on);
}

Thread* find_thread(uint32_t guest) {
    for (const Listed& l : g_threads)
        if (l.guest == guest) return l.thread.get();
    return nullptr;
}
Thread* thread_at(Cpu& c, uint32_t guest) {
    Thread* const t = find_thread(guest);
    if (!t) rt::fatal(&c, "%08X isn't a thread OSCreateThread made", guest);
    return t;
}
Thread* list_thread(std::unique_ptr<Thread> t) {  // (in the order of their addresses, as recompute_priorities goes through them)
    const uint32_t guest = t->guest;
    const auto at = std::ranges::lower_bound(g_threads, guest, {}, &Listed::guest);
    return g_threads.insert(at, {guest, std::move(t)})->thread.get();
}

void run_queue_add(Thread* t) {
    RunQueue& q = g_ready[t->priority];
    t->next = nullptr, t->previous = q.last, t->queued = true;
    (q.last ? q.last->next : q.first) = t;
    q.last = t;
    g_ready_mask |= 0x80000000u >> t->priority;
}
void make_ready(Thread* t) {
    t->state = kReady;
    t->waiting_on = 0;
    if (t->suspend == 0) run_queue_add(t);
    store(t);
}
void unready(Thread* t) {
    if (!t->queued) return;
    RunQueue& q = g_ready[t->priority];
    (t->previous ? t->previous->next : q.first) = t->next;
    (t->next ? t->next->previous : q.last) = t->previous;
    t->next = t->previous = nullptr, t->queued = false;
    if (!q.first) g_ready_mask &= ~(0x80000000u >> t->priority);
}
Thread* best_ready() { return g_ready_mask ? g_ready[std::countl_zero(g_ready_mask)].first : nullptr; }

void thread_main(void* thread);
void recompute_priorities();

// The running thread's time so far goes to its account (for log_threads).
std::chrono::steady_clock::time_point g_running_since = std::chrono::steady_clock::now();
uint64_t g_idle_then = 0;
void account(Thread* t) {
    const auto now = std::chrono::steady_clock::now();
    const uint64_t idle = idle_time_ns(), wall = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_running_since).count());
    t->ran_ns += wall - std::min(wall, idle - g_idle_then);
    g_running_since = now, g_idle_then = idle;
}

void let_go_of_the_left() {
    if (g_left_stack) free_fiber(std::exchange(g_left_stack, nullptr));
    if (!g_replaced.empty()) std::erase_if(g_replaced, [](const auto& t) { return t.get() != g_current; });
}
// Hand the guest CPU to `next`; unless `leaving`, wait until it comes back.
void switch_to(Thread* next, bool leaving = false) {
    Thread* const me = g_current;
    account(me);
    me->enabled = interrupts_enabled();
    unready(next);
    next->state = kRunning;
    store(next);
    if (!next->fiber) {
        // (Refused, for want of memory say: asked again for up to five seconds, as rt::needed_thread.)
        for (int tries = 0; !next->fiber && tries <= 100; ++tries) {
            if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            next->fiber = make_fiber(kHostStack, thread_main, next);
        }
        if (!next->fiber) rt::fatal(me->cpu, "the system has no memory for a thread's stack: close other programs and try again");
    }
    g_current = next;
    rt::poke32(kCurrentThread, next->guest);
    rt::poke32(kCurrentContext, next->guest);  // its OSContext is its first member
    rt::poke32(kCurrentContextPhysical, next->guest & 0x3FFFFFFFu);
    rt::set_thread_cpu(next->cpu);  // for a crash report's call stack
    if (g_drawing_context) me->drawing = g_drawing_context(0);
    if (leaving) {
        g_left_stack = std::exchange(me->fiber, nullptr);
        switch_fiber(g_left_stack, next->fiber, true);
    }
    switch_fiber(me->fiber, next->fiber);
    if (me->cancelled) throw ThreadCancelled{};
    let_go_of_the_left();
    if (g_drawing_context) g_drawing_context(me->drawing);
    set_interrupts_enabled(me->enabled);
}
// Take a thread that isn't running off its stack: what the replacements keep there is let go of as the
// cancel unwinds it, and it comes straight back here.
Fiber* g_unwound_for = nullptr;
void unwind(Thread* t) {
    if (!t->fiber) return;  // (it never ran)
    t->cancelled = true;
    Cpu* const mine = g_current->cpu;
    const uint8_t drawing = g_drawing_context ? g_drawing_context(t->drawing) : uint8_t{0};
    g_unwound_for = g_current->fiber;
    rt::set_thread_cpu(t->cpu);
    switch_fiber(g_current->fiber, t->fiber);
    rt::set_thread_cpu(mine);
    if (g_drawing_context) g_drawing_context(drawing);
    free_fiber(std::exchange(t->fiber, nullptr));
}

// A wait inside the replacements (a full message queue, an empty one, the DVD's sync) made
// with the scheduler off (OSDisableScheduler: the reset functions, a critical section of the
// game's) keeps the CPU, as the OS's SelectThread would: no other thread runs, and the
// interrupts it waits for (the drive's, a callback's message) come in the idle loop until it is
// woken. One only another thread could end (a mutex's owner) can't end that way; nor can one
// still waiting after a second of the game's time, which on the console would hang: those run
// the other threads, as before, and the log says so once.
bool g_wait_for_thread = false;  // the wait in progress is for another thread (lock_mutex)
constexpr uint64_t kHeldWaitLimit = kTimerHz;

// A thread an interrupt's handler cancelled while it ran (OSCancelThread) ends as it gets the CPU
// back with the interrupt over, its exit value left as it was, as the OS's cancel leaves it.
void end_if_cancelled(Thread* t) {
    if (!t->cancel_pending || in_interrupt()) return;
    t->cancel_pending = false;
    throw ThreadExit{rt::peek32(t->guest + kVal)};
}

// The running thread can't go on (it waits, is suspended, or has exited): run
// another, or, with none ready, act as the OS's idle loop until an interrupt
// readies one. Returns when this thread runs again (never if `leaving`).
void block(Cpu& c, bool leaving = false) {
    Thread* me = g_current;
    const bool for_thread = std::exchange(g_wait_for_thread, false);
    bool hold = !leaving && g_scheduler_off > 0 && !for_thread && me->state == kWaiting;
    const uint64_t hold_until = hold ? time_base() + kHeldWaitLimit : 0;
    const auto let_go = [&](const char* why) {
        static unsigned told = 0;
        if (told < 4) ++told, rt::log("threads: a wait with the scheduler off %s: the other threads run meanwhile", why);
        hold = false;
    };
    for (;;) {
        if (hold && me->state == kReady && me->suspend == 0) {  // woken by an interrupt: it never left
            unready(me);
            me->state = kRunning;
            store(me);
            end_if_cancelled(me);
            return;
        }
        if (Thread* next = best_ready()) {
            if (next == me) {  // woken before another took its place
                unready(me);
                me->state = kRunning;
                store(me);
                end_if_cancelled(me);
                return;
            }
            if (hold && time_base() >= hold_until) let_go("lasted a second");
            if (!hold) {
                switch_to(next, leaving);
                if (!leaving) end_if_cancelled(me);
                return;
            }
        }
        if (deliver_interrupts_idle(c)) continue;
        bool exact;
        uint64_t deadline = next_timer_deadline(exact);
        if (deadline == UINT64_MAX && !has_pending_interrupts()) {
            if (hold && best_ready()) {
                let_go("can't end by an interrupt");
                continue;
            }
            rt::fatal(&c, "every guest thread is waiting, and nothing is left to wake one (deadlock)");
        }
        if (hold && best_ready() && hold_until < deadline) deadline = hold_until, exact = false;
        const uint64_t now = time_base();
        if (deadline > now)  // (a second at most: no deadline, only an interrupt pending, mustn't overflow the product)
            idle_sleep(std::min<uint64_t>(deadline - now, kTimerHz) * 1000000000 / kTimerHz, exact && deadline - now <= kTimerHz);
    }
}

void thread_main(void* thread) {
    Thread* const t = static_cast<Thread*>(thread);
    rt::prepare_crash_stack();  // lifted calls nest deep: an overflow is reported too
    let_go_of_the_left();
    set_interrupts_enabled(true);  // a new thread's context has interrupts on
    uint32_t value = 0;
    bool cancelled = false;
    try {
        rt::call(*t->cpu, t->entry);
        value = t->cpu->r[3];
    } catch (const ThreadCancelled&) {
        cancelled = true;
    } catch (const ThreadExit& e) {
        value = e.value;
    }
    if (cancelled) switch_fiber(t->fiber, g_unwound_for, true);  // (cancellation has released its locks)
    finish_thread(*t->cpu, value);
}

// Ready every thread sleeping on `queue`, without switching.
void wake_waiters(uint32_t queue) {
    bool any = false;
    for (const Sleeper& s : g_sleepers) any = any || s.queue == queue;
    if (!any) return;
    // (Only those still asleep on this queue: one woken another way that sleeps on another queue
    // by now was readied from there, and listed there still.)
    std::erase_if(g_sleepers, [queue](const Sleeper& s) {
        if (s.queue != queue) return false;
        if (s.thread->state == kWaiting && s.thread->waiting_on == queue) make_ready(s.thread);
        return true;
    });
    recompute_priorities();
}
// A queue made again: whoever slept on the old one isn't on it.
void forget_waiters(uint32_t queue) {
    std::erase_if(g_sleepers, [queue](const Sleeper& s) { return s.queue == queue; });
}

void leave_queue(Thread* t) {
    if (!t->waiting_on) return;
    std::erase_if(g_sleepers, [t](const Sleeper& s) { return s.thread == t; });
}

// The running thread waits on `queue`; it leaves the CPU only if `block_now`.
void enqueue_self(Cpu& c, uint32_t queue, bool block_now) {
    Thread* me = g_current;
    unready(me);     // woken earlier while the scheduler was off, and so on the run queue
    leave_queue(me);
    me->state = kWaiting;
    me->waiting_on = queue;
    store(me);
    g_sleepers.push_back({queue, me});
    recompute_priorities();
    if (block_now) block(c);
}
void sleep_on(Cpu& c, uint32_t queue) { enqueue_self(c, queue, true); }

bool can_reschedule() { return !in_interrupt() && g_scheduler_off <= 0; }

// Switch to a thread readied by the running one, if it outranks it.
void reschedule(Cpu& c) {
    if (!can_reschedule()) return;  // the interrupt's end switches (preempt)
    Thread* me = g_current;
    if (me->state != kRunning) {  // it slept or suspended itself while the scheduler was off
        block(c);
        return;
    }
    Thread* best = best_ready();
    if (best && best->priority < me->priority) {
        make_ready(me);
        switch_to(best);
    }
    (void)c;
}

// ---- alarms: by guest address; an OSAlarm keeps its handler at +0, the time
// it fires at +8, its period at +0x18 and a periodic alarm's start at +0x20
// (OSSetAlarm, 800E667C; OSSetPeriodicAlarm, 800E66E4), for code that reads them.
constexpr unsigned kAlarmSize = 0x28;
struct Alarm {
    uint64_t fire = 0, period = 0;
    uint32_t handler = 0, guest = 0;  // the callback receives the pointer that scheduled it
    uint64_t generation = 0;
    uint64_t order = 0;  // when it went into the OS's alarm queue (g_order)
    bool posted = false;  // periodic: a firing waits for its interrupt, out of the queue till then
};
std::map<uint32_t, Alarm> g_alarms;
uint64_t g_generation = 0, g_order = 0;

// OSTime is signed. Keep future deadlines within its range without overflowing the phase calculation.
uint64_t add_alarm_ticks(uint64_t now, uint64_t delay) {
    constexpr uint64_t kLastTick = INT64_MAX;
    return now + std::min(delay, kLastTick - now);
}

uint64_t next_periodic_fire(uint64_t start, uint64_t now, uint64_t period) {
    // Subtraction in unsigned ticks also gives the elapsed time from a negative start.
    return add_alarm_ticks(now, period - (now - start) % period);
}

uint64_t g_alarms_due = UINT64_MAX;  // the soonest that would be posted
void alarms_changed() {
    g_alarms_due = UINT64_MAX;
    for (const auto& [a, al] : g_alarms)
        if (al.handler && !al.posted) g_alarms_due = std::min(g_alarms_due, al.fire);
}
void poll_alarms() {
    if (g_alarms_due == UINT64_MAX) return;
    const uint64_t now = poll_now();
    if (now < g_alarms_due) return;
    // What is due goes to the interrupts in the order the OS's alarm queue fires it: by time, and
    // among equal times in the order set (InsertAlarm puts an alarm after those of its time), not
    // by the alarms' addresses. (Several are due at once after a stretch with no safe point.)
    struct Due {
        uint64_t fire, order;
        std::function<void(Cpu&)> work;
    };
    std::vector<Due> due;
    for (auto& [a, al] : g_alarms) {
        if (al.handler == 0 || al.posted || al.fire > now) continue;
        const uint64_t gen = al.generation;
        const uint32_t handler = al.handler, guest = al.guest, alarm = a;
        due.push_back({al.fire, al.order, {}});
        // A periodic alarm goes back into the queue when its interrupt is taken, as the OS's
        // DecrementerExceptionCallback reinserts it (InsertAlarm) after the time then, just before
        // the handler: so a firing still waiting (interrupts off) is the only one, however many
        // periods pass meanwhile.
        if (al.period) {
            al.posted = true;
        } else {
            al.handler = 0;  // one-shot: disarmed before its handler runs
        }
        due.back().work = [alarm, handler, guest, gen](Cpu& c) {
            const auto it = g_alarms.find(alarm);
            if (it == g_alarms.end() || it->second.generation != gen) return;  // cancelled or set again since
            Alarm& armed = it->second;
            const uint64_t t = armed.period ? time_base() : 0;
            if (armed.period && t < INT64_MAX) {
                if (armed.fire <= t) armed.fire = next_periodic_fire(armed.fire, t, armed.period);
                armed.order = ++g_order;
                armed.posted = false;
                note_deadline(armed.fire);
                rt::poke32(alarm + 8, static_cast<uint32_t>(armed.fire >> 32));
                rt::poke32(alarm + 12, static_cast<uint32_t>(armed.fire));
            } else {
                g_alarms.erase(it);
                rt::poke32(alarm, 0);
            }
            alarms_changed();
            guest_callback(c, handler, guest, g_current ? g_current->guest : 0);
        };
    }
    std::ranges::sort(due, [](const Due& x, const Due& y) { return x.fire != y.fire ? x.fire < y.fire : x.order < y.order; });
    for (Due& d : due) post_interrupt(std::move(d.work));
    alarms_changed();
}
uint64_t alarm_deadline() { return g_alarms_due; }

uint32_t arm(uint32_t guest, uint64_t fire, uint64_t period, uint32_t handler) {
    const uint32_t a = cached_object_address(guest, kAlarmSize);
    Alarm& al = g_alarms[a];
    al = {fire, period, handler, guest, ++g_generation, ++g_order, false};
    alarms_changed();
    note_deadline(fire);  // for a lifted loop running when it comes (the poll clock)
    rt::poke32(a, handler);
    rt::poke32(a + 8, static_cast<uint32_t>(fire >> 32));
    rt::poke32(a + 12, static_cast<uint32_t>(fire));
    rt::poke32(a + 0x18, static_cast<uint32_t>(period >> 32));
    rt::poke32(a + 0x1C, static_cast<uint32_t>(period));
    return a;
}
uint64_t arg64(const Cpu& c, unsigned r) { return uint64_t{c.r[r]} << 32 | c.r[r + 1]; }

// ---- the API: threads
void OSGetCurrentThread(Cpu& c) { c.r[3] = g_current->guest; }

void OSCreateThread(Cpu& c) {  // (thread, func, param, stack, stackSize, priority, attr) -> BOOL
    const uint32_t t = c.r[3], func = c.r[4], param = c.r[5], stack = c.r[6], size = c.r[7], attr = c.r[9];
    const int32_t prio = static_cast<int32_t>(c.r[8]);
    if (prio < 0 || prio > 31) {
        c.r[3] = 0;
        return;
    }
    if (const auto it = std::ranges::find(g_threads, t, &Listed::guest); it != g_threads.end()) {
        if (it->thread->state != kMoribund)
            rt::fatal(&c, "OSCreateThread on %08X, a thread that is still alive", t);
        if (!it->thread->detached) active_remove(t);  // never joined or detached: the OS would leave it listed
        // (Made again by an interrupt's handler that runs on the stack of the one that has just ended:
        // that stays until another runs.)
        if (it->thread.get() == g_current) g_replaced.push_back(std::move(it->thread));
        g_threads.erase(it);
    }
    auto th = std::make_unique<Thread>();
    th->guest = t;
    th->own = std::make_unique<Cpu>(rt::new_cpu());
    th->cpu = th->own.get();
    th->priority = th->base = prio;
    th->suspend = 1;
    th->state = kReady;
    th->detached = attr & 1;
    th->entry = func;
    Cpu& n = *th->cpu;
    const uint32_t top = stack & ~7u;
    rt::poke32(top - 8, 0);
    rt::poke32(top - 4, 0);
    n.r[1] = top - 8;
    n.r[2] = c.r[2];
    n.r[13] = c.r[13];
    n.r[3] = param;
    n.lr = os_exit_thread();
    if (rt::peek32(fpe_handler()) != 0)
        for (int i = 0; i < 32; ++i) n.ps0[i] = n.ps1[i] = std::bit_cast<double>(~uint64_t{0});
    // The guest's OSThread, as OSCreateThread fills it.
    std::memset(rt::guest_ptr(t + kState), 0, 0x318 - kState);
    rt::poke16(t + kAttr, static_cast<uint16_t>(attr & 1));
    rt::poke32(t + kBase, static_cast<uint32_t>(prio));
    rt::poke32(t + kVal, 0xFFFFFFFFu);
    rt::poke32(t + kStackBase, stack);
    rt::poke32(t + kStackEnd, stack - size);
    rt::poke32(stack - size, 0xDEADBABEu);
    store(list_thread(std::move(th)));
    active_add(t);
    c.r[3] = 1;
}

void OSResumeThread(Cpu& c) {  // (thread) -> the suspend count before
    Thread* t = thread_at(c, c.r[3]);
    const int was = t->suspend;
    c.r[3] = static_cast<uint32_t>(was);
    if (!was) return;
    --t->suspend;
    if (t->suspend == 0 && t->state == kReady) make_ready(t);
    else store(t);
    if (t->suspend) return;
    recompute_priorities();
    reschedule(c);
}

void OSSuspendThread(Cpu& c) {  // (thread) -> the suspend count before
    Thread* t = thread_at(c, c.r[3]);
    const int was = t->suspend++;
    c.r[3] = static_cast<uint32_t>(was);
    if (was != 0) {
        store(t);
        return;
    }
    if (t->state == kReady) unready(t);
    if (t == g_current && t->state != kWaiting) t->state = kReady;
    store(t);
    recompute_priorities();
    reschedule(c);
}

void OSYieldThread(Cpu& c) {
    // A yield is how the guest waits for others in a loop: a safe point, so an
    // interrupt (a read finishing, the retrace) can arrive, as it would mid-loop.
    deliver_interrupts(c);
    if (!can_reschedule()) return;
    Thread* me = g_current;
    if (me->state != kRunning) {  // asleep or suspended while the scheduler was off
        block(c);
        return;
    }
    Thread* best = best_ready();
    if (best && best->priority <= me->priority) {
        make_ready(me);
        switch_to(best);
    }
}

void OSExitThread(Cpu& c) {
    if (g_current->guest == default_thread()) rt::fatal(&c, "the main thread called OSExitThread");
    throw ThreadExit{c.r[3]};
}

void release_all_mutexes(Thread* t);

void OSCancelThread(Cpu& c) {
    Thread* t = thread_at(c, c.r[3]);
    // One that has ended: nothing, as the OS's switch on the state does. (A detached one left the
    // active list as it ended; unlinking it again would cut the list where its neighbours changed.)
    if (t->state == kMoribund) return;
    // The main thread runs on the program's own host thread, with nothing past it to end into: said
    // plainly, rather than an exception nothing catches (as OSExitThread on it is).
    if (t->guest == default_thread()) rt::fatal(&c, "the main thread was cancelled (OSCancelThread)");
    if (t == g_current) {
        if (in_interrupt()) {
            // An interrupt's handler (an alarm's) cancels the thread it interrupted. That thread's stack
            // is under the handler's: unwound from here, it took the interrupt's own end with it, and
            // none was delivered again (the game stood still). It ends when the interrupt is over, as
            // the OS's reschedule there leaves it; asleep or suspended, it is readied to end.
            t->cancel_pending = true;
            if (t->state == kWaiting || (t->state == kReady && t->suspend)) {
                leave_queue(t);
                t->suspend = 0;
                make_ready(t);
            }
            return;
        }
        throw ThreadExit{rt::peek32(t->guest + kVal)};
    }
    if (t->state == kReady) unready(t);
    leave_queue(t);
    // Unlock and wake without switching until cancellation is fully recorded.
    release_all_mutexes(t);
    t->state = kMoribund;
    t->waiting_on = 0;
    if (t->detached) active_remove(t->guest);
    store(t);
    unwind(t);
    wake_waiters(t->guest + kQueueJoin);
    recompute_priorities();
    reschedule(c);
}

void OSDetachThread(Cpu& c) {  // nobody will join it: a finished one leaves the active list now
    Thread* t = thread_at(c, c.r[3]);
    const bool was = t->detached;
    t->detached = true;
    rt::poke16(t->guest + kAttr, rt::peek16(t->guest + kAttr) | 1);
    if (t->state == kMoribund && !was) active_remove(t->guest);
    store(t);
    wake_all(c, t->guest + kQueueJoin);
}

void OSIsThreadTerminated(Cpu& c) {  // moribund, or finished and detached (0)
    const uint16_t state = rt::peek16(c.r[3] + kState);
    c.r[3] = state == kMoribund || state == 0;
}

// While the count is above 0 the running thread keeps the CPU whatever is
// readied; as on the OS, enabling again doesn't itself switch (the next
// interrupt's end, or the next call that would, does).
void OSDisableScheduler(Cpu& c) { c.r[3] = static_cast<uint32_t>(g_scheduler_off++); }
void OSEnableScheduler(Cpu& c) { c.r[3] = static_cast<uint32_t>(g_scheduler_off--); }

// With the scheduler off, SelectThread (800EB4EC) returns at once (Reschedule > 0, 800EB50C):
// a thread that sleeps or suspends itself runs on in that state until the scheduler, on again,
// next selects (RunQueueHint stays set), unless it is woken or resumed first.
constexpr unsigned kThreadQueueSize = 8;
void OSSleepThread(Cpu& c) { enqueue_self(c, cached_object_address(c.r[3], kThreadQueueSize), can_reschedule()); }
void OSWakeupThread(Cpu& c) { wake_all(c, cached_object_address(c.r[3], kThreadQueueSize)); }
void OSInitThreadQueue(Cpu& c) {
    const uint32_t queue = cached_object_address(c.r[3], kThreadQueueSize);
    rt::poke32(queue, 0);
    rt::poke32(queue + 4, 0);
    // A queue made again where an old one was (a stack object): its sleepers aren't this one's,
    // as OSInitMessageQueue already forgets its own.
    forget_waiters(queue);
}

// ---- mutexes: queue (+0), owner (+8), count (+0xC).
// Priority inheritance, as the OS's (__OSPromoteThread, __OSGetEffectivePriority): a thread
// that blocks on a mutex lends its priority to the owner, and on through whatever mutex the
// owner is itself waiting for, so a thread in between can't keep the owner (and with it the
// waiter) off the CPU; releasing a mutex takes the owner back to its own priority, or the
// best still lent to it through the mutexes it keeps.


void set_priority(Thread* t, int priority) {
    if (t->priority == priority) return;
    const bool queued = t->state == kReady && t->suspend == 0;
    if (queued) unready(t);
    t->priority = priority;
    if (queued) run_queue_add(t);
    store(t);
}
// Rebuild effective priorities from base priorities and current live waiters.
// Starting afresh also withdraws donations after cancellation/suspension, and
// propagates that withdrawal through a chain of mutex owners. No allocation.
Thread* mutex_owner(uint32_t mutex) {
    for (const Held& h : g_held_mutexes)
        if (h.mutex == mutex) return find_thread(rt::peek32(mutex + 8));
    return nullptr;
}
void recompute_priorities() {
    // Nearly always nothing is lent and nobody waits for a mutex somebody has: said by two short lists.
    if (!g_lent) {
        if (g_held_mutexes.empty()) return;
        bool wanted = false;
        for (const Sleeper& s : g_sleepers)
            for (const Held& h : g_held_mutexes) wanted = wanted || h.mutex == s.queue;
        if (!wanted) return;
    }
    for (const Listed& l : g_threads) l.thread->wanted_priority = l.thread->base;
    for (size_t pass = 0; pass < g_threads.size(); ++pass) {
        bool changed = false;
        for (const Listed& l : g_threads) {
            const Thread* const waiter = l.thread.get();
            if (waiter->state != kWaiting || waiter->suspend) continue;
            Thread* const owner = mutex_owner(waiter->waiting_on);
            if (owner && owner->wanted_priority > waiter->wanted_priority) {
                owner->wanted_priority = waiter->wanted_priority;
                changed = true;
            }
        }
        if (!changed) break;
    }
    g_lent = false;
    for (const Listed& l : g_threads) {
        set_priority(l.thread.get(), l.thread->wanted_priority);
        g_lent = g_lent || l.thread->priority != l.thread->base;
    }
}

constexpr unsigned kMutexSize = 0x18;
void OSInitMutex(Cpu& c) {
    const uint32_t m = cached_object_address(c.r[3], kMutexSize);
    std::memset(rt::guest_ptr(m), 0, kMutexSize);
    forget_waiters(m);
    // A mutex made again while a thread still held it is no longer that thread's: left on the list,
    // the thread's end (or cancel) released it again later, taking it from whoever held it by then.
    std::erase_if(g_held_mutexes, [m](const Held& h) { return h.mutex == m; });
}
void lock_mutex(Cpu& c, uint32_t m) {
    Thread* me = g_current;
    for (;;) {
        const uint32_t owner = rt::peek32(m + 8);
        if (owner == 0) {
            rt::poke32(m + 8, me->guest);
            rt::poke32(m + 0xC, 1);
            g_held_mutexes.push_back({m, me});
            return;
        }
        if (owner == me->guest) {
            rt::poke32(m + 0xC, rt::peek32(m + 0xC) + 1);
            return;
        }
        g_wait_for_thread = true;  // (its owner, another thread, ends it: the scheduler's state can't hold it back)
        sleep_on(c, m);
    }
}
void release_mutex(Thread* me, uint32_t m) {
    rt::poke32(m + 8, 0);
    rt::poke32(m + 0xC, 0);
    for (size_t i = g_held_mutexes.size(); i-- > 0;)  // (the last locked is nearly always the one unlocked)
        if (g_held_mutexes[i].mutex == m) {
            g_held_mutexes.erase(g_held_mutexes.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    if (me->priority != me->base) recompute_priorities();
}
// What an ending thread still holds, unlocked as the OS does, without a switch.
void release_all_mutexes(Thread* t) {
    for (;;) {
        const auto it = std::ranges::find(g_held_mutexes, t, &Held::owner);
        if (it == g_held_mutexes.end()) return;
        const uint32_t m = it->mutex;
        release_mutex(t, m);
        wake_waiters(m);
    }
}
void OSLockMutex(Cpu& c) { lock_mutex(c, cached_object_address(c.r[3], kMutexSize)); }
void OSUnlockMutex(Cpu& c) {
    const uint32_t m = cached_object_address(c.r[3], kMutexSize);
    Thread* me = g_current;
    if (rt::peek32(m + 8) != me->guest) return;  // as the OS: only the owner unlocks
    const uint32_t n = rt::peek32(m + 0xC) - 1;
    if (n) {
        rt::poke32(m + 0xC, n);
        return;
    }
    release_mutex(me, m);
    wake_all(c, m);
}

// ---- message queues: send queue (+0), receive queue (+8), msgArray (+0x10),
// msgCount (+0x14), firstIndex (+0x18), usedCount (+0x1C).
constexpr unsigned kMessageQueueSize = 0x20;
void OSInitMessageQueue(Cpu& c) {  // (mq, msgArray, msgCount)
    const uint32_t mq = cached_object_address(c.r[3], kMessageQueueSize);
    std::memset(rt::guest_ptr(mq), 0, kMessageQueueSize);
    rt::poke32(mq + 0x10, c.r[4]);
    rt::poke32(mq + 0x14, c.r[5]);
    forget_waiters(mq);
    forget_waiters(mq + 8);
}
void OSSendMessage(Cpu& c) {  // (mq, msg, flags) -> BOOL; flags & 1: block
    const uint32_t mq = cached_object_address(c.r[3], kMessageQueueSize), msg = c.r[4], flags = c.r[5];
    // (The queue's size read again after each sleep: one made again meanwhile, with another size,
    // was written through the old one, past its array, or divided by a size of 0.)
    uint32_t count = rt::peek32(mq + 0x14);
    while (count == 0 || rt::peek32(mq + 0x1C) >= count) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq);
        count = rt::peek32(mq + 0x14);
    }
    const uint32_t used = rt::peek32(mq + 0x1C);
    rt::write32(c, rt::peek32(mq + 0x10) + 4 * ((rt::peek32(mq + 0x18) + used) % count), msg);
    rt::poke32(mq + 0x1C, used + 1);
    c.r[3] = 1;
    wake_all(c, mq + 8);
}
void OSJamMessage(Cpu& c) {  // (mq, msg, flags): to the front
    const uint32_t mq = cached_object_address(c.r[3], kMessageQueueSize), msg = c.r[4], flags = c.r[5];
    // (The queue's size read again after each sleep: one made again meanwhile, with another size,
    // was written through the old one, past its array, or divided by a size of 0.)
    uint32_t count = rt::peek32(mq + 0x14);
    while (count == 0 || rt::peek32(mq + 0x1C) >= count) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq);
        count = rt::peek32(mq + 0x14);
    }
    const uint32_t first = (rt::peek32(mq + 0x18) + count - 1) % count;
    rt::poke32(mq + 0x18, first);
    rt::write32(c, rt::peek32(mq + 0x10) + 4 * first, msg);
    rt::poke32(mq + 0x1C, rt::peek32(mq + 0x1C) + 1);
    c.r[3] = 1;
    wake_all(c, mq + 8);
}
void OSReceiveMessage(Cpu& c) {  // (mq, msg*, flags) -> BOOL
    const uint32_t mq = cached_object_address(c.r[3], kMessageQueueSize), out = c.r[4], flags = c.r[5];
    while (rt::peek32(mq + 0x1C) == 0) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq + 8);
    }
    const uint32_t first = rt::peek32(mq + 0x18);
    if (out) rt::write32(c, out, rt::read32(c, rt::peek32(mq + 0x10) + 4 * first));
    rt::poke32(mq + 0x18, (first + 1) % rt::peek32(mq + 0x14));
    rt::poke32(mq + 0x1C, rt::peek32(mq + 0x1C) - 1);
    c.r[3] = 1;
    wake_all(c, mq);
}

// ---- alarms
void OSCreateAlarm(Cpu& c) {
    const uint32_t a = cached_object_address(c.r[3], kAlarmSize);
    g_alarms.erase(a);
    rt::poke32(a, 0);
    rt::poke32(a + 4, 0);
}
void OSSetAlarm(Cpu& c) {  // (alarm, ticks, handler)
    const uint64_t now = time_base(), delay = arg64(c, 5);
    const uint64_t fire = std::bit_cast<int64_t>(delay) < 0
                              ? now - std::min(now, uint64_t{0} - delay)
                              : add_alarm_ticks(now, delay);
    arm(c.r[3], fire, 0, c.r[7]);
}
void OSSetPeriodicAlarm(Cpu& c) {  // (alarm, start, period, handler)
    const uint64_t start = arg64(c, 5), period = arg64(c, 7), now = time_base();
    if (std::bit_cast<int64_t>(period) <= 0) rt::fatal(&c, "OSSetPeriodicAlarm requires a positive period");
    // As the OS's InsertAlarm: a start before now moves on to its first period after now.
    const uint64_t fire = std::bit_cast<int64_t>(start) >= static_cast<int64_t>(now)
                              ? start
                              : next_periodic_fire(start, now, period);
    const uint32_t a = arm(c.r[3], fire, period, c.r[9]);
    rt::poke32(a + 0x20, static_cast<uint32_t>(start >> 32));
    rt::poke32(a + 0x24, static_cast<uint32_t>(start));
}
void OSCancelAlarm(Cpu& c) {
    const uint32_t a = cached_object_address(c.r[3], kAlarmSize);
    g_alarms.erase(a);
    rt::poke32(a, 0);
}

const build::Native kReplacements[] = {
    // OSThread.c
    {"OSInitThreadQueue", OSInitThreadQueue},
    {"OSGetCurrentThread", OSGetCurrentThread},
    {"OSIsThreadTerminated", OSIsThreadTerminated},
    {"OSDisableScheduler", OSDisableScheduler},
    {"OSEnableScheduler", OSEnableScheduler},
    {"OSYieldThread", OSYieldThread},
    {"OSCreateThread", OSCreateThread},
    {"OSExitThread", OSExitThread},
    {"OSCancelThread", OSCancelThread},
    {"OSDetachThread", OSDetachThread},
    {"OSResumeThread", OSResumeThread},
    {"OSSuspendThread", OSSuspendThread},
    {"OSSleepThread", OSSleepThread},
    {"OSWakeupThread", OSWakeupThread},
    // OSMutex.c
    {"OSInitMutex", OSInitMutex},
    {"OSLockMutex", OSLockMutex},
    {"OSUnlockMutex", OSUnlockMutex},
    // OSMessage.c
    {"OSInitMessageQueue", OSInitMessageQueue},
    {"OSSendMessage", OSSendMessage},
    {"OSReceiveMessage", OSReceiveMessage},
    {"OSJamMessage", OSJamMessage},
    // OSAlarm.c
    {"OSCreateAlarm", OSCreateAlarm},
    {"OSSetAlarm", OSSetAlarm},
    {"OSSetPeriodicAlarm", OSSetPeriodicAlarm},
    {"OSCancelAlarm", OSCancelAlarm},
};

}  // namespace

std::span<const rt::Provided> thread_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

void init_threads(Cpu& main_cpu) {
    auto th = std::make_unique<Thread>();
    th->guest = default_thread();
    th->cpu = &main_cpu;
    th->priority = 16;
    th->state = kRunning;
    th->detached = true;
    th->fiber = fiber_of_this_thread();
    if (!th->fiber) rt::fatal(&main_cpu, "the system refuses the game's thread its stacks");
    g_sleepers.reserve(64);
    g_held_mutexes.reserve(64);
    g_current = th.get();
    // As __OSThreadInit leaves the default thread.
    const uint32_t t = default_thread();
    std::memset(rt::guest_ptr(t + kState), 0, 0x318 - kState);
    rt::poke16(t + kAttr, 1);
    rt::poke32(t + kBase, 16);
    rt::poke32(t + kVal, 0xFFFFFFFFu);
    rt::poke32(t + kStackBase, build::at("_stack_addr"));
    rt::poke32(t + kStackEnd, build::at("_stack_end"));
    rt::poke32(build::at("_stack_end"), 0xDEADBABEu);
    rt::poke32(kDefaultThreadPtr, t);  // the FPU's owner
    rt::poke32(kCurrentThread, t);
    rt::poke32(kCurrentContext, t);
    rt::poke32(kCurrentContextPhysical, t & 0x3FFFFFFFu);
    rt::poke32(kActiveHead, 0);
    rt::poke32(kActiveTail, 0);
    active_add(t);
    store(list_thread(std::move(th)));
    add_timer_source(poll_alarms, alarm_deadline, true);  // (a thread sleeping until then)
}

void log_threads() {
    account(g_current);
    for (const auto& [address, t] : g_threads) {
        std::string stack;
        uint32_t sp = t->cpu->r[1];
        for (int depth = 0; depth < 12 && sp >= 0x80000000u && sp < 0x81800000u - 8; ++depth) {
            const uint32_t next = rt::peek32(sp), lr = rt::peek32(sp + 4);
            if (depth) {  // (the innermost frame's own LR slot isn't written yet)
                char one[16];
                std::snprintf(one, sizeof one, " %08X", lr);
                stack += one;
            }
            if (next <= sp) break;
            sp = next;
        }
        rt::log("thread %08X%s: state %u, priority %d (own %d), suspended %d, sleeps on %08X, entry %08X, ran %.0f ms, lr %08X; stack:%s",
                address, t.get() == g_current ? " (running)" : "", t->state, t->priority, t->base, t->suspend, t->waiting_on, t->entry,
                double(t->ran_ns) / 1e6, t->cpu->lr, stack.c_str());
    }
}

void wake_all(Cpu& c, uint32_t queue) {
    wake_waiters(queue);
    reschedule(c);
}

void wait_on(Cpu& c, uint32_t queue) { sleep_on(c, queue); }

void run_on_host_thread(void (*fn)(void*), void* arg) {
    struct Start {
        void (*fn)(void*);
        void* arg;
    };
    auto* s = new Start{fn, arg};
#if defined(_WIN32)
    // (Refused, for want of memory say: asked again for up to five seconds, as rt::needed_thread.)
    HANDLE h = nullptr;
    for (int tries = 0; !h && tries <= 100; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        h = CreateThread(nullptr, kHostStack, [](LPVOID p) -> DWORD {
            std::unique_ptr<Start> st(static_cast<Start*>(p));
            set_this_thread_priority(Priority::high);  // the game's threads pace its frames
            rt::set_thread_role("the game's thread");
            rt::prepare_crash_stack();                 // lifted calls nest deep: an overflow is reported too
            st->fn(st->arg);
            return 0;
        }, s, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    }
    if (!h) rt::fatal(nullptr, "cannot start a host thread (error %lu): close other programs and try again", GetLastError());
    CloseHandle(h);
#else
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, kHostStack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    int refused = EAGAIN;
    for (int tries = 0; refused == EAGAIN && tries <= 100; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        refused = pthread_create(&id, &a, [](void* p) -> void* {
            std::unique_ptr<Start> st(static_cast<Start*>(p));
            set_this_thread_priority(Priority::high);  // the game's threads pace its frames
            rt::set_thread_role("the game's thread");
            if (keep_on_fast_cores()) {
                static std::atomic<bool> said{false};
                if (!said.exchange(true)) rt::log("threads: the game's run on this phone's faster cores");
            }
            rt::prepare_crash_stack();                 // lifted calls nest deep: an overflow is reported too
            st->fn(st->arg);
            return nullptr;
        }, s);
    }
    if (refused) rt::fatal(nullptr, "cannot start a host thread (%s): close other programs and try again", std::strerror(refused));
    pthread_attr_destroy(&a);
#endif
}

void preempt(Cpu& c) {
    if (!g_current) return;
    end_if_cancelled(g_current);  // (the interrupts' work is over here)
    if (g_scheduler_off > 0) return;
    if (g_current->state != kRunning) {  // it slept or suspended itself while the scheduler was off
        block(c);
        return;
    }
    Thread* best = best_ready();
    if (best && best->priority < g_current->priority) {
        make_ready(g_current);
        switch_to(best);
    }
    (void)c;
}

void finish_thread(Cpu& c, uint32_t value) {
    Thread* me = g_current;
    if (!me->detached) rt::poke32(me->guest + kVal, value);
    // Wake without switching: a thread switched away from here would be put
    // back as ready, and a joiner would find it not yet finished.
    release_all_mutexes(me);
    unready(me);  // (asleep or readied while the scheduler was off)
    leave_queue(me);
    me->waiting_on = 0;
    me->state = kMoribund;
    if (me->detached) active_remove(me->guest);
    store(me);
    wake_waiters(me->guest + kQueueJoin);
    block(c, true);  // the guest CPU belongs to another thread now; this stack is let go of there
}

}  // namespace mkdd
