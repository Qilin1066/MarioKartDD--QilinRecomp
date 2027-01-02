// The thread model (mkdd/src/threads.cpp, os.cpp) without the game.
//
// The real scheduler and interrupt layer run "guest" functions written here
// in C++, entered through a function table as lifted code would be. Each test
// is a small program in the OS's API, and the order of events it records is
// checked against what the GameCube's OS does: priorities and preemption,
// blocking on message queues and mutexes, suspend counts, exit values and
// detaching, the scheduler switched off, alarms, the interrupt mask, SRAM.
// (This SDK has no OSJoinThread, conditions or OSSleepTicks in the game: the
// tests wait as its code does, on a thread queue.)
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "builds.hpp"
#include "audio.hpp"
#include "boot.hpp"
#include "guest_text.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/thread.hpp"

namespace rt = qilin::rt;
using rt::Cpu;

namespace mkdd {
void dsp_interrupt_enables(uint32_t) {}  // no DSP here
unsigned ai_mask_updates = 0;
bool ai_enabled = false;
void ai_interrupt_enable(bool enabled) { ++ai_mask_updates; ai_enabled = enabled; }
}  // namespace mkdd

namespace {

// The OS functions, at their addresses in the supported build (threads.cpp).
constexpr uint32_t kCreateThread = 0x800EB780u, kResumeThread = 0x800EBCA8u, kSuspendThread = 0x800EBF30u,
                   kCancelThread = 0x800EBA4Cu, kYieldThread = 0x800EB744u, kExitThread = 0x800EB968u,
                   kDetachThread = 0x800EBC08u, kIsThreadTerminated = 0x800EB184u, kSleepThread = 0x800EC0A0u,
                   kWakeupThread = 0x800EC18Cu, kInitThreadQueue = 0x800EB168u,
                   kDisableScheduler = 0x800EB1B8u, kEnableScheduler = 0x800EB1F8u,
                   kGetCurrentThread = 0x800EB178u, kInitMutex = 0x800E9680u, kLockMutex = 0x800E96B8u,
                   kUnlockMutex = 0x800E9794u, kInitMessageQueue = 0x800E9000u, kSendMessage = 0x800E9060u,
                   kReceiveMessage = 0x800E9128u, kJamMessage = 0x800E9204u, kCreateAlarm = 0x800E641Cu,
                   kSetAlarm = 0x800E667Cu, kGetTime = 0x800EC33Cu, kTicksToCalendarTime = 0x800EC5B4u,
                   kResetSystem = 0x800E9D64u, kSetInterruptHandler = 0x800E87C8u, kMaskInterrupts = 0x800E8B44u,
                   kUnmaskInterrupts = 0x800E8BCCu, kDisableInterrupts = 0x800E877Cu, kRestoreInterrupts = 0x800E87A4u,
                   kGetSoundMode = 0x800EAAF8u, kSetSoundMode = 0x800EAB78u, kLockSram = 0x800EA6ACu, kUnlockSram = 0x800EAAA0u,
                   kOSInit = 0x800E5B8Cu, kEXIInit = 0x800C4B00u, kSIInit = 0x800EEFF4u, kDVDInit = 0x800ABE14u,
                   kInitAudioSystem = 0x800E6DD0u, kRegisterResetFunction = 0x800E9C28u;
constexpr uint32_t kSetPeriodicAlarm = 0x800E66E4u, kCancelAlarm = 0x800E6760u;
constexpr uint32_t kLCStoreBlocks = 0x800E730Cu, kLCStoreData = 0x800E7330u;
constexpr uint32_t kLockSramEx = 0x800EA708u, kUnlockSramEx = 0x800EAAC4u, kGetGbsMode = 0x800EAE60u, kSetGbsMode = 0x800EAED0u;

// Guest memory the tests use (MEM1, clear of the addresses the OS fixes).
constexpr uint32_t kThreadC = 0x80100800u, kStackC = 0x80128000u;
constexpr uint32_t kThreadA = 0x80100000u, kThreadB = 0x80100400u, kStackA = 0x80110000u, kStackB = 0x80120000u,
                   kStackSize = 0x8000u, kMutex = 0x80130000u, kQueue = 0x80130200u,
                   kQueueArray = 0x80130300u, kAlarm = 0x80130400u, kOut = 0x80130500u, kCalendar = 0x80130600u,
                   kSleepQueue = 0x80130700u, kResetInfo = 0x80130800u, kBi2 = 0x80140000u;

std::vector<std::string> g_log;
int g_failures = 0;

void note(const std::string& s) {
    g_log.push_back(s);
    if (std::getenv("THREADS_TEST_VERBOSE")) std::printf("  .. %s\n", s.c_str());
}

uint32_t os(Cpu& c, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t d = 0, uint32_t e = 0, uint32_t f = 0,
            uint32_t g = 0, uint32_t h = 0) {
    c.r[3] = a, c.r[4] = b, c.r[5] = d, c.r[6] = e, c.r[7] = f, c.r[8] = g, c.r[9] = h;
    rt::call(c, fn);
    return c.r[3];
}
void create(Cpu& c, uint32_t thread, uint32_t entry, uint32_t param, uint32_t stack, int priority, bool detached = false) {
    if (!os(c, kCreateThread, thread, entry, param, stack, kStackSize, static_cast<uint32_t>(priority), detached))
        rt::fatal(&c, "OSCreateThread failed");
}

// Wait for a thread to end, as OSJoinThread would: asleep on its join queue
// (+0x2E8), which its exit wakes; then its exit value (+0x2D8).
uint32_t join(Cpu& c, uint32_t thread) {
    while (!os(c, kIsThreadTerminated, thread)) os(c, kSleepThread, thread + 0x2E8);
    return rt::peek32(thread + 0x2D8);
}

void expect(const char* test, const std::vector<std::string>& want) {
    if (g_log == want) {
        std::printf("ok   %s\n", test);
    } else {
        ++g_failures;
        std::printf("FAIL %s\n  want:", test);
        for (const auto& s : want) std::printf(" %s", s.c_str());
        std::printf("\n  got: ");
        for (const auto& s : g_log) std::printf(" %s", s.c_str());
        std::printf("\n");
    }
    g_log.clear();
}

// ---- the guest functions, at made-up addresses in the function table.
constexpr uint32_t kFnHigh = 0x80004000u, kFnLowSender = 0x80004010u, kFnMutexTaker = 0x80004020u,
                   kFnCounter = 0x80004030u, kFnExiter = 0x80004040u, kFnAlarm = 0x80004050u,
                   kFnSelf = 0x80004060u, kFnHolder = 0x80004070u, kFnWanter = 0x80004080u, kFnMiddle = 0x80004090u,
                   kFnCancelled = 0x800040A0u, kFnWake = 0x800040B0u, kFnInterrupt = 0x800040C0u, kFnChain = 0x800040D0u,
                   kFnChainWaiter = 0x800040E0u, kFnNothing = 0x800040F0u, kFnResumeA = 0x80004100u,
                   kFnLoopingHandler = 0x80004110u, kFnReset = 0x80004120u, kFnRanInReset = 0x80004130u;
constexpr uint32_t kFnPeriodic = 0x80004140u, kFnWakeQuietly = 0x80004150u, kFnWhichAlarm = 0x80004160u;
constexpr uint32_t kFnCancelInterrupted = 0x800041A0u, kFnCancelledByAlarm = 0x800041B0u, kFnRemakesMutex = 0x800041C0u;
constexpr uint32_t kFnCancelSelf = 0x80004170u, kFnResumeCaller = 0x80004180u, kFnAlarmSends = 0x80004190u;

// A lifted loop as qilin lift emits it: each time round its back edge tests
// the poll flag and, when it's set, calls the poll hook (a safe point).
void lifted_loop(Cpu& c, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end)
        if (rt::poll_due()) c.hooks->poll(c);
}
// The same loop until the log holds `awaited` (a thread an alarm readied has run at a safe point).
// A fixed 100 ms window failed when this thread or the poll clock got no core for that long (a
// computer busy with builds); 30 s only bounds a hang. The order of the notes is still checked.
void lifted_loop_until(Cpu& c, const std::string& awaited) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto seen = [&] { return std::find(g_log.begin(), g_log.end(), awaited) != g_log.end(); };
    while (!seen() && std::chrono::steady_clock::now() < end)
        if (rt::poll_due()) c.hooks->poll(c);
}

void fn_high(Cpu& c) {  // runs as soon as it's resumed, and returns a value
    note("high " + std::to_string(c.r[3]));
    c.r[3] = 42;
}
void fn_low_sender(Cpu& c) {  // runs only when main blocks; main preempts it on the send
    note("low");
    os(c, kSendMessage, kQueue, 7, 1);
    note("low-done");
    c.r[3] = 0;
}
void fn_mutex_taker(Cpu& c) {  // blocks on main's mutex
    note("taker");
    os(c, kLockMutex, kMutex);
    note("taker-has-mutex");
    os(c, kUnlockMutex, kMutex);
    note("taker-done");
    c.r[3] = 0;
}
void fn_counter(Cpu& c) {  // counts each time it runs, yielding between
    for (int i = 0; i < 3; ++i) {
        note("count " + std::to_string(i));
        os(c, kYieldThread);
    }
    c.r[3] = 0;
}
void fn_exiter(Cpu& c) {  // OSExitThread from deep inside, with a mutex held
    os(c, kLockMutex, kMutex);
    note("exiter");
    os(c, kExitThread, 99);
    note("not reached");
}
void fn_alarm(Cpu& c) {  // an alarm handler: (alarm, context)
    note("alarm");
    (void)c;
}
void fn_self(Cpu& c) {  // suspends itself; main resumes it
    note("self-suspend");
    os(c, kSuspendThread, os(c, kGetCurrentThread));
    note("self-resumed");
    c.r[3] = 0;
}

// Priority inversion: a low thread holds a mutex a high one wants, and a middle one is ready.
void fn_holder(Cpu& c) {  // low
    os(c, kLockMutex, kMutex);
    note("low-locks");
    os(c, kResumeThread, kThreadB);  // the high one: runs at once, and blocks on the mutex
    note("low-goes-on");
    os(c, kResumeThread, kThreadC);  // the middle one: must not run before the mutex is free
    note("low-unlocks");
    os(c, kUnlockMutex, kMutex);
    note("low-done");
    c.r[3] = 0;
}
void fn_wanter(Cpu& c) {  // high
    note("high-wants");
    os(c, kLockMutex, kMutex);
    note("high-has-mutex");
    os(c, kUnlockMutex, kMutex);
    c.r[3] = 0;
}
void fn_middle(Cpu& c) {
    note("middle");
    c.r[3] = 0;
}

void fn_cancelled(Cpu& c) {
    os(c, kLockMutex, kMutex);
    note("cancel-owner");
    os(c, kSuspendThread, os(c, kGetCurrentThread));
    note("FAIL cancelled thread resumed");
}
void fn_wake(Cpu& c) {  // an alarm handler that wakes the sleep queue's threads
    note("alarm-wakes");
    os(c, kWakeupThread, kSleepQueue);
}
int g_periodic = 0;
void fn_periodic(Cpu& c) {  // a periodic alarm's handler: counts, and wakes the sleepers at the third
    if (++g_periodic == 3) os(c, kWakeupThread, kSleepQueue);
}
void fn_wake_quietly(Cpu& c) { os(c, kWakeupThread, kSleepQueue); }
void fn_interrupt(Cpu& c) {  // an interrupt handler: (interrupt, context)
    note("interrupt " + std::to_string(c.r[3]) + (mkdd::interrupts_enabled() ? " on" : " off"));
}
void fn_which_alarm(Cpu& c) {  // an alarm handler that says which alarm fired
    note(c.r[3] == kAlarm ? "alarm A" : c.r[3] == (kAlarm | 0x40000000u) ? "uncached alarm A" : "alarm B");
}
void fn_nothing(Cpu&) {}
void fn_resume_a(Cpu& c) {  // an alarm handler that readies thread A
    os(c, kResumeThread, kThreadA);
}
void fn_looping_handler(Cpu& c) {  // one that readies A, then loops: nothing may switch inside it
    os(c, kResumeThread, kThreadA);
    lifted_loop(c, 10);
    note("handler-done");
}
// A reset function (OSRegisterResetFunction): on its first call it readies a
// thread above main's and loops; none may run while the reset functions do.
unsigned g_ready_reset_calls = 0, g_final_reset_calls = 0;
void fn_reset(Cpu& c) {
    if (!c.r[3]) {
        ++g_ready_reset_calls;
        create(c, kThreadA, kFnRanInReset, 0, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        lifted_loop(c, 5);
    } else ++g_final_reset_calls;
    c.r[3] = 1;
}
void fn_ran_in_reset(Cpu&) {
    std::printf("FAIL a thread ran while the reset functions did\n");
    std::fflush(nullptr);
}

void fn_chain(Cpu& c) {
    os(c, kLockMutex, kMutex + 0x40);
    os(c, kLockMutex, kMutex);
    note("chain-runs");
    os(c, kUnlockMutex, kMutex);
    os(c, kUnlockMutex, kMutex + 0x40);
}
void fn_chain_waiter(Cpu& c) { os(c, kLockMutex, kMutex + 0x40); os(c, kUnlockMutex, kMutex + 0x40); }

void fn_cancel_self(Cpu& c) {
    note("self-cancel");
    os(c, kCancelThread, os(c, kGetCurrentThread));
    note("cancel returned");
}

void fn_resume_caller(Cpu& c) {
    note("resumer");
    os(c, kResumeThread, c.r[3]);
}
void fn_alarm_sends(Cpu& c) {  // an alarm handler that sends main its message
    note("alarm-sends");
    os(c, kSendMessage, kQueue, 7, 0);
}

void fn_cancel_interrupted(Cpu& c) {  // an alarm handler that cancels the thread it interrupted
    note("alarm-cancels");
    os(c, kCancelThread, kThreadA);
    note("handler-done");
}
void fn_cancelled_by_alarm(Cpu& c) {  // loops until an alarm's handler cancels it
    note("looping");
    os(c, kCreateAlarm, kAlarm + 0x40);
    c.r[3] = kAlarm + 0x40, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(mkdd::kTimerHz / 500), c.r[7] = kFnCancelInterrupted;
    rt::call(c, kSetAlarm);
    lifted_loop(c, 5000);
    note("FAIL a thread cancelled by an interrupt ran on");
}
void fn_remakes_mutex(Cpu& c) {  // holds the mutex as it is made again, then ends once main has it
    os(c, kLockMutex, kMutex);
    os(c, kInitMutex, kMutex);
    os(c, kSuspendThread, os(c, kGetCurrentThread));
}

// What qilin lift generates for a replaced function: a stub in the function
// table that hands the call to the runtime's registry.
template <uint32_t A>
void replaced(Cpu& c) {
    c.hooks->replaced(c, A);
}
#define STUB(a) {a, replaced<a>}

// --crash: what a guest thread's fault says, off the program's own stack (each kind a ctest).
constexpr uint32_t kFnCrash = 0x800041F0u;
const char* g_crash = "";
volatile bool g_dig = true;  // (never false: the compiler mustn't know)
unsigned dig(volatile unsigned char* above) {  // NOLINT(misc-no-recursion)
    volatile unsigned char room[1500];
    room[0] = static_cast<unsigned char>(above ? above[0] + 1 : 0);
    return g_dig ? dig(room) + room[0] : 0;
}
void fn_crash(Cpu&) {
    if (std::strcmp(g_crash, "fault") == 0) {
        volatile uintptr_t nowhere = 8;
        *reinterpret_cast<volatile int*>(nowhere) = 1;
    }
    if (std::strcmp(g_crash, "overflow") == 0) std::printf("%u\n", dig(nullptr));
    throw std::runtime_error("the guest thread's own words");
}
const rt::FunctionEntry kFunctions[] = {  // sorted by address
    {kFnHigh, fn_high},
    {kFnCrash, fn_crash},
    {kFnLowSender, fn_low_sender},
    {kFnMutexTaker, fn_mutex_taker},
    {kFnCounter, fn_counter},
    {kFnExiter, fn_exiter},
    {kFnAlarm, fn_alarm},
    {kFnSelf, fn_self},
    {kFnHolder, fn_holder},
    {kFnWanter, fn_wanter},
    {kFnMiddle, fn_middle},
    {kFnCancelled, fn_cancelled},
    {kFnWake, fn_wake},
    {kFnInterrupt, fn_interrupt},
    {kFnChain, fn_chain},
    {kFnChainWaiter, fn_chain_waiter},
    {kFnNothing, fn_nothing},
    {kFnResumeA, fn_resume_a},
    {kFnLoopingHandler, fn_looping_handler},
    {kFnReset, fn_reset},
    {kFnRanInReset, fn_ran_in_reset},
    {kFnPeriodic, fn_periodic},
    {kFnWakeQuietly, fn_wake_quietly},
    {kFnWhichAlarm, fn_which_alarm},
    {kFnCancelSelf, fn_cancel_self},
    {kFnResumeCaller, fn_resume_caller},
    {kFnAlarmSends, fn_alarm_sends},
    {kFnCancelInterrupted, fn_cancel_interrupted},
    {kFnCancelledByAlarm, fn_cancelled_by_alarm},
    {kFnRemakesMutex, fn_remakes_mutex},
    {kDVDInit, fn_nothing},  // OSInit calls these four: other libraries', or lifted
    {kInitAudioSystem, fn_nothing},
    {kEXIInit, fn_nothing},
    STUB(kOSInit),
    STUB(kCreateAlarm),
    STUB(kSetAlarm),
    STUB(kSetPeriodicAlarm),
    STUB(kCancelAlarm),
    STUB(kLCStoreBlocks),
    STUB(kLCStoreData),
    STUB(kDisableInterrupts),
    STUB(kRestoreInterrupts),
    STUB(kSetInterruptHandler),
    STUB(kMaskInterrupts),
    STUB(kUnmaskInterrupts),
    STUB(kInitMessageQueue),
    STUB(kSendMessage),
    STUB(kReceiveMessage),
    STUB(kJamMessage),
    STUB(kInitMutex),
    STUB(kLockMutex),
    STUB(kUnlockMutex),
    STUB(kResetSystem),
    STUB(kRegisterResetFunction),
    STUB(kLockSram),
    STUB(kUnlockSram),
    STUB(kLockSramEx),
    STUB(kUnlockSramEx),
    STUB(kGetGbsMode),
    STUB(kSetGbsMode),
    STUB(kGetSoundMode),
    STUB(kSetSoundMode),
    STUB(kGetCurrentThread),
    STUB(kIsThreadTerminated),
    STUB(kDisableScheduler),
    STUB(kEnableScheduler),
    STUB(kYieldThread),
    STUB(kCreateThread),
    STUB(kExitThread),
    STUB(kCancelThread),
    STUB(kDetachThread),
    STUB(kResumeThread),
    STUB(kSuspendThread),
    STUB(kSleepThread),
    STUB(kWakeupThread),
    STUB(kInitThreadQueue),
    STUB(kGetTime),
    STUB(kTicksToCalendarTime),
    {kSIInit, fn_nothing},
};
#undef STUB

// ---- the tests, run in order by the main thread (priority 16).
void test_preemption(Cpu& c) {
    create(c, kThreadA, kFnHigh, 1, kStackA, 8);
    note("created");
    os(c, kResumeThread, kThreadA);  // outranks main: runs before this returns
    note("back");
    note("joined " + std::to_string(join(c, kThreadA)));
    expect("a higher priority thread runs as soon as it is resumed", {"created", "high 1", "back", "joined 42"});
}

void test_message_queue(Cpu& c) {
    os(c, kInitMessageQueue, kQueue, kQueueArray, 2);
    create(c, kThreadA, kFnLowSender, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);  // lower priority: main goes on
    note("main");
    os(c, kReceiveMessage, kQueue, kOut, 1);  // blocks: the sender runs; its send readies main, which preempts it
    note("got " + std::to_string(rt::peek32(kOut)));
    join(c, kThreadA);
    note("joined");
    expect("a blocking receive runs a lower thread, and the send preempts it", {"main", "low", "got 7", "low-done", "joined"});

    // FIFO order, a full queue refuses a non-blocking send, a jam goes first.
    os(c, kInitMessageQueue, kQueue, kQueueArray, 2);
    note(std::to_string(os(c, kSendMessage, kQueue, 1, 0)));
    note(std::to_string(os(c, kSendMessage, kQueue, 2, 0)));
    note(std::to_string(os(c, kSendMessage, kQueue, 3, 0)));  // full
    os(c, kReceiveMessage, kQueue, kOut, 0);
    note("r" + std::to_string(rt::peek32(kOut)));
    note(std::to_string(os(c, kJamMessage, kQueue, 9, 0)));
    for (int i = 0; i < 2; ++i) {
        os(c, kReceiveMessage, kQueue, kOut, 0);
        note("r" + std::to_string(rt::peek32(kOut)));
    }
    note(std::to_string(os(c, kReceiveMessage, kQueue, kOut, 0)));  // empty
    expect("message queues keep order, refuse when full, jam to the front",
           {"1", "1", "0", "r1", "1", "r9", "r2", "0"});
}

void test_message_queue_aliases(Cpu& c) {
    constexpr uint32_t uncached = 0x40000000u;
    const uint32_t queue = kQueue | uncached, storage = kQueueArray | uncached, out = kOut | uncached;

    os(c, kInitMessageQueue, queue, storage, 2);
    note(rt::peek32(kQueue + 0x10) == storage ? "uncached storage" : "wrong storage pointer");
    note(std::to_string(os(c, kSendMessage, kQueue, 1)));
    note(std::to_string(os(c, kJamMessage, queue, 9)));
    os(c, kReceiveMessage, kQueue, out);
    note(std::to_string(rt::peek32(kOut)));
    os(c, kReceiveMessage, queue, kOut);
    note(std::to_string(rt::peek32(kOut)));
    expect("message queues accept uncached descriptors, storage and outputs",
           {"uncached storage", "1", "1", "9", "1"});

    create(c, kThreadA, kFnLowSender, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    note("main");
    os(c, kReceiveMessage, queue, out, 1);  // the sender uses the same queue through its cached view
    note("got " + std::to_string(rt::peek32(kOut)));
    join(c, kThreadA);
    note("joined");
    expect("cached and uncached message calls wake the same blocked receiver",
           {"main", "low", "got 7", "low-done", "joined"});
}

void test_thread_queue_aliases(Cpu& c) {
    const uint32_t alias = kSleepQueue | 0x40000000u;
    rt::poke32(kSleepQueue, 0xFFFFFFFFu);
    rt::poke32(kSleepQueue + 4, 0xFFFFFFFFu);
    os(c, kInitThreadQueue, alias);
    note(rt::peek32(kSleepQueue) == 0 && rt::peek32(kSleepQueue + 4) == 0 ? "initialized" : "not initialized");
    create(c, kThreadA, kFnWake, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    os(c, kSleepThread, alias);
    join(c, kThreadA);
    note("resumed");
    expect("an uncached thread queue can initialize and sleep, then wake via its cached view",
           {"initialized", "alarm-wakes", "resumed"});

    mkdd::post_interrupt([](Cpu& cc) {
        os(cc, kWakeupThread, alias);
        note("uncached wake");
    });
    os(c, kSleepThread, kSleepQueue);
    note("resumed");
    expect("an uncached interrupt wake also finds a cached thread queue", {"uncached wake", "resumed"});
}

void test_mutex(Cpu& c) {
    os(c, kInitMutex, kMutex);
    os(c, kLockMutex, kMutex);
    os(c, kLockMutex, kMutex);  // recursive
    create(c, kThreadA, kFnMutexTaker, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // runs, blocks on the mutex, main goes on
    os(c, kUnlockMutex, kMutex);     // still held once: nothing happens
    note("main-holds count=" + std::to_string(rt::peek32(kMutex + 0xC)));
    os(c, kUnlockMutex, kMutex);  // free: the taker outranks main and runs to the end
    note("main-done owner=" + std::to_string(rt::peek32(kMutex + 8)));
    join(c, kThreadA);
    expect("a mutex blocks its taker until the owner's last unlock, recursion included",
           {"taker", "main-holds count=1", "taker-has-mutex", "taker-done", "main-done owner=0"});
}

void test_mutex_aliases(Cpu& c) {
    const uint32_t alias = kMutex | 0x40000000u, owner = os(c, kGetCurrentThread);
    os(c, kInitMutex, alias);
    os(c, kLockMutex, alias);
    os(c, kLockMutex, kMutex);
    create(c, kThreadA, kFnMutexTaker, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note(rt::peek32(owner + 0x2D0) == 8 ? "priority lent" : "missing priority donation");
    os(c, kUnlockMutex, kMutex);
    note(rt::peek32(kMutex + 0xC) == 1 ? "still locked" : "wrong recursion count");
    os(c, kUnlockMutex, alias);
    join(c, kThreadA);
    note(rt::peek32(owner + 0x2D0) == 16 && rt::peek32(kMutex + 8) == 0 ? "released" : "still owned");
    expect("the same mutex shares recursion, waiters and priority donation through both memory views",
           {"taker", "priority lent", "still locked", "taker-has-mutex", "taker-done", "released"});
}

void test_priority_inheritance(Cpu& c) {
    os(c, kInitMutex, kMutex);
    create(c, kThreadA, kFnHolder, 0, kStackA, 20);
    create(c, kThreadB, kFnWanter, 0, kStackB, 8);
    create(c, kThreadC, kFnMiddle, 0, kStackC, 12);
    os(c, kResumeThread, kThreadA);  // below main: runs when main waits for it
    join(c, kThreadA);
    join(c, kThreadB);
    join(c, kThreadC);
    expect("a mutex's waiter lends its priority to the owner: no thread in between runs first",
           {"low-locks", "high-wants", "low-goes-on", "low-unlocks", "high-has-mutex", "middle", "low-done"});
}

void test_yield_and_suspend(Cpu& c) {
    // Yielding passes to threads of the same priority in turn, never to lower ones.
    create(c, kThreadA, kFnCounter, 0, kStackA, 16);
    create(c, kThreadB, kFnHigh, 2, kStackB, 30);
    os(c, kResumeThread, kThreadA);
    os(c, kResumeThread, kThreadB);
    for (int i = 0; i < 2; ++i) {
        note("main " + std::to_string(i));
        os(c, kYieldThread);
    }
    join(c, kThreadA);  // blocks: the counter finishes, then the low one runs
    join(c, kThreadB);
    expect("yield takes turns within a priority", {"main 0", "count 0", "main 1", "count 1", "count 2", "high 2"});

    // Suspend counts: a created thread starts at 1; two suspends need two more resumes.
    create(c, kThreadA, kFnHigh, 3, kStackA, 8);
    note(std::to_string(os(c, kSuspendThread, kThreadA)));
    note(std::to_string(os(c, kResumeThread, kThreadA)));
    note(std::to_string(os(c, kResumeThread, kThreadA)));  // 1 -> 0: runs before the call returns
    join(c, kThreadA);
    // A thread suspending itself runs again only once resumed.
    create(c, kThreadA, kFnSelf, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note("main");
    os(c, kResumeThread, kThreadA);
    join(c, kThreadA);
    expect("suspend counts", {"1", "2", "high 3", "1", "self-suspend", "main", "self-resumed"});
}

void test_exit(Cpu& c) {
    os(c, kInitMutex, kMutex);
    create(c, kThreadA, kFnExiter, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note("owner " + std::to_string(rt::peek32(kMutex + 8)));  // released by the exit
    note("state " + std::to_string(rt::peek16(kThreadA + 0x2C8)) + " value " + std::to_string(join(c, kThreadA)));
    // The list of active threads (0x800000DC, linked at +0x2FC): a finished
    // thread stays on it until it's detached, and then reads as state 0.
    const auto active = [] {
        std::string out;
        for (uint32_t t = rt::peek32(0x800000DCu); t; t = rt::peek32(t + 0x2FC)) out += t == kThreadA ? "A" : t == kThreadB ? "B" : t == kThreadC ? "C" : "m";
        return out;
    };
    note(active());  // main, then the earlier tests' finished threads in the order they were last created
    os(c, kDetachThread, kThreadA);
    note(active() + " state " + std::to_string(rt::peek16(kThreadA + 0x2C8)));
    create(c, kThreadA, kFnHigh, 4, kStackA, 8, true);  // detached from the start: gone as it ends
    create(c, kThreadB, kFnHigh, 5, kStackB, 20);
    note(active());
    os(c, kResumeThread, kThreadA);
    note(active() + " terminated " + std::to_string(os(c, kIsThreadTerminated, kThreadA)) + std::to_string(os(c, kIsThreadTerminated, kThreadB)));
    os(c, kCancelThread, kThreadB);
    os(c, kDetachThread, kThreadB);
    expect("OSExitThread ends a thread with its value and releases its mutexes; detaching takes it off the active list",
           {"exiter", "owner 0", "state 8 value 99", "mCBA", "mCB state 0", "mCAB", "high 4", "mCB terminated 10"});
}

// OSCancelThread on a thread that has ended does nothing, as the OS's does (its switch on the
// state returns for any but ready, running and waiting). A detached one already left the
// active list as it ended: unlinking it again from the neighbours it had then would cut the
// list where they have changed since.
void test_cancel_ended(Cpu& c) {
    const auto active = [](uint32_t thread) {
        for (uint32_t t = rt::peek32(0x800000DCu); t; t = rt::peek32(t + 0x2FC))
            if (t == thread) return true;
        return false;
    };
    create(c, kThreadA, kFnHigh, 1, kStackA, 8, true);  // detached
    create(c, kThreadB, kFnHigh, 2, kStackB, 20);
    create(c, kThreadC, kFnHigh, 3, kStackC, 20);
    os(c, kResumeThread, kThreadA);  // runs and ends: off the list, between its neighbours of then
    os(c, kCancelThread, kThreadB);  // never run: moribund, listed
    create(c, kThreadB, kFnHigh, 2, kStackB, 20);  // again: off the list and back on at its end, after C
    os(c, kCancelThread, kThreadA);  // ended: nothing
    note(std::string(active(kThreadB) ? "B" : "-") + (active(kThreadC) ? "C" : "-") + " state " + std::to_string(rt::peek16(kThreadA + 0x2C8)));
    os(c, kCancelThread, kThreadB), os(c, kCancelThread, kThreadC);
    expect("OSCancelThread on a thread that has ended changes nothing", {"high 1", "BC state 0"});
}

// With the scheduler off, the running thread keeps the CPU whatever it readies.
void test_scheduler_off(Cpu& c) {
    create(c, kThreadA, kFnHigh, 6, kStackA, 8);
    note(std::to_string(os(c, kDisableScheduler)));
    os(c, kResumeThread, kThreadA);  // outranks main, but can't run yet
    note("still-main");
    note(std::to_string(os(c, kEnableScheduler)));
    note("enabled");  // enabling doesn't switch by itself, as on the OS
    os(c, kYieldThread);
    note("after");
    join(c, kThreadA);
    expect("OSDisableScheduler holds back a higher thread until the scheduler is on again",
           {"0", "still-main", "1", "enabled", "high 6", "after"});
}

// With the scheduler off, SelectThread (800EB4EC) returns at once: a thread that sleeps or
// suspends itself runs on, in that state, and leaves the CPU at the first switch after the
// scheduler is on again; woken or resumed before then, it never leaves.
void test_scheduler_off_self(Cpu& c) {
    const uint32_t me = os(c, kGetCurrentThread);
    const auto state = [me] { return std::to_string(rt::peek16(me + 0x2C8)) + "/" + std::to_string(rt::peek32(me + 0x2CC)); };
    create(c, kThreadA, kFnWake, 0, kStackA, 20);  // below main: waits
    os(c, kResumeThread, kThreadA);
    os(c, kDisableScheduler);
    os(c, kSleepThread, kSleepQueue);
    note("slept " + state());
    os(c, kEnableScheduler);
    note("enabled");
    os(c, kYieldThread);  // A runs, and its wake-up gives main the CPU back
    note("back " + state());
    join(c, kThreadA);
    expect("with the scheduler off, a sleeping thread runs on until the scheduler next switches",
           {"slept 4/0", "enabled", "alarm-wakes", "back 2/0"});

    create(c, kThreadA, kFnWake, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    os(c, kDisableScheduler);
    os(c, kSleepThread, kSleepQueue);
    os(c, kWakeupThread, kSleepQueue);  // woken before it left
    note("woken " + state());
    os(c, kEnableScheduler);
    os(c, kYieldThread);  // main is still the best: it stays
    note("stayed " + state());
    os(c, kDisableScheduler);
    const uint32_t suspended = os(c, kSuspendThread, me);  // no switch
    note(std::to_string(suspended) + " " + state());
    const uint32_t resumed = os(c, kResumeThread, me);
    note(std::to_string(resumed) + " " + state());
    os(c, kEnableScheduler);
    os(c, kYieldThread);
    note("resumed " + state());
    join(c, kThreadA);  // A runs only now, and wakes no one
    expect("woken or resumed while the scheduler is off, it keeps the CPU",
           {"woken 1/0", "stayed 2/0", "0 1/1", "1 1/0", "resumed 2/0", "alarm-wakes"});
}

// A wait in the replacements with the scheduler off (here OSReceiveMessage, blocking) keeps the
// CPU, as on the OS, whose SelectThread switches to no one: the interrupt that ends it comes in
// the idle loop, and a thread readied meanwhile, higher or not, runs only once the scheduler is on.
void test_scheduler_off_wait(Cpu& c) {
    const uint64_t ms = mkdd::kTimerHz / 1000;
    os(c, kInitMessageQueue, kQueue, kQueueArray, 1);
    create(c, kThreadA, kFnHigh, 6, kStackA, 8);
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(5 * ms), c.r[7] = kFnAlarmSends;
    rt::call(c, kSetAlarm);
    os(c, kDisableScheduler);
    os(c, kResumeThread, kThreadA);  // ready, and outranks main
    const uint32_t got = os(c, kReceiveMessage, kQueue, kOut, 1);
    note("received " + std::to_string(got) + " " + std::to_string(rt::peek32(kOut)));
    os(c, kEnableScheduler);
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("a blocking wait with the scheduler off keeps the CPU until an interrupt ends it",
           {"alarm-sends", "received 1 7", "high 6"});
}

void test_cancellation(Cpu& c) {
    // Cancellation must unlock held mutexes, and the native thread must keep
    // its object alive while it unwinds even if the guest address is reused.
    for (int i = 0; i < 64; ++i) {
        os(c, kInitMutex, kMutex);
        create(c, kThreadA, kFnCancelled, 0, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        os(c, kCancelThread, kThreadA);
        if (rt::peek32(kMutex + 8) != 0 || rt::peek32(kMutex + 0xC) != 0)
            note("FAIL cancelled owner kept mutex");
        os(c, kLockMutex, kMutex);
        os(c, kUnlockMutex, kMutex);
        create(c, kThreadA, kFnHigh, 5, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        join(c, kThreadA);
    }
    std::vector<std::string> expected;
    for (int i = 0; i < 64; ++i) { expected.push_back("cancel-owner"); expected.push_back("high 5"); }
    expect("cancelled owners release mutexes and thread addresses can be reused immediately", expected);

}

void test_donation_withdrawal(Cpu& c) {
    os(c, kInitMutex, kMutex);
    os(c, kInitMutex, kMutex + 0x40);
    os(c, kLockMutex, kMutex);
    const uint32_t me = os(c, kGetCurrentThread);
    create(c, kThreadA, kFnChain, 0, kStackA, 12);
    os(c, kResumeThread, kThreadA);
    note("base-donation " + std::to_string(rt::peek32(me + 0x2D0)));
    create(c, kThreadB, kFnChainWaiter, 0, kStackB, 8);
    os(c, kResumeThread, kThreadB);
    note("chain-donation " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kSuspendThread, kThreadB);
    note("suspended " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kResumeThread, kThreadB);
    note("resumed " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kCancelThread, kThreadB);
    note("cancelled " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kCancelThread, kThreadA);
    note("restored " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kUnlockMutex, kMutex);
    expect("priority donations propagate and withdraw across a chain",
           {"base-donation 12", "chain-donation 8", "suspended 12", "resumed 8", "cancelled 12", "restored 16"});
}

void test_thread_results(Cpu& c) {
    create(c, kThreadA, kFnCancelSelf, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note(std::to_string(join(c, kThreadA)));
    expect("cancelling the running thread preserves its cancellation result", {"self-cancel", "4294967295"});

    create(c, kThreadA, kFnHigh, 4, kStackA, 8, true);
    os(c, kResumeThread, kThreadA);
    note(std::to_string(rt::peek16(kThreadA + 0x2C8)) + ":" + std::to_string(rt::peek32(kThreadA + 0x2D8)));
    expect("a detached thread finishes without storing a join result", {"high 4", "0:4294967295"});
}

void test_deferred_reschedule(Cpu& c) {
    const auto ready_while_disabled = [&] {
        create(c, kThreadA, kFnHigh, 1, kStackA, 8);
        os(c, kDisableScheduler);
        os(c, kResumeThread, kThreadA);
        os(c, kEnableScheduler);
    };

    ready_while_disabled();
    os(c, kWakeupThread, kSleepQueue);
    note("wake-returned");
    join(c, kThreadA);
    expect("waking an empty queue still checks for a deferred switch", {"high 1", "wake-returned"});

    ready_while_disabled();
    note("resume " + std::to_string(os(c, kResumeThread, kThreadA)));
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("resuming a nonsuspended thread leaves scheduling deferred", {"resume 0", "high 1"});

    create(c, kThreadB, kFnNothing, 0, kStackB, 20);
    ready_while_disabled();
    note("suspend " + std::to_string(os(c, kSuspendThread, kThreadB)));
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("an additional suspend leaves scheduling deferred", {"suspend 1", "high 1"});

    ready_while_disabled();
    note("resume " + std::to_string(os(c, kResumeThread, kThreadB)));
    os(c, kYieldThread);
    join(c, kThreadA);
    os(c, kCancelThread, kThreadB);
    expect("resuming one of several suspends leaves scheduling deferred", {"resume 2", "high 1"});
}

void test_interrupt_thread_calls(Cpu& c) {
    create(c, kThreadA, kFnHigh, 2, kStackA, 8);
    mkdd::post_interrupt([](Cpu& cc) {
        os(cc, kResumeThread, kThreadA);
        os(cc, kYieldThread);
        note("handler-returned");
    });
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("a yield inside an interrupt does not switch before the handler returns", {"handler-returned", "high 2"});

    create(c, kThreadA, kFnResumeCaller, os(c, kGetCurrentThread), kStackA, 20);
    os(c, kResumeThread, kThreadA);
    mkdd::post_interrupt([](Cpu& cc) {
        os(cc, kSuspendThread, os(cc, kGetCurrentThread));
        note("handler-returned");
    });
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("self-suspension inside an interrupt defers the switch to the resuming thread", {"handler-returned", "resumer"});

    create(c, kThreadA, kFnWake, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    mkdd::post_interrupt([](Cpu& cc) {
        os(cc, kSleepThread, kSleepQueue);
        note("handler-returned");
    });
    os(c, kYieldThread);
    join(c, kThreadA);
    expect("sleep inside an interrupt defers the switch to the waking thread", {"handler-returned", "alarm-wakes"});
}

// An alarm's handler cancels the thread it interrupted: the thread ends once the interrupt is over
// (its joiner reads -1), and interrupts go on being delivered after it.
void test_cancel_from_interrupt(Cpu& c) {
    create(c, kThreadA, kFnCancelledByAlarm, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // above main: it runs at once, until the alarm's handler cancels it
    const uint32_t value = join(c, kThreadA);
    note(value == 0xFFFFFFFFu ? "joined -1" : "joined " + std::to_string(value));
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(mkdd::kTimerHz / 1000), c.r[7] = kFnWhichAlarm;
    rt::call(c, kSetAlarm);
    lifted_loop_until(c, "alarm A");
    expect("a thread cancelled by an interrupt's handler ends when the interrupt is over; interrupts go on",
           {"looping", "alarm-cancels", "handler-done", "joined -1", "alarm A"});
}

// A mutex made again while a thread held it isn't that thread's any more: its end leaves it alone.
void test_mutex_made_again(Cpu& c) {
    create(c, kThreadA, kFnRemakesMutex, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kLockMutex, kMutex);
    os(c, kResumeThread, kThreadA);
    join(c, kThreadA);
    note(rt::peek32(kMutex + 8) == os(c, kGetCurrentThread) ? "still main's" : "taken away");
    os(c, kUnlockMutex, kMutex);
    expect("a mutex made again isn't released by the end of the thread that held it before", {"still main's"});
}

// Alarms due together (no safe point came between their times) fire in the order of their times,
// as the OS's alarm queue has them, whatever their addresses.
void test_alarm_order(Cpu& c) {
    const uint64_t ms = mkdd::kTimerHz / 1000;
    constexpr uint32_t kAlarmB = kAlarm + 0x40;
    const auto set = [&](uint32_t alarm, uint64_t ticks) {
        os(c, kCreateAlarm, alarm);
        c.r[3] = alarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(ticks), c.r[7] = kFnWhichAlarm;
        rt::call(c, kSetAlarm);
    };
    const uint32_t was = os(c, kDisableInterrupts);
    set(kAlarm, 3 * ms);
    set(kAlarmB, 2 * ms);  // the later address, the earlier time
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    os(c, kRestoreInterrupts, was);  // both arrive here
    expect("alarms due together fire in their times' order", {"alarm B", "alarm A"});
}

void test_alarm_and_sleep(Cpu& c) {
    // An alarm in 5 ms wakes main, asleep on a thread queue with nothing else
    // to run: its handler runs while every thread waits, as an interrupt.
    const uint64_t ms = mkdd::kTimerHz / 1000;
    const auto t0 = std::chrono::steady_clock::now();
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(5 * ms), c.r[7] = kFnWake;
    rt::call(c, kSetAlarm);
    note(rt::peek32(kAlarm) == kFnWake ? "armed" : "not armed");
    os(c, kSleepThread, kSleepQueue);
    const auto took = std::chrono::steady_clock::now() - t0;
    note("slept");
    note(took >= std::chrono::milliseconds(5) ? "on time" : "early");
    note(rt::peek32(kAlarm) == 0 ? "disarmed" : "armed");  // a one-shot alarm clears its handler
    expect("an alarm fires while every thread waits, on time, and wakes the sleeper",
           {"armed", "alarm-wakes", "slept", "on time", "disarmed"});
}

// A periodic alarm (OSSetPeriodicAlarm) fires each period and stays armed, its next time a
// whole number of periods from its start; OSCancelAlarm stops it, a firing already posted too.
void test_periodic_alarm(Cpu& c) {
    const uint64_t period = mkdd::kTimerHz / 200;  // 5 ms
    os(c, kCreateAlarm, kAlarm);
    rt::call(c, kGetTime);
    const uint64_t start = (uint64_t{c.r[3]} << 32 | c.r[4]) + period;
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    os(c, kSleepThread, kSleepQueue);  // until the third firing
    note(g_periodic >= 3 ? "fired again" : "fired " + std::to_string(g_periodic) + " times");
    note(rt::peek32(kAlarm) == kFnPeriodic ? "armed" : "disarmed");
    const uint64_t next = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    note(next > start && (next - start) % period == 0 ? "on the period" : "off the period");
    os(c, kCancelAlarm, kAlarm);
    const int fired = g_periodic;
    os(c, kCreateAlarm, kAlarm + 0x40);  // four periods on, a one-shot wakes main again
    c.r[3] = kAlarm + 0x40, c.r[5] = static_cast<uint32_t>((4 * period) >> 32), c.r[6] = static_cast<uint32_t>(4 * period), c.r[7] = kFnWakeQuietly;
    rt::call(c, kSetAlarm);
    os(c, kSleepThread, kSleepQueue);
    note(g_periodic == fired ? "stopped" : "fired after OSCancelAlarm");
    expect("a periodic alarm fires each period until OSCancelAlarm", {"fired again", "armed", "on the period", "stopped"});
}


// A periodic alarm started at the current time fires then, not a period later: the OS's
// InsertAlarm (800E6478-800E64A0) moves the first firing on only for a start before the time.
// The time base is held still (a parked thread freezes it) so the two are equal.
void test_periodic_now(Cpu& c) {
    const uint64_t period = mkdd::kTimerHz / 100;  // 10 ms
    mkdd::request_pause(true);
    std::thread parked(mkdd::park_if_requested);
    while (!mkdd::game_parked()) std::this_thread::yield();
    os(c, kCreateAlarm, kAlarm);
    rt::call(c, kGetTime);
    const uint64_t start = uint64_t{c.r[3]} << 32 | c.r[4];
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    const uint64_t fire = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    os(c, kCancelAlarm, kAlarm);
    mkdd::request_pause(false);
    parked.join();
    note(fire == start ? "at the start" : fire == start + period ? "a period late" : "elsewhere");
    expect("a periodic alarm started now first fires now", {"at the start"});
}

void test_alarm_aliases(Cpu& c) {
    const uint32_t alias = kAlarm | 0x40000000u;
    const uint32_t was = os(c, kDisableInterrupts);
    os(c, kCreateAlarm, alias);
    os(c, kSetAlarm, alias, 0, 0, 1, kFnWhichAlarm);
    mkdd::poll_loop(c);
    os(c, kCancelAlarm, kAlarm);
    os(c, kRestoreInterrupts, was);
    note(rt::peek32(kAlarm) == 0 ? "cancelled" : "still armed");
    expect("cancelling an uncached alarm through its cached view removes its pending firing", {"cancelled"});

    const uint64_t start = mkdd::time_base() + mkdd::kTimerHz / 500;
    os(c, kSetPeriodicAlarm, alias, 0, static_cast<uint32_t>(start >> 32), static_cast<uint32_t>(start),
       0, static_cast<uint32_t>(mkdd::kTimerHz / 20), kFnWhichAlarm);
    const uint64_t stored = uint64_t{rt::peek32(kAlarm + 0x20)} << 32 | rt::peek32(kAlarm + 0x24);
    note(stored == start ? "start recorded" : "wrong start");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    mkdd::deliver_interrupts(c);
    os(c, kCancelAlarm, alias);
    expect("a periodic alarm writes through the uncached mirror and passes its scheduled address to the handler",
           {"start recorded", "uncached alarm A"});
}

void test_signed_alarms(Cpu& c) {
    const uint64_t period = mkdd::kTimerHz;
    const uint64_t start = uint64_t{0} - period / 2;
    os(c, kCreateAlarm, kAlarm);
    const uint64_t before = mkdd::time_base();
    os(c, kSetPeriodicAlarm, kAlarm, 0, static_cast<uint32_t>(start >> 32), static_cast<uint32_t>(start),
       0, static_cast<uint32_t>(period), kFnPeriodic);
    const uint64_t after = mkdd::time_base();
    const uint64_t fire = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    note(fire > before && fire <= after + period && (fire - start) % period == 0 ? "in phase" : "wrong deadline");
    os(c, kCancelAlarm, kAlarm);

    os(c, kCreateAlarm, kAlarm);
    os(c, kSetAlarm, kAlarm, 0, 0x80000000u, 0, kFnPeriodic);
    mkdd::deliver_interrupts(c);
    note(rt::peek32(kAlarm) == 0 ? "one-shot due" : "one-shot still armed");
    os(c, kCancelAlarm, kAlarm);
    expect("signed alarm times handle dates before the epoch", {"in phase", "one-shot due"});
}

// A periodic alarm whose firing waits (interrupts off) while more periods pass fires once when
// they're back on, its next time after then: the OS's DecrementerExceptionCallback takes it off
// the queue and reinserts it (InsertAlarm) only when its interrupt is taken.
void test_periodic_backlog(Cpu& c) {
    const uint64_t period = mkdd::kTimerHz / 1000;  // 1 ms
    g_periodic = 0;
    os(c, kCreateAlarm, kAlarm);
    const uint32_t was = os(c, kDisableInterrupts);
    rt::call(c, kGetTime);
    const uint64_t start = (uint64_t{c.r[3]} << 32 | c.r[4]) + period;
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(6);
    while (std::chrono::steady_clock::now() < until) mkdd::poll_loop(c);  // periods pass; delivery waits
    note(g_periodic == 0 ? "held" : "ran with interrupts off");
    rt::call(c, kGetTime);  // just before the firing: it comes no earlier than this
    const uint64_t restored = uint64_t{c.r[3]} << 32 | c.r[4];
    os(c, kRestoreInterrupts, was);  // the firing arrives here
    const int fired = g_periodic;
    rt::call(c, kGetTime);
    const uint64_t now = uint64_t{c.r[3]} << 32 | c.r[4];
    const uint64_t next = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    note("fired " + std::to_string(fired));
    // Its next time is the first period after the firing: after `restored`, and no more than a period
    // after `now`. (next > now - period alone failed whenever this thread lost its core for a period
    // between the firing and reading the time, as on a computer busy with builds.)
    note(next > restored && next <= now + period && (next - start) % period == 0 ? "next after then" : "next behind");
    os(c, kCancelAlarm, kAlarm);
    expect("a periodic alarm held by interrupts off fires once, then goes on from then",
           {"held", "fired 1", "next after then"});
}

// Interrupts by the OS's numbers: a handler runs with interrupts off at the
// next safe point; while the CPU has them off it waits; one the OS has masked
// is held until it's unmasked, as the hardware's line stays up.
void test_interrupts(Cpu& c) {
    os(c, kSetInterruptHandler, 19, kFnInterrupt);
    os(c, kSetInterruptHandler, 7, kFnInterrupt);
    os(c, kUnmaskInterrupts, 0x80000000u >> 19);
    const uint32_t was = os(c, kDisableInterrupts);
    mkdd::raise_interrupt(19);
    note("raised");
    os(c, kRestoreInterrupts, was);  // arrives here
    mkdd::raise_interrupt(7);        // masked since OSInit
    os(c, kRestoreInterrupts, 1);
    note("masked");
    note(os(c, kUnmaskInterrupts, 0x80000000u >> 7) == (0xFFFFFFE0u & ~(0x80000000u >> 19)) ? "mask-was-right" : "mask-was-wrong");
    os(c, kRestoreInterrupts, 1);
    note(os(c, kMaskInterrupts, 0x80000000u >> 7) & (0x80000000u >> 7) ? "still-masked" : "unmasked");
    expect("interrupts wait for the CPU's enable and the OS's mask", {"raised", "interrupt 19 off", "masked", "mask-was-right", "interrupt 7 off", "unmasked"});

    constexpr uint32_t ai_mask = 0x80000000u >> 8;
    const unsigned before = mkdd::ai_mask_updates;
    os(c, kUnmaskInterrupts, ai_mask);
    note(mkdd::ai_enabled && mkdd::ai_mask_updates == before + 1 ? "AI enabled" : "enable missing");
    os(c, kMaskInterrupts, 0x80000000u >> 19);
    note(mkdd::ai_enabled && mkdd::ai_mask_updates == before + 1 ? "AI unchanged" : "unrelated update");
    os(c, kMaskInterrupts, ai_mask);
    note(!mkdd::ai_enabled && mkdd::ai_mask_updates == before + 2 ? "AI disabled" : "disable missing");
    expect("the OS synchronizes the AI device enable only when the effective IRQ 8 mask changes", {"AI enabled", "AI unchanged", "AI disabled"});

    constexpr uint32_t finish_mask = 0x80000000u >> 19, other_mask = 0x80000000u >> 7;
    os(c, kUnmaskInterrupts, finish_mask);
    const uint32_t enabled = os(c, kDisableInterrupts);
    mkdd::raise_interrupt(19);
    mkdd::clear_interrupt(19);
    os(c, kRestoreInterrupts, enabled);
    expect("a device can lower an interrupt before the CPU dispatches it", {});

    mkdd::raise_interrupt(7);
    os(c, kRestoreInterrupts, 1);  // the OS holds this masked line
    mkdd::clear_interrupt(7);
    os(c, kUnmaskInterrupts, other_mask);
    os(c, kRestoreInterrupts, 1);
    expect("lowering an OS-masked interrupt prevents a stale dispatch when it is unmasked", {});

    mkdd::raise_interrupt(19);
    mkdd::clear_interrupt(19);
    mkdd::raise_interrupt(19);
    mkdd::raise_interrupt(7);
    os(c, kRestoreInterrupts, 1);
    expect("a cleared line can assert again without duplicating or suppressing other interrupts",
           {"interrupt 19 off", "interrupt 7 off"});
    os(c, kMaskInterrupts, finish_mask | other_mask);
}

// Safe points in lifted loops (poll_point, with the poll clock): an alarm
// that readies a higher thread switches to it inside a loop that calls
// nothing; not while interrupts are off, nor inside a handler that loops.
void test_safe_points(Cpu& c) {
    const uint64_t ms = mkdd::kTimerHz / 1000;
    const auto alarm_in = [&](uint64_t ticks, uint32_t handler) {
        os(c, kCreateAlarm, kAlarm);
        c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(ticks), c.r[7] = handler;
        rt::call(c, kSetAlarm);
    };
    create(c, kThreadA, kFnHigh, 7, kStackA, 8);
    alarm_in(3 * ms, kFnResumeA);
    note("looping");
    lifted_loop_until(c, "high 7");
    note("loop-done");
    join(c, kThreadA);
    expect("a loop's back edge is a safe point: an alarm's thread runs inside it", {"looping", "high 7", "loop-done"});

    create(c, kThreadA, kFnHigh, 8, kStackA, 8);
    const uint32_t was = os(c, kDisableInterrupts);
    alarm_in(3 * ms, kFnResumeA);
    lifted_loop(c, 30);
    note("loop-done");
    os(c, kRestoreInterrupts, was);  // the alarm arrives here
    note("restored");
    join(c, kThreadA);
    expect("with interrupts off, a loop takes nothing", {"loop-done", "high 8", "restored"});

    create(c, kThreadA, kFnHigh, 9, kStackA, 8);
    alarm_in(3 * ms, kFnLoopingHandler);
    note("looping");
    lifted_loop_until(c, "high 9");
    note("loop-done");
    join(c, kThreadA);
    expect("a handler's loop switches nothing: the thread it readied runs after it",
           {"looping", "handler-done", "high 9", "loop-done"});
}

// SRAM's settings, as the game reads and writes them.
void test_sram(Cpu& c) {
    note(std::to_string(os(c, kGetSoundMode)));  // stereo: set_console's
    os(c, kSetSoundMode, 0);
    note(std::to_string(os(c, kGetSoundMode)));
    const uint32_t sram = os(c, kLockSram);
    note(mkdd::interrupts_enabled() ? "on" : "off");  // off while it's locked
    note(os(c, kLockSram) == 0 ? "locked" : "locked twice");
    // The checksum pair is over the four words from +0xC: the flags changed, so did it.
    uint16_t sum = 0, inverse = 0;
    for (uint32_t a = sram + 0x0C; a < sram + 0x14; a += 2) sum = uint16_t(sum + rt::peek16(a)), inverse = uint16_t(inverse + uint16_t(~rt::peek16(a)));
    note(sum == rt::peek16(sram) && inverse == rt::peek16(sram + 2) ? "checksum" : "bad checksum");
    os(c, kUnlockSram, 0);
    note(mkdd::interrupts_enabled() ? "on" : "off");
    expect("SRAM: the sound mode, the lock, the checksum", {"1", "0", "off", "locked", "checksum", "on"});

    mkdd::g_game_set_stereo.store(-1);
    mkdd::g_game_set_progressive.store(-1);
    const uint32_t scratch = os(c, kLockSram);
    rt::poke8(scratch + 0x13, 0x84);
    os(c, kUnlockSram, 0);
    note(mkdd::g_game_set_stereo.load() == -1 && mkdd::g_game_set_progressive.load() == -1 ? "staged" : "published early");
    os(c, kLockSram);
    os(c, kUnlockSram, 1);
    note(mkdd::g_game_set_stereo.load() == 1 && mkdd::g_game_set_progressive.load() == 1 ? "committed" : "not published");
    expect("a raw SRAM commit publishes stereo and progressive changes to host settings", {"staged", "committed"});

    os(c, kSetGbsMode, 0x0100);
    note(std::to_string(os(c, kGetGbsMode)));
    os(c, kSetGbsMode, 0x5200);
    note(std::to_string(os(c, kGetGbsMode)));
    os(c, kSetGbsMode, 0x00C0);
    note(std::to_string(os(c, kGetGbsMode)));
    expect("the Game Boy Player mode keeps valid settings and normalizes both reserved patterns", {"256", "0", "0"});

    const uint32_t extra = os(c, kLockSramEx);
    rt::poke16(extra + 0x28, 0x52C0);
    os(c, kUnlockSramEx, 1);
    note(std::to_string(os(c, kGetGbsMode)));
    expect("committing extended SRAM also normalizes a reserved Game Boy Player mode", {"0"});
}

int test_pal_sram(unsigned language) {  // (the player's, which OSInit puts in SRAM once)
    const auto& pal = *qilin::build_named("GM4P01");
    qilin::set_running_build(pal);
    std::vector<rt::FunctionEntry> init_calls;
    for (const char* place : {"EXIInit", "SIInit", "DVDInit", "__OSInitAudioSystem"})
        init_calls.push_back({pal.address(place), fn_nothing});
    std::ranges::sort(init_calls, {}, &rt::FunctionEntry::address);
    rt::init({init_calls, {}});
    auto cpu = rt::new_cpu();
    rt::poke32(0x800000F4u, kBi2);
    mkdd::set_console(language, true, false, true);
    const auto native = [&](const char* place, uint32_t value = 0) {
        cpu.r[3] = value;
        for (const auto& entry : mkdd::os_replacements())
            if (entry.address == pal.address(place)) {
                entry.fn(cpu);
                return cpu.r[3];
            }
        rt::fatal(&cpu, "PAL SRAM fixture lacks %s", place);
    };
    native("OSInit");
    const uint32_t sram = native("__OSLockSram");
    note(std::to_string(rt::read8(cpu, sram + 0x13) & 3));
    expect("a PAL console starts with the PAL video standard in SRAM", {"1"});
    note((rt::read8(cpu, sram + 0x11) & 0x40) && !(rt::read8(cpu, sram + 0x13) & 0x40) ? "NTD" : "wrong byte");
    native("__OSUnlockSram");
    expect("PAL60 is initialized in the NTD byte", {"NTD"});

    // The European game asks the console for its language: the player's, and English for one the disc hasn't.
    note(std::to_string(native("OSGetLanguage")));
    expect("OSGetLanguage says the language set, or English where the disc hasn't it", {std::to_string(language < 5 ? language : 0)});

    native("OSSetEuRgb60Mode", 0);
    note(native("OSGetEuRgb60Mode") == 0 && mkdd::g_game_set_eurgb60.exchange(-1) == 0 && !mkdd::sram_eurgb60() ? "settings updated" : "old mode");
    native("__OSLockSram");
    rt::poke8(sram + 0x11, 0x40);
    native("__OSUnlockSram", 1);
    note(native("OSGetEuRgb60Mode") == 1 && mkdd::g_game_set_eurgb60.load() == 1 && mkdd::sram_eurgb60() ? "raw commit published" : "old mode");
    expect("PAL60 accessors and raw SRAM commits update the host mode from NTD", {"settings updated", "raw commit published"});
    return g_failures ? 1 : 0;
}

// OSTicksToCalendarTime and OSGetTime: dates from the time base, which
// counts from 1 January 2000 local time as on the console.
std::string calendar(Cpu& c, int64_t ticks, uint32_t output = kCalendar) {
    c.r[3] = static_cast<uint32_t>(uint64_t(ticks) >> 32), c.r[4] = static_cast<uint32_t>(ticks), c.r[5] = output;
    rt::call(c, kTicksToCalendarTime);
    char out[96];
    const auto f = [](unsigned i) { return static_cast<int>(rt::peek32(kCalendar + 4 * i)); };
    std::snprintf(out, sizeof out, "%04d-%02d-%02d %02d:%02d:%02d.%03d%03d wday %d yday %d", f(5), f(4) + 1, f(3), f(2),
                  f(1), f(0), f(8), f(9), f(6), f(7));
    return out;
}

void test_calendar(Cpu& c) {
    const int64_t s = int64_t(mkdd::kTimerHz), day = s * 86400;
    note(calendar(c, 0));
    note(calendar(c, -1 * s));  // a second before: 1999
    // 2024-02-29 (a leap day) 13:45:30.250128 (128 us is exactly 7776 ticks): 8825 days after 2000-01-01
    note(calendar(c, 8825 * day + (13 * 3600 + 45 * 60 + 30) * s + s / 4 + s * 128 / 1000000));
    note(calendar(c, 9819 * day));  // 2026-11-19
    expect("OSTicksToCalendarTime: dates, weekdays, leap days, before 2000",
           {"2000-01-01 00:00:00.000000 wday 6 yday 0", "1999-12-31 23:59:59.000000 wday 5 yday 364",
            "2024-02-29 13:45:30.250128 wday 4 yday 59", "2026-11-19 00:00:00.000000 wday 4 yday 322"});

    note(calendar(c, -s / 4, kCalendar | 0x40000000u));
    expect("OSTicksToCalendarTime writes its full result through the uncached mirror",
           {"1999-12-31 23:59:59.750000 wday 5 yday 364"});

    // The time base is the PC's local date and time. Sampling may cross a
    // second (including midnight); the epoch also starts at a whole second.
    const std::time_t before = std::time(nullptr);
    rt::call(c, kGetTime);
    const int64_t now = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    const std::string got = calendar(c, now).substr(0, 19);
    const std::time_t after = std::time(nullptr);
    bool today = false;
    char want[32]{};
    for (std::time_t t = before - 1; t <= after + 1; ++t) {
        std::strftime(want, sizeof want, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
        today |= got == want;
    }
    note(today ? "today" : got + " but it's near " + want);
    expect("OSGetTime is the local date and time", {"today"});
}

// The memory map as lifted code reaches it (cpu.hpp's loads and stores): the
// locked cache is plain memory of its own, the uncached mirror is MEM1 again,
// and both take any access size.
void test_memory_map(Cpu& c) {
    using namespace qilin::rt;
    char line[96];
    write32(c, 0xE0000010u, 0x11223344u);  // the locked cache
    write16(c, 0xE0003FFEu, 0xBEEFu);      // its last two bytes
    write8(c, 0xE0000014u, 0x5Au);
    std::snprintf(line, sizeof line, "%08X %04X %02X %02X", read32(c, 0xE0000010u), read16(c, 0xE0003FFEu), read8(c, 0xE0000014u),
                  read8(c, 0xE0000011u));
    note(line);
    write32(c, 0x80001000u, 0xCAFEF00Du);  // MEM1, read back through its uncached mirror
    write32(c, 0xC0001004u, 0x01020304u);  // and written through it
    std::snprintf(line, sizeof line, "%08X %08X %04X", read32(c, 0xC0001000u), read32(c, 0x80001004u), read16(c, 0xC0001006u));
    note(line);
    expect("the locked cache and the uncached mirror are plain memory", {"11223344 BEEF 5A 22", "CAFEF00D 01020304 0304"});
}

void test_locked_cache_dma(Cpu& c) {
    constexpr uint32_t cache = 0xE0002000u, ram = 0x80150000u;
    rt::write32(c, cache, 0x6F123ABC);
    rt::write32(c, cache + 32, 0x98765432);
    rt::write32(c, cache + 4092, 0xAABBCCDD);
    os(c, kLCStoreBlocks, ram, cache, 0);
    note(rt::peek32(ram + 4092) == 0xAABBCCDD ? "128 blocks" : "truncated");
    os(c, kLCStoreBlocks, (ram + 0x1000) | 0x40000000u, cache, 1);
    note(rt::peek32(ram + 0x1000) == 0x6F123ABC ? "uncached destination" : "missing uncached copy");
    const uint32_t count = os(c, kLCStoreData, (ram + 0x1040) & 0x3FFFFFFFu, cache, 33);
    note(count == 1 && rt::peek32(ram + 0x1060) == 0x98765432 ? "rounded physical copy" : "incorrect rounded copy");
    note(os(c, kLCStoreData, 0, 0, 0) == 0 ? "zero length" : "unexpected DMA");
    expect("locked cache stores resolve MEM1 aliases", {"128 blocks", "uncached destination", "rounded physical copy", "zero length"});
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--pal-sram") == 0) return test_pal_sram(argc > 2 ? unsigned(std::atoi(argv[2])) : 0);
    if (argc == 2 && std::strcmp(argv[1], "--refused-threads") == 0) {
        // The system has no thread to give: said to a caller that can do without, asked again for one that can't.
        bool told = false, ran = false;
        rt::g_refuse_threads = 1;
        try {
            rt::start_thread([] {}).join();
        } catch (const std::system_error&) {
            told = true;
        }
        rt::g_refuse_threads = 2;
        rt::needed_thread("the test", [&ran] { ran = true; }).join();
        std::printf("refused threads: %s\n", told && ran ? "passed" : "FAILED");
        return told && ran ? 0 : 1;
    }
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    mkdd::set_command_line(argc, argv);
    // Every OS function the tests call is a replacement in the real build.
    static std::vector<rt::ReplacedEntry> replaced;
    for (auto list : {mkdd::thread_replacements(), mkdd::os_replacements()})
        for (const auto& p : list) replaced.push_back({p.address, "test", false});
    std::ranges::sort(replaced, {}, &rt::ReplacedEntry::address);
    static std::vector<rt::FunctionEntry> functions(std::begin(kFunctions), std::end(kFunctions));
    std::ranges::sort(functions, {}, &rt::FunctionEntry::address);
    rt::init({functions, replaced});
    rt::provide(mkdd::thread_replacements());
    rt::provide(mkdd::os_replacements());
    rt::set_poll(mkdd::poll_point);  // as the game's hardware layer does (hw.cpp)
    mkdd::start_poll_clock();
    mkdd::set_between_polls([] {});  // (the timer sources asked only when due, as in the game: deliver_restored)

    static Cpu main_cpu = rt::new_cpu();
    main_cpu.r[1] = 0x80180000u;
    mkdd::init_threads(main_cpu);
    // OSInit, with the little of low memory it reads: an empty BI2.
    rt::poke32(0x800000F4u, kBi2);
    mkdd::set_console(0, true, false, false);
    Cpu& c = main_cpu;
    rt::call(c, kOSInit);

    if (argc == 3 && std::strcmp(argv[1], "--crash") == 0) {
        g_crash = argv[2];
        rt::install_crash_handler();
        create(c, kThreadA, kFnCrash, 0, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        std::puts("FAIL the thread came back from its crash");
        return 1;
    }

    {   // What OSPanic says (guest_text.hpp): the game's own text with its numbers and names in it.
        constexpr uint32_t kText = 0x80190000u, kName = 0x80190200u, kStack = 0x80190400u;
        const auto put = [](uint32_t at, const char* s) { std::memcpy(rt::guest_ptr(at), s, std::strlen(s) + 1); };
        Cpu p = rt::new_cpu();
        const auto said = [&](const char* format) { return put(kText, format), mkdd::guest_format(p, kText, 6); };
        put(kName, "Baby Park");
        p.r[1] = kStack, p.r[6] = kName, p.r[7] = uint32_t(-7), p.r[8] = 0xBEEF, p.r[9] = 5, p.r[10] = 'x', p.ps0[1] = 1.5;
        rt::poke32(kStack + 8, 42), rt::poke32(kStack + 16, 1), rt::poke32(kStack + 20, 2);
        const bool all = said("%s: %d, %04x %3d%% %c %d %.2f") == "Baby Park: -7, beef   5% x 42 1.50";
        const bool pair = said("%d %lld") == std::to_string(int32_t(kName)) + " " + std::to_string(int64_t(uint64_t{0xFFFFFFF9u} << 32 | 0xBEEF));
        p.r[6] = 0x12345678u;
        const bool wrong = said("%s %y %") == "(no text at 12345678) %y %" && mkdd::guest_format(p, 0, 6) == "(no text at 00000000)";
        const bool ok = all && pair && wrong;
        std::printf("the game's last words, expanded: %s (%d %d %d: %s)\n", ok ? "passed" : "FAILED", all, pair, wrong, said("%s").c_str());
        if (!ok) return 1;
    }

    // The game's way out, OSResetSystem: a hot reset to the console's menu
    // closes the program; a restart starts it again with the same command line.
    // Each is a ctest of its own (CMakeLists.txt): the first must exit cleanly,
    // the second must come back and pass.
    if (const char* mode = std::getenv("THREADS_TEST_LEAVE")) {
        if (std::strcmp(mode, "poweroff") == 0) {
            rt::poke32(kResetInfo, kFnReset), rt::poke32(kResetInfo + 4, 127);
            os(c, kRegisterResetFunction, kResetInfo);
            os(c, kRegisterResetFunction, kResetInfo);
            mkdd::g_before_exit = [] {
                if (g_ready_reset_calls != 1 || g_final_reset_calls != 1) {
                    std::printf("FAIL shutdown callback counts: %u ready, %u final\n", g_ready_reset_calls, g_final_reset_calls);
                    return;
                }
                std::puts("shutdown ran each reset phase once and finalized the process");
            };
            os(c, kResetSystem, 2, 0, 0);
            return 1;
        }
        if (std::strcmp(mode, "shutdown") == 0) {
            rt::poke32(kResetInfo, kFnReset), rt::poke32(kResetInfo + 4, 127);
            os(c, kRegisterResetFunction, kResetInfo);
            os(c, kResetSystem, 1, 0, 1);
        }
        if (std::strcmp(mode, "restart") == 0) {
            namespace fs = std::filesystem;
            const auto launch = fs::current_path();
            const auto changed = fs::temp_directory_path() / ("qilin-reset-test-" + std::to_string(std::random_device{}()));
            if (!fs::create_directory(changed)) return 1;
#if defined(_WIN32)
            if (_putenv("THREADS_TEST_LEAVE=restarted") != 0 ||
                _wputenv_s(L"THREADS_TEST_LAUNCH_DIR", launch.c_str()) != 0 ||
                _wputenv_s(L"THREADS_TEST_CHANGED_DIR", changed.c_str()) != 0) return 1;
#else
            if (setenv("THREADS_TEST_LEAVE", "restarted", 1) != 0 ||
                setenv("THREADS_TEST_LAUNCH_DIR", launch.c_str(), 1) != 0 ||
                setenv("THREADS_TEST_CHANGED_DIR", changed.c_str(), 1) != 0) return 1;
#endif
            fs::current_path(changed);
            // A memory card write under way (card.cpp's busy card) for 300 ms of the game's time:
            // the reset lets it finish before restarting (it cut the save short).
            static uint64_t card_done_at = 0;
            static bool waited = false;
            card_done_at = mkdd::time_base() + mkdd::kTimerHz * 3 / 10;
            mkdd::set_reset_waits_for([] {
                if (mkdd::time_base() < card_done_at) return true;
                waited = true;
                return false;
            });
            mkdd::g_before_restart = [] {
                std::printf("%s the reset waited for the memory card's write\n", waited ? "ok  " : "FAIL");
                std::fflush(stdout);
            };
            os(c, kResetSystem, 0, 0, 0);
        }
        if (std::strcmp(mode, "restarted") == 0) {
            namespace fs = std::filesystem;
            const auto launch = rt::environment_path("THREADS_TEST_LAUNCH_DIR");
            const auto changed = rt::environment_path("THREADS_TEST_CHANGED_DIR");
            std::error_code ec;
            const bool anchored = !launch.empty() && fs::equivalent(fs::current_path(), launch, ec);
            if (!launch.empty() && changed.parent_path() == fs::temp_directory_path() &&
                changed.filename().string().starts_with("qilin-reset-test-")) {
                fs::current_path(launch, ec);
                fs::remove(changed, ec);
            }
            if (!anchored) {
                std::printf("FAIL OSResetSystem did not preserve the launch directory\n");
                ++g_failures;
            }
            std::printf("ok   OSResetSystem started the program again\n");
        }
    }
    test_preemption(c);
    test_message_queue(c);
    test_message_queue_aliases(c);
    test_thread_queue_aliases(c);
    test_mutex(c);
    test_mutex_aliases(c);
    test_priority_inheritance(c);
    test_yield_and_suspend(c);
    test_exit(c);
    test_cancel_ended(c);
    test_scheduler_off(c);
    test_scheduler_off_self(c);
    test_scheduler_off_wait(c);
    test_cancellation(c);
    test_donation_withdrawal(c);
    test_thread_results(c);
    test_deferred_reschedule(c);
    test_interrupt_thread_calls(c);
    test_cancel_from_interrupt(c);
    test_mutex_made_again(c);
    test_alarm_and_sleep(c);
    test_alarm_order(c);
    test_periodic_alarm(c);
    test_periodic_now(c);
    test_alarm_aliases(c);
    test_signed_alarms(c);
    test_periodic_backlog(c);
    test_interrupts(c);
    test_safe_points(c);
    test_sram(c);
    test_calendar(c);
    test_memory_map(c);
    test_locked_cache_dma(c);
    // (In one line: ctest's expression for it, reaching over all the lines in between, hung when the test failed.)
    const char* const left = std::getenv("THREADS_TEST_LEAVE");
    const bool restarted = left && std::strcmp(left, "restarted") == 0;
    std::printf("%s%s\n", g_failures ? "FAILED" : "all passed", restarted ? " after OSResetSystem started the program again" : "");
    std::fflush(nullptr);
    qilin::rt::flush_log();
    std::_Exit(g_failures ? 1 : 0);
}
