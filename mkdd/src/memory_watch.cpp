// memory_watch.hpp.
#include "memory_watch.hpp"

#include <algorithm>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace mkdd {

namespace watch_detail {
Page pages[kMostPages];
unsigned page_shift = 12;
uint32_t memory_size = 0;
std::atomic<uint64_t> openings{1};
}  // namespace watch_detail

namespace {
using namespace watch_detail;

uint8_t* g_memory = nullptr;
std::atomic<uint32_t> g_frame{1u << 16};
std::atomic<uint64_t> g_faults{0}, g_closes{0}, g_closed{0};
std::atomic<uint32_t> g_calls_left{0};  // system calls to close pages with, this frame
constexpr uint32_t kCallsAFrame = 64;
constexpr uint64_t kManyFaults = 8;      // in a frame (about 5 us each with making the page read-only again): none is
constexpr uint32_t kRestFrames = 4;      // made so for that many frames after
constexpr uint8_t kFirstWait = 5;        // (as in the header)
constexpr uint8_t kLongestWait = 14;     // 16,384 frames, four and a half minutes
constexpr uint32_t kLongKept = 600;      // read-only for that many frames: a write after them says little of the next

// Held for a few loads and stores and a system call, and by no thread that writes to the watched memory
// meanwhile: a faulting thread that waits for it is never the one that has it.
std::atomic_flag g_busy = ATOMIC_FLAG_INIT;
struct Busy {
    Busy() {
        while (g_busy.test_and_set(std::memory_order_acquire)) {
#if defined(_WIN32)
            SwitchToThread();
#else
            sched_yield();
#endif
        }
    }
    ~Busy() { g_busy.clear(std::memory_order_release); }
    Busy(const Busy&) = delete;
    Busy& operator=(const Busy&) = delete;
};

bool protect(uint32_t first, uint32_t n, bool writable) {
    void* const at = g_memory + (size_t{first} << page_shift);
    const size_t bytes = size_t{n} << page_shift;
#if defined(_WIN32)
    DWORD was = 0;
    return VirtualProtect(at, bytes, writable ? PAGE_READWRITE : PAGE_READONLY, &was) != 0;
#else
    const int before = errno;  // (also from inside a signal's handler)
    const bool ok = mprotect(at, bytes, writable ? PROT_READ | PROT_WRITE : PROT_READ) == 0;
    errno = before;
    return ok;
#endif
}

bool closed(const Page& p) { return (p.count.load(std::memory_order_relaxed) & 1) != 0; }

// Under Busy, before the pages are made writable: nobody may see new bytes under an old count.
void count_opened(uint32_t first, uint32_t n) {
    for (uint32_t p = first; p < first + n; ++p) pages[p].count.fetch_add(1, std::memory_order_seq_cst);
    openings.fetch_add(1, std::memory_order_seq_cst);
    g_closed.fetch_sub(n, std::memory_order_relaxed);
}

#if defined(_WIN32)
LONG CALLBACK on_exception(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r.NumberParameters < 2 || r.ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    return watch_fault(reinterpret_cast<const void*>(r.ExceptionInformation[1])) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#endif
}  // namespace

bool start_memory_watch(uint8_t* memory, uint32_t size, bool faults_come) {
    if (memory_size) return true;
    uint32_t page = 0;
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    page = info.dwPageSize;
    faults_come = true;
#else
    const long asked = sysconf(_SC_PAGESIZE);
    if (asked > 0) page = static_cast<uint32_t>(asked);
#endif
    unsigned shift = 0;
    while (shift < 17 && (1u << shift) != page) ++shift;
    if (!faults_come || shift < 12 || shift > 16 || size == 0 || size % page || reinterpret_cast<uintptr_t>(memory) % page || size >> shift > kMostPages) return false;
#if defined(_WIN32)
    static void* const handler = AddVectoredExceptionHandler(1, on_exception);
    if (!handler) return false;
#endif
    g_memory = memory, page_shift = shift, memory_size = size;
    g_calls_left = kCallsAFrame;
    return true;
}
bool memory_watched() { return memory_size != 0; }

uint64_t memory_stamp(uint32_t at, uint32_t size) {
    if (!memory_size || size == 0 || at >= memory_size || size > memory_size - at) return 0;
    const uint32_t first = at >> page_shift, end = ((at + size - 1) >> page_shift) + 1, frame = g_frame.load(std::memory_order_relaxed);
    // (Mostly the answer: one of them isn't left alone for long enough yet.)
    bool all = true;
    for (uint32_t p = first; p < end; ++p) {
        if (closed(pages[p])) continue;
        if (frame - pages[p].opened.load(std::memory_order_relaxed) < 1u << pages[p].wait.load(std::memory_order_relaxed)) return 0;
        all = false;
    }
    if (!all && g_calls_left.load(std::memory_order_relaxed) == 0) return 0;
    const Busy busy;
    uint64_t stamp = 0;
    for (uint32_t p = first; p < end;) {
        if (closed(pages[p])) {
            stamp += pages[p++].count.load(std::memory_order_relaxed);
            continue;
        }
        // Those in a row that are open, with one call.
        uint32_t to = p;
        while (to < end && !closed(pages[to]) && frame - pages[to].opened.load(std::memory_order_relaxed) >= 1u << pages[to].wait.load(std::memory_order_relaxed)) ++to;
        if (to == p || g_calls_left.load(std::memory_order_relaxed) == 0) return 0;  // (written to since it was looked at above)
        g_calls_left.fetch_sub(1, std::memory_order_relaxed), g_closes.fetch_add(1, std::memory_order_relaxed);
        if (!protect(p, to - p, false)) {
            (void)protect(p, to - p, true);
            g_calls_left.store(0, std::memory_order_relaxed);
            return 0;
        }
        g_closed.fetch_add(to - p, std::memory_order_relaxed);
        for (; p < to; ++p) {
            pages[p].opened.store(frame, std::memory_order_relaxed);  // (until it is opened: when it was closed)
            stamp += pages[p].count.fetch_add(1, std::memory_order_seq_cst) + 1;
        }
    }
    return stamp;
}

bool watch_fault(const void* address) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(address), base = reinterpret_cast<uintptr_t>(g_memory);
    if (!memory_size || at < base || at - base >= memory_size) return false;
    const uint32_t p = static_cast<uint32_t>((at - base) >> page_shift), frame = g_frame.load(std::memory_order_relaxed);
    const Busy busy;
    // Opened by another thread's write between this one's and now: it can go on. (All of this memory may be
    // written to, and only refused stores are asked about: rt::write_refused, on_exception.)
    if (!closed(pages[p])) return true;
    g_faults.fetch_add(1, std::memory_order_relaxed);
    // Data being loaded is written upwards: after the page before this one, those that follow come with it.
    uint32_t n = 1;
    if (p > 0 && !closed(pages[p - 1]) && pages[p - 1].opened.load(std::memory_order_relaxed) == frame)
        while (n < 32 && p + n < memory_size >> page_shift && closed(pages[p + n])) ++n;
    Page& hit = pages[p];
    const uint8_t wait = hit.wait.load(std::memory_order_relaxed);
    hit.wait.store(frame - hit.opened.load(std::memory_order_relaxed) >= kLongKept ? kFirstWait : std::min<uint8_t>(uint8_t(wait + 1), kLongestWait),
                   std::memory_order_relaxed);
    count_opened(p, n);
    for (uint32_t k = p; k < p + n; ++k) pages[k].opened.store(frame, std::memory_order_relaxed);
    if (protect(p, n, true)) return true;
    // (A system that can't split its record of the memory once more refuses part of a run: all of it, then.)
    for (uint32_t k = 0; k < memory_size >> page_shift; ++k)
        if (closed(pages[k])) count_opened(k, 1), pages[k].opened.store(frame, std::memory_order_relaxed);
    return protect(0, memory_size >> page_shift, true);
}

void open_memory(uint32_t at, uint32_t size) {
    if (!memory_size || size == 0 || at >= memory_size) return;
    const uint32_t end = ((std::min(memory_size, at + std::min(size, memory_size - at)) - 1) >> page_shift) + 1;
    const Busy busy;
    for (uint32_t p = at >> page_shift; p < end;) {
        uint32_t n = 0;
        while (p + n < end && closed(pages[p + n])) ++n;
        if (n) {
            count_opened(p, n);
            (void)protect(p, n, true);
            for (uint32_t k = p; k < p + n; ++k) pages[k].opened.store(g_frame.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        p += n + 1;
    }
}

void next_watch_frame() {
    g_frame.fetch_add(1, std::memory_order_relaxed);
    static uint64_t seen = 0;
    static uint32_t rest = 0;
    const uint64_t faults = g_faults.load(std::memory_order_relaxed);
    if (faults - seen >= kManyFaults) rest = kRestFrames;
    else if (rest) --rest;
    seen = faults;
    g_calls_left.store(rest ? 0 : kCallsAFrame, std::memory_order_relaxed);
}

WatchCounts watch_counts() { return {g_faults.load(std::memory_order_relaxed), g_closes.load(std::memory_order_relaxed), g_closed.load(std::memory_order_relaxed)}; }

}  // namespace mkdd
