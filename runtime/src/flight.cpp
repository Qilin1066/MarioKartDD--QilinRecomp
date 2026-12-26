// The flight recorder (flight.hpp).
#include "qilin/rt/flight.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/rt/fine_condition.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/thread.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#endif

namespace qilin::rt::flight {
namespace {

uint64_t now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
// The processor time this thread has had: cycles on Windows (its times in seconds move in steps of
// 15.6 ms there), nanoseconds elsewhere.
uint64_t cpu_now() {
#if defined(_WIN32)
    ULONG64 c = 0;
    return QueryThreadCycleTime(GetCurrentThread(), &c) ? uint64_t{c} : 0;
#else
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) return 0;
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
#endif
}
int32_t core_now() {
#if defined(_WIN32)
    PROCESSOR_NUMBER n{};
    GetCurrentProcessorNumberEx(&n);
    return n.Group * 64 + n.Number;
#elif defined(__linux__)
    return sched_getcpu();
#else
    return -1;
#endif
}
// What cpu_now counts in a nanosecond of running.
double cpu_per_ns() {
#if defined(_WIN32)
    // The most of a few short spins: one that another program cut into counts too few.
    static const double rate = [] {
        double best = 0;
        for (int i = 0; i < 8; ++i) {
            const uint64_t t0 = now_ns(), c0 = cpu_now();
            uint64_t t = t0;
            while (t - t0 < 200'000) t = now_ns();
            best = std::max(best, double(cpu_now() - c0) / double(t - t0));
        }
        return best > 0 ? best : 1.0;
    }();
    return rate;
#else
    return 1.0;
#endif
}

constexpr Stage kEnded{"ended", Kind::idle};
constexpr Stage kStarved{"its time had come, the system hadn't run it yet", Kind::starved};

struct Note {
    std::atomic<uint64_t> at{0}, cpu{0};
    std::atomic<const Stage*> stage{nullptr};
    std::atomic<int32_t> core{-1};  // the processor it was on
};
// More than a second of the busiest thread's.
constexpr size_t kNotes = 2048;
struct Ring {
    std::array<Note, kNotes> notes;
    std::atomic<uint64_t> head{0};  // notes written so far
    std::atomic<const char*> name{nullptr};
    std::atomic<bool> taken{false};
    std::atomic<uint32_t> id{0};  // the system's number of its thread (Windows)
    // The owner's alone:
    const Stage* doing = nullptr;
    uint64_t since = 0, idle = 0;  // when that began; the time spent idle before it
};
constexpr size_t kRings = 32;
std::array<std::atomic<Ring*>, kRings> g_rings{};  // (never freed: a thread may note as the program ends)
std::atomic<bool> g_on{false};
uint64_t g_limit_ns = 12'000'000;
uint64_t g_blocks_most = 12;  // written before it is one a minute

thread_local Ring* tl_ring = nullptr;
thread_local const char* tl_name = nullptr;

void put(Ring& r, const Stage& stage, uint64_t at, uint64_t cpu) {
    if (r.doing && r.doing->kind == Kind::idle) r.idle += at - r.since;
    r.doing = &stage, r.since = at;
    const uint64_t head = r.head.load(std::memory_order_relaxed);
    Note& n = r.notes[head % kNotes];
    n.at.store(at, std::memory_order_relaxed);
    n.cpu.store(cpu, std::memory_order_relaxed);
    n.stage.store(&stage, std::memory_order_relaxed);
    n.core.store(core_now(), std::memory_order_relaxed);
    r.head.store(head + 1, std::memory_order_release);
}
struct Keeper {  // gives the ring back as the thread ends
    Ring* ring = nullptr;
    ~Keeper() {
        if (!ring) return;
        put(*ring, kEnded, now_ns(), cpu_now());
        tl_ring = nullptr;
        ring->taken.store(false, std::memory_order_release);
    }
};
Ring* take_ring() {
    thread_local Keeper keeper;
    if (keeper.ring) return nullptr;  // (after the thread's end began)
    for (std::atomic<Ring*>& slot : g_rings) {
        Ring* r = slot.load(std::memory_order_acquire);
        if (!r) {
            Ring* made = new (std::nothrow) Ring;
            if (!made) return nullptr;
            if (slot.compare_exchange_strong(r, made, std::memory_order_acq_rel)) r = made;
            else delete made;  // (another thread's, just now: r is that one)
        }
        bool taken = false;
        if (r->taken.compare_exchange_strong(taken, true, std::memory_order_acq_rel)) {
            r->name.store(tl_name, std::memory_order_relaxed);
            r->doing = nullptr, r->since = 0, r->idle = 0;
#if defined(_WIN32)
            r->id.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
            keeper.ring = tl_ring = r;
            return r;
        }
    }
    return nullptr;
}
Ring* ring() {
    if (!g_on.load(std::memory_order_relaxed)) return nullptr;
    return tl_ring ? tl_ring : take_ring();
}

struct Counter {
    const char* what;
    const std::atomic<uint64_t>* number;
    uint64_t scale;
};
constexpr size_t kCounters = 4;
std::array<Counter, kCounters> g_counters{};
size_t g_counters_used = 0;
uint64_t (*g_faults)() = nullptr;

struct Late {
    const char* what = nullptr;
    const Ring* ring = nullptr;
    uint64_t from = 0, to = 0, period = 0, faults = 0;
    std::array<uint64_t, kCounters> counts{};
};
// The one block asked for and not yet written; more meanwhile are only counted. (Never destroyed: their
// users are detached threads.)
std::mutex& g_ask_lock = *new std::mutex;
FineCondition& g_ask_cv = *new FineCondition;  // (its waits may be of 5 ms: std's spins through the last one on libc++ for Windows)
bool g_asked = false;
Late g_late;
uint64_t g_late_count = 0, g_late_unwritten = 0;
std::atomic<void (*)(const char*)> g_writer{nullptr};

// ---- what the system says of a thread that stands still

// The pages this program had to have read from the disk so far, each with a thread of its waiting (Windows
// doesn't tell a program's cheaply: a few milliseconds, so once a block), and with it what `ids` are at.
struct SystemView {
    struct Thread {
        uint32_t id = 0, state = 0, reason = 0, switches = 0;
        int32_t priority = 0, base = 0;
    };
    bool known = false;
    uint64_t disk_pages = 0;
    std::vector<Thread> threads;
};
SystemView look_at_system() {
    SystemView view;
#if defined(_WIN64)
    // SystemProcessInformation: a record a process, its threads' behind it (the fields used here have lain so since Windows 7).
    using Query = LONG(NTAPI*)(int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
    if (!query) return view;
    static std::vector<uint64_t> room(1u << 17);  // (the recorder's thread alone)
    ULONG used = 0;
    LONG status = -1;
    for (int tries = 0; tries < 4; ++tries) {
        status = query(5, room.data(), static_cast<ULONG>(room.size() * sizeof(uint64_t)), &used);
        if (status != static_cast<LONG>(0xC0000004)) break;  // (too small)
        room.resize(room.size() * 2);
    }
    if (status < 0) return view;
    const auto* const all = reinterpret_cast<const uint8_t*>(room.data());
    const auto u32 = [&](size_t at) { uint32_t v = 0; std::memcpy(&v, all + at, 4); return v; };
    const auto u64 = [&](size_t at) { uint64_t v = 0; std::memcpy(&v, all + at, 8); return v; };
    for (size_t at = 0; at + 256 <= used;) {
        if (u64(at + 80) == GetCurrentProcessId()) {
            view.known = true, view.disk_pages = u32(at + 16);
            const size_t n = u32(at + 4);
            for (size_t i = 0; i < n && at + 256 + 80 * (i + 1) <= used; ++i) {
                const size_t t = at + 256 + 80 * i;
                view.threads.push_back({static_cast<uint32_t>(u64(t + 48)), u32(t + 68), u32(t + 72), u32(t + 64), static_cast<int32_t>(u32(t + 56)), static_cast<int32_t>(u32(t + 60))});
            }
            break;
        }
        const size_t next = u32(at);
        if (!next) break;
        at += next;
    }
#elif !defined(_WIN32)
    rusage u{};
    if (getrusage(RUSAGE_SELF, &u) == 0) view.known = true, view.disk_pages = static_cast<uint64_t>(u.ru_majflt);
#endif
    return view;
}
// With MKDD_FLIGHT set by hand a thread at work that notes nothing for 15 ms is looked at while it stands there.
struct Look {
    const Ring* ring;
    uint64_t note, at;  // the ring's head then; when
    SystemView::Thread thread;
};
std::vector<Look> g_looks;  // (the recorder's thread alone; the last few)
bool g_look = false;
const char* state_name(const SystemView::Thread& t) {
    if (t.state == 2) return "running";
    if (t.state == 1 || t.state == 3 || t.state == 7) return "ready to run, waiting for a processor";
    if (t.state != 5) return "between two states";
    switch (t.reason) {
    case 2: case 9: case 18: case 39: return "waiting for a page of memory from the disk";
    case 1: case 8: return "waiting for free memory";
    case 4: case 11: return "asleep";
    case 5: case 12: return "suspended by a tool";
    case 6: case 13: return "waiting for an object (an event, a timer, a thread)";
    case 21: case 37: return "waiting for a lock of the program";
    case 24: return "held by a limit on processor time";
    case 27: case 28: case 29: case 34: case 35: case 36: return "waiting for a lock of the system";
    case 30: case 31: case 32: case 33: case 38: return "put aside for another thread";
    default: return "waiting in the system";
    }
}
void look_at_stuck() {
    const uint64_t now = now_ns();
    bool any = false;
    std::array<uint64_t, kRings> stuck{};
    for (size_t i = 0; i < kRings; ++i) {
        const Ring* r = g_rings[i].load(std::memory_order_acquire);
        if (!r || !r->taken.load(std::memory_order_relaxed)) continue;
        const uint64_t head = r->head.load(std::memory_order_acquire);
        if (!head) continue;
        const Note& n = r->notes[(head - 1) % kNotes];
        const Stage* const s = n.stage.load(std::memory_order_relaxed);
        const uint64_t at = n.at.load(std::memory_order_relaxed);
        if (!s || s->kind != Kind::work || now < at + 15'000'000) continue;
        // (Three looks at one stay.)
        if (std::count_if(g_looks.begin(), g_looks.end(), [&](const Look& l) { return l.ring == r && l.note == head; }) >= 3) continue;
        stuck[i] = head, any = true;
    }
    if (!any) return;
    const SystemView view = look_at_system();
    for (size_t i = 0; i < kRings; ++i) {
        if (!stuck[i]) continue;
        const Ring* const r = g_rings[i].load(std::memory_order_relaxed);
        for (const SystemView::Thread& t : view.threads)
            if (t.id == r->id.load(std::memory_order_relaxed)) g_looks.push_back({r, stuck[i], now, t});
    }
    if (g_looks.size() > 64) g_looks.erase(g_looks.begin(), g_looks.end() - 64);
}

// ---- the block

struct Span {
    const Stage* stage;
    uint64_t at, to;
    double ran_ms;  // < 0: not known (it was still at it)
    int32_t core, core_after;  // the processor it began on, and the next thing's (-1: not known)
    double ms() const { return double(to - at) / 1e6; }
};
// What a thread did between two moments, its spans cut to them (the processor's time in proportion).
std::vector<Span> spans_of(const Ring& r, uint64_t from, uint64_t to, bool& whole) {
    struct Copy {
        uint64_t at, cpu;
        const Stage* stage;
        int32_t core;
    };
    const uint64_t head = r.head.load(std::memory_order_acquire);
    const uint64_t first = head > kNotes ? head - kNotes : 0;
    std::vector<Copy> notes;
    notes.reserve(size_t(head - first));
    for (uint64_t i = first; i < head; ++i) {
        const Note& n = r.notes[i % kNotes];
        notes.push_back({n.at.load(std::memory_order_relaxed), n.cpu.load(std::memory_order_relaxed), n.stage.load(std::memory_order_relaxed), n.core.load(std::memory_order_relaxed)});
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    // Those the thread wrote over meanwhile (and a few more: its writes may be seen out of order) go.
    const uint64_t after = r.head.load(std::memory_order_relaxed) + 8;
    if (after > first + kNotes) notes.erase(notes.begin(), notes.begin() + std::ptrdiff_t(std::min<uint64_t>(notes.size(), after - kNotes - first)));
    whole = first == 0 || (!notes.empty() && notes.front().at <= from);
    std::vector<Span> spans;
    const double per_ms = cpu_per_ns() * 1e6;
    for (size_t i = 0; i < notes.size(); ++i) {
        const bool open = i + 1 == notes.size();
        const uint64_t end = open ? to : notes[i + 1].at;
        if (!notes[i].stage || end <= from || notes[i].at >= to || end <= notes[i].at) continue;
        Span s{notes[i].stage, std::max(from, notes[i].at), std::min(to, end), -1.0, notes[i].core, open ? -1 : notes[i + 1].core};
        if (!open) {
            // At least what is left when all the time without the processor falls inside the cut.
            const double ran = double(notes[i + 1].cpu - notes[i].cpu) / per_ms, all = double(end - notes[i].at) / 1e6;
            s.ran_ms = std::min(s.ms(), all > 0 ? ran * s.ms() / all : 0.0);
        }
        spans.push_back(s);
    }
    return spans;
}
struct Sum {
    double ran = 0, off = 0, starved = 0, wait = 0, test = 0, idle = 0, background = 0;
    const Span* longest_work = nullptr;
    const Stage* waited_for = nullptr;
};
Sum sum_of(const std::vector<Span>& spans) {
    Sum t;
    std::vector<std::pair<const Stage*, double>> waits;
    double most = 0;
    for (const Span& s : spans) {
        switch (s.stage->kind) {
        case Kind::work: {
            const double ran = s.ran_ms < 0 ? s.ms() : s.ran_ms;
            t.ran += ran, t.off += s.ms() - ran;
            if (!t.longest_work || s.ms() > t.longest_work->ms()) t.longest_work = &s;
            break;
        }
        case Kind::background: t.background += s.ms(); break;
        case Kind::idle: t.idle += s.ms(); break;
        case Kind::starved: t.starved += s.ms(); break;
        case Kind::test: t.test += s.ms(); break;
        case Kind::wait: {
            t.wait += s.ms();
            auto it = std::find_if(waits.begin(), waits.end(), [&](const auto& w) { return w.first == s.stage; });
            if (it == waits.end()) it = waits.insert(waits.end(), {s.stage, 0.0});
            it->second += s.ms();
            if (it->second > most) most = it->second, t.waited_for = s.stage;
            break;
        }
        }
    }
    return t;
}

// How busy the whole computer and this program were between two looks.
struct Load {
    uint64_t at = 0;
    double busy = 0, all = 0, ours = 0;  // seconds, or ticks of one length
};
Load load_now() {
    Load l;
    l.at = now_ns();
#if defined(_WIN32)
    FILETIME idle{}, kernel{}, user{}, made{}, ended{}, k{}, u{};
    const auto t = [](const FILETIME& f) { return double(uint64_t{f.dwHighDateTime} << 32 | f.dwLowDateTime); };
    if (GetSystemTimes(&idle, &kernel, &user)) l.all = t(kernel) + t(user), l.busy = l.all - t(idle);
    if (GetProcessTimes(GetCurrentProcess(), &made, &ended, &k, &u)) l.ours = t(k) + t(u);
#elif defined(__APPLE__)
    host_cpu_load_info_data_t info{};
    mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
    static const mach_port_t computer = mach_host_self();  // (each call takes another reference to it)
    if (host_statistics(computer, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&info), &n) == KERN_SUCCESS) {
        for (const natural_t ticks : info.cpu_ticks) l.all += double(ticks);
        l.busy = l.all - double(info.cpu_ticks[CPU_STATE_IDLE]);
    }
#else
    if (std::FILE* f = std::fopen("/proc/stat", "r")) {  // (Android refuses it: no share is given then)
        unsigned long long v[8] = {};
        if (std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8) {
            for (const unsigned long long ticks : v) l.all += double(ticks);
            l.busy = l.all - double(v[3]) - double(v[4]);
        }
        std::fclose(f);
    }
#endif
#if !defined(_WIN32)
    rusage u{};
    if (l.all > 0 && getrusage(RUSAGE_SELF, &u) == 0)  // (in the ticks above: hundredths of a second)
        l.ours = (double(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + double(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6) * 100.0;
#endif
    return l;
}

void add(std::string& s, const char* format, ...) QILIN_PRINTF(2, 3);
void add(std::string& s, const char* format, ...) {
    char line[400];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n > 0) s.append(line, std::min<size_t>(size_t(n), sizeof line - 1));
}
std::string short_name(const Ring& r) {
    const char* name = r.name.load(std::memory_order_relaxed);
    if (!name) return "a thread";
    const char* bracket = std::strstr(name, " (");
    return bracket ? std::string(name, bracket) : std::string(name);
}

std::string block(const Late& late, const Load& was, const Load& is, uint64_t number, uint64_t unwritten, const std::string& disk) {
    std::string out;
    const double gap = double(late.to - late.from) / 1e6;
    add(out, "stutter: %s: one came %.0f ms after the one before, %.0f ms late (late ones so far: %llu", late.what, gap,
        gap - double(late.period) / 1e6, static_cast<unsigned long long>(number));
    if (unwritten) add(out, ", %llu of them since the last block", static_cast<unsigned long long>(unwritten));
    out += ")\n";

    bool whole = true;
    const std::vector<Span> own = spans_of(*late.ring, late.from, late.to, whole);
    const Sum t = sum_of(own);
    const std::string name = short_name(*late.ring);
    // Whether the system held other threads of ours off in that time as well.
    double others_off = 0, others_test = 0;
    const char* tool = nullptr;
    std::string lines, resting;
    for (const std::atomic<Ring*>& slot : g_rings) {
        const Ring* r = slot.load(std::memory_order_acquire);
        if (!r) continue;
        bool all = true;
        std::vector<Span> spans = spans_of(*r, late.from, late.to, all);
        if (spans.empty()) continue;
        const Sum s = sum_of(spans);
        if (r != late.ring) others_off = std::max(others_off, s.off + s.starved);
        for (const Span& p : spans)
            if (p.stage->kind == Kind::test && p.ms() > others_test) others_test = p.ms(), tool = p.stage->what;
        if (s.ran + s.off + s.wait + s.starved + s.test + s.background < 0.5) {
            resting += resting.empty() ? "" : ", ";
            resting += short_name(*r);
            continue;
        }
        add(lines, "    %s: worked %.1f ms (had a processor for %.1f), waited for others %.1f, idle %.1f%s", short_name(*r).c_str(), s.ran + s.off + s.test,
            s.ran, s.wait, s.idle, all ? "" : " (its notes don't reach back all the way)");
        if (s.background > 0) add(lines, ", in the background %.1f", s.background);
        if (s.starved > 0) add(lines, ", due and not run %.1f", s.starved);
        // Its longest, in the order they came.
        std::vector<const Span*> longest;
        for (const Span& p : spans)
            if (p.ms() >= 2.0 && p.stage->kind != Kind::idle) longest.push_back(&p);
        std::stable_sort(longest.begin(), longest.end(), [](const Span* a, const Span* b) { return a->ms() > b->ms(); });
        if (longest.size() > 5) longest.resize(5);
        std::sort(longest.begin(), longest.end(), [](const Span* a, const Span* b) { return a->at < b->at; });
        for (size_t i = 0; i < longest.size(); ++i) {
            const Span& p = *longest[i];
            add(lines, "%s %+.1f ms: %s%s, %.1f ms", i ? ";" : ". At", (double(p.at) - double(late.from)) / 1e6, p.stage->kind == Kind::test ? "TEST TOOL: " : "",
                p.stage->what, p.ms());
            if ((p.stage->kind == Kind::work || p.stage->kind == Kind::background) && p.ran_ms >= 0) {
                add(lines, " (ran %.1f", p.ran_ms);
                if (p.core >= 0 && p.core_after >= 0) add(lines, p.core == p.core_after ? ", processor %d" : ", processor %d, then %d", p.core, p.core_after);
                lines += ')';
            }
        }
        lines += '\n';
    }

    const double all = is.all - was.all;
    const double busy = all > 0 ? (is.busy - was.busy) / all * 100.0 : -1, ours = all > 0 ? (is.ours - was.ours) / all * 100.0 : -1;
    const double system = t.off + t.starved;
    const double most = std::max({t.ran, system, t.wait, t.test});
    out += "  why: ";
    if (own.empty()) {
        add(out, "not known: %s left no notes of it", name.c_str());
    } else if (most == t.test) {
        add(out, "a development tool on %s, not the game (%.0f ms)", name.c_str(), t.test);
    } else if (most == t.wait) {
        add(out, "%s was held up for %.0f ms, most of it: %s", name.c_str(), t.wait, t.waited_for ? t.waited_for->what : "?");
    } else if (most == t.ran) {
        add(out, "our own work: %s had a processor for %.0f of the %.0f ms, most of it at: %s", name.c_str(), t.ran, gap,
            t.longest_work ? t.longest_work->stage->what : "?");
    } else if (others_off >= 5.0) {
        add(out, "the system: it didn't run %s for %.0f of the %.0f ms, nor another thread of ours for %.0f (other programs, or the computer itself, had the processors)",
            name.c_str(), system, gap, others_off);
    } else {
        add(out, "the system: %s was at work and stood still for %.0f of the %.0f ms, while our other threads ran on time (a page fetched from the disk, "
                 "a lock, the driver, or one processor taken)",
            name.c_str(), system, gap);
    }
    out += '\n';
    if (tool && most != t.test) add(out, "  a development tool was at work meanwhile, which no player has: %s (%.0f ms)\n", tool, others_test);
    out += lines;
    for (const Look& l : g_looks)
        if (l.at >= late.from && l.at <= late.to)
            add(out, "    seen at %+.1f ms: %s %s (priority %d, its own %d, state %u, reason %u)\n", (double(l.at) - double(late.from)) / 1e6, short_name(*l.ring).c_str(),
                state_name(l.thread), l.thread.priority, l.thread.base, l.thread.state, l.thread.reason);
    if (!resting.empty()) add(out, "    idle throughout: %s\n", resting.c_str());
    out += "    ";
    if (busy >= 0) add(out, "the computer's processors %.0f%% busy, %.0f%% of them with this program (over the last %.1f s)", busy, ours, double(is.at - was.at) / 1e9);
    const char* between = busy >= 0 ? "; in that time " : "in that time ";
    if (g_faults) add(out, "%s%llu page faults", std::exchange(between, ", "), static_cast<unsigned long long>(late.faults));
    for (size_t i = 0; i < g_counters_used; ++i)
        add(out, "%s%llu %s", std::exchange(between, ", "), static_cast<unsigned long long>(late.counts[i] / g_counters[i].scale), g_counters[i].what);
    out += disk;
    return out;
}

void write_blocks() {
    set_thread_role("the flight recorder");
    Load was = load_now(), is = was;
    SystemView seen = look_at_system();
    uint64_t seen_at = is.at, written = 0;
    auto last = std::chrono::steady_clock::time_point{};
    for (;;) {
        Late late;
        uint64_t number = 0, unwritten = 0;
        {
            std::unique_lock l(g_ask_lock);
            const bool asked = g_ask_cv.wait_for(l, std::chrono::milliseconds(g_look ? 5 : 1000), [] { return g_asked; });
            if (!asked) {
                l.unlock();
                if (now_ns() - is.at >= 900'000'000) was = std::exchange(is, load_now());
                if (g_look) look_at_stuck();
                continue;
            }
            // So many, then one a minute: a computer that is never fast enough doesn't fill the log.
            const auto now = std::chrono::steady_clock::now();
            if (written >= g_blocks_most && now - last < std::chrono::minutes(1)) {
                g_asked = false;
                ++g_late_unwritten;
                continue;
            }
            last = now, ++written;
            late = g_late, number = g_late_count, unwritten = std::exchange(g_late_unwritten, 0);
        }
        // The other threads end what they were at.
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const Load now = load_now();
        std::string text;
        try {
            // (Over a tenth of a second at the least: the system's counts move in steps of 10 to 16 ms.)
            SystemView view = look_at_system();
            std::string disk;
            if (view.known && seen.known)
                add(disk, "; %llu pages read from the disk with a thread waiting since the last block or the start, %.1f s ago",
                    static_cast<unsigned long long>(view.disk_pages - std::min(view.disk_pages, seen.disk_pages)), double(now.at - seen_at) / 1e9);
            seen = std::move(view), seen_at = now.at;
            text = block(late, now.at - is.at > 100'000'000 ? is : was, now, number, unwritten, disk);
        } catch (const std::bad_alloc&) {}
        if (!text.empty()) {
            if (const auto to = g_writer.load(std::memory_order_acquire)) to(text.c_str());
            else {
                // A line at a time (each is stamped and bounded).
                for (size_t at = 0; at < text.size();) {
                    const size_t end = std::min(text.find('\n', at), text.size());
                    log("%s", text.substr(at, end - at).c_str());
                    at = end + 1;
                }
            }
        }
        const std::lock_guard l(g_ask_lock);
        g_asked = false;
    }
}

}  // namespace

void begin_at(const Stage& stage, uint64_t at_ns) {
    Ring* const r = ring();
    if (!r || r->doing == &stage) return;
    put(*r, stage, std::max(at_ns, r->since), cpu_now());
}
void begin(const Stage& stage) {
    Ring* const r = ring();
    if (!r || r->doing == &stage) return;
    put(*r, stage, now_ns(), cpu_now());
}
Scope::Scope(const Stage& stage) : before_(nullptr) {
    Ring* const r = ring();
    if (!r) return;
    before_ = r->doing;
    if (before_ != &stage) put(*r, stage, now_ns(), cpu_now());
}
Scope::~Scope() {
    if (before_) begin(*before_);
}
void woke(uint64_t due_ns) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    if (now_ns() > due_ns + 2'000'000) begin_at(kStarved, due_ns);
}

void count(const char* what, const std::atomic<uint64_t>& number, uint64_t scale) {
    if (g_counters_used < kCounters) g_counters[g_counters_used++] = {what, &number, std::max<uint64_t>(1, scale)};
}
void count_faults(uint64_t (*faults)()) { g_faults = faults; }

void Pictures::came(uint64_t period_ns) {
    Ring* const r = ring();
    if (!r) return;
    const uint64_t now = std::max(now_ns(), r->since);
    if (r->doing) put(*r, *r->doing, now, cpu_now());  // (a cut in what it is at: its processor time up to here is then known)
    const uint64_t idle = r->idle + (r->doing && r->doing->kind == Kind::idle ? now - r->since : 0);
    const uint64_t faults = g_faults ? g_faults() : 0;
    uint64_t counts[kCounters] = {};
    for (size_t i = 0; i < g_counters_used; ++i) counts[i] = g_counters[i].number->load(std::memory_order_relaxed);
    const uint64_t gap = now - last_, late = gap > period_ns ? gap - period_ns : 0;
    // Ours only if the thread was held or at work for at least as long as the picture is late: a pause of
    // the game's own (a change of scene, half its frame rate) it spends idle. (Ten seconds: a computer
    // that slept.)
    if (last_ && late >= g_limit_ns && gap < 10'000'000'000ull && gap - std::min(gap, idle - idle_) >= late) {
        const std::lock_guard l(g_ask_lock);
        ++g_late_count;
        if (g_asked) {
            ++g_late_unwritten;
        } else {
            g_late.what = what_, g_late.ring = r, g_late.from = last_, g_late.to = now, g_late.period = period_ns;
            g_late.faults = faults - faults_;
            for (size_t i = 0; i < kCounters; ++i) g_late.counts[i] = counts[i] - counts_[i];
            g_asked = true;
            g_ask_cv.notify_one();
        }
    }
    last_ = now, idle_ = idle, faults_ = faults;
    std::copy(std::begin(counts), std::end(counts), std::begin(counts_));
}

void start() {
    static bool started = false;
    if (started) return;
    if (const char* e = std::getenv("MKDD_FLIGHT"); e && *e) {
        const double ms = std::atof(e);
        if (ms <= 0) return;
        g_limit_ns = static_cast<uint64_t>(std::min(ms, 5000.0) * 1e6);
        g_look = true;
        g_blocks_most = 500;  // (somebody is looking for something)
    }
    try {
        start_thread(write_blocks).detach();
        started = true;
        g_on.store(true, std::memory_order_relaxed);
    } catch (const std::system_error&) {}  // (it only watches)
}
bool on() { return g_on.load(std::memory_order_relaxed); }
void set_writer(void (*to)(const char* block)) { g_writer.store(to, std::memory_order_release); }
void name_thread(const char* role) {
    tl_name = role;
    if (tl_ring) tl_ring->name.store(role, std::memory_order_relaxed);
}

}  // namespace qilin::rt::flight
