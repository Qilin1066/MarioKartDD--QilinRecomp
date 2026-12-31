// The guest machine: memory, dispatcher, replacement registry, fatal errors.
// Runtime code: no std::format (macOS 10.15, see CMakeLists.txt).
#include "qilin/rt/system.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/writes_under_way.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/rt/memory.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace qilin::rt {
namespace {

std::atomic<std::FILE*> g_log_file{nullptr};
thread_local Cpu* tl_cpu = nullptr;
thread_local const char* tl_role = nullptr;  // set_thread_role
std::string g_log_path;
std::atomic<const char*> g_build{nullptr};  // set_build: g_build_text, once written
char g_build_text[256];
// The log file stops taking ordinary lines at 64 MiB (said there once), so that a message repeated
// without end can't fill the disk; a fatal error or a crash is still written (tl_last_words).
constexpr uint64_t kLogMost = uint64_t{64} << 20;
std::atomic<uint64_t> g_log_bytes{0};
thread_local bool tl_last_words = false;

// The log's two outlets, each written by a thread of its own (Sink). A line was written and flushed
// to stderr and to the log file by the thread that said it: the main thread's five-second report,
// the GPU thread's and the game's own lines all waited for the console, which is slow to take text
// (the Play .bat files' window), and stopped dead while a selection was being made in it (Windows'
// QuickEdit holds every write until it ends). Now a line is queued and the caller goes on.
// A console that stops taking text drops lines past 1 MiB queued (the log file has them, and the
// console is told how many); a log file falling 8 MiB behind holds the callers back, so the file
// stays whole. A fatal error's and a crash's last words wait for what was queued (a second for
// each outlet at most), then are written straight out; flush_log waits likewise before an exit.
// Without a thread to be had, the lines are written by whoever says them, as before.
class Sink {
public:
    Sink(bool is_file, size_t most) : file_(is_file), most_(most) {}

    // False: it couldn't be queued (no thread): the caller writes it.
    bool put(const char* text, size_t length) {
        std::unique_lock l(lock_);
        if (!started_) {
            try {
                std::thread([this] { loop(); }).detach();
            } catch (const std::exception&) {  // (no thread, or no memory for one)
                return false;  // (asked for again at the next line)
            }
            started_ = true;
        }
        if (pending_.size() + length > most_) {
            if (!file_) {
                ++dropped_;
                return true;
            }
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);  // (a disk that stopped: on, past the limit)
            room_.wait_until(l, until, [&] { return pending_.size() + length <= most_; });
        }
        try {
            pending_.append(text, length);
        } catch (const std::bad_alloc&) {
            return false;
        }
        ++queued_;
        l.unlock();
        work_.notify_one();
        return true;
    }
    // Wait until what was queued before this call is written, up to `most`. Never blocks on the
    // lock for long (a crash's handler may run while a thread holds it): tried, then given up.
    void drain(std::chrono::milliseconds most) {
        const auto until = std::chrono::steady_clock::now() + most;
        uint64_t target = 0;
        for (;;) {
            if (std::unique_lock l(lock_, std::try_to_lock); l.owns_lock()) {
                target = queued_;
                break;
            }
            if (std::chrono::steady_clock::now() >= until) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (written_.load(std::memory_order_acquire) < target && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

private:
    void loop() {
        std::string out;
        for (;;) {
            uint64_t upto = 0;
            size_t dropped = 0;
            {
                std::unique_lock l(lock_);
                work_.wait(l, [&] { return !pending_.empty() || dropped_ != 0; });
                out.swap(pending_);
                pending_.clear();
                upto = queued_;
                dropped = std::exchange(dropped_, size_t{0});
            }
            room_.notify_all();
            if (std::FILE* f = file_ ? g_log_file.load(std::memory_order_acquire) : stderr) {
                std::fputs(out.c_str(), f);
                if (dropped) std::fprintf(f, "(%zu lines not shown here while this window wasn't taking text: they are in the log file)\n", dropped);
                std::fflush(f);
            }
            out.clear();
            written_.store(upto, std::memory_order_release);
        }
    }
    const bool file_;
    const size_t most_;
    std::mutex lock_;
    std::condition_variable work_, room_;
    std::string pending_;
    uint64_t queued_ = 0;  // lines queued in all (under lock_)
    size_t dropped_ = 0;   // lines the console was too far behind for (under lock_)
    bool started_ = false;
    std::atomic<uint64_t> written_{0};  // queued_ as of the last write
};
// Made at their first line, whichever file's start-up says it, and never destroyed: their threads are
// detached and may be writing at exit.
Sink& console_sink() {
    alignas(Sink) static unsigned char room[sizeof(Sink)];  // (not `new`: the first line may be a crash for want of memory)
    static Sink& sink = *::new (static_cast<void*>(room)) Sink(false, size_t{1} << 20);
    return sink;
}
Sink& file_sink() {
    alignas(Sink) static unsigned char room[sizeof(Sink)];
    static Sink& sink = *::new (static_cast<void*>(room)) Sink(true, size_t{8} << 20);
    return sink;
}
// Ordinary lines queued, or written at once (QILIN_LOG_DIRECT=1).
bool log_direct() {
    static const bool direct = [] {
        const char* e = std::getenv("QILIN_LOG_DIRECT");
        return e && *e && *e != '0';
    }();
    return direct;
}
// This thread's last words from here on: what was queued is written first, so they come after it.
void begin_last_words() {
    if (std::exchange(tl_last_words, true)) return;
    console_sink().drain(std::chrono::milliseconds(1000));
    file_sink().drain(std::chrono::milliseconds(1000));
}

// One line (or more) to stderr and the log file.
void vemit(const char* format, va_list args) {
    char small[1024];
    va_list again;
    va_copy(again, args);
    const int n = std::vsnprintf(small, sizeof small, format, args);
    std::string big;
    const char* text = small;
    if (n >= static_cast<int>(sizeof small)) {
        try {
            big.resize(static_cast<size_t>(n) + 1);
            std::vsnprintf(big.data(), big.size(), format, again);
            text = big.c_str();
        } catch (const std::bad_alloc&) {
            constexpr char tail[] = " ...[truncated]\n";
            std::memcpy(small + sizeof small - sizeof tail, tail, sizeof tail);
        }
    }
    va_end(again);
    if (n < 0) text = format;
    const size_t length = std::strlen(text);
    const bool now = tl_last_words || log_direct();
    if (!now) {  // (a program that returns from main or calls exit writes what is queued first)
        static const bool at_exit = [] { return std::atexit([] { flush_log(); }) == 0; }();
        (void)at_exit;
    }
    if (now || !console_sink().put(text, length)) std::fputs(text, stderr);
#if defined(__ANDROID__)
    // An app's stderr goes nowhere on Android: the log's lines go to logcat as well, which the
    // app's troubleshooting log takes, so what was said before mkdd.log opened (or where it can't
    // be written) and the last words of a crash are still there. (liblog: the app links it.)
    __android_log_write(tl_last_words ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "mkdd", text);
#endif
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) {
        const uint64_t before = g_log_bytes.fetch_add(length, std::memory_order_relaxed);
        const char* const line = before + length <= kLogMost || tl_last_words ? text
                                 : before <= kLogMost
                                     ? "(the log has reached 64 MiB: what follows is only on stderr, but for a fatal error or a crash)\n"
                                     : nullptr;
        if (line && (now || !file_sink().put(line, std::strlen(line)))) std::fputs(line, f);
    }
}
void emit(const char* format, ...) QILIN_PRINTF(1, 2);
void emit(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vemit(format, args);
    va_end(args);
}
void flush_all() {
    if (!tl_last_words && !log_direct()) return;  // (queued lines: their threads flush them)
    std::fflush(stderr);
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) std::fflush(f);
}

constexpr uint32_t kMem1 = 0x80000000u, kMem1Size = 24u << 20;
constexpr uint32_t kLockedCache = 0xE0000000u, kLockedCacheSize = 16u << 10;
static_assert(kMem1Size == 0x01800000u && kLockedCache == 0xE0000000u && kLockedCacheSize == 0x4000u,
              "cpu.hpp's plain_memory has these places too");

struct Registered {
    uint32_t address;
    const char* name;
    Replacement fn;
};

struct State {
    GuestMemory memory;
    Program program;
    std::vector<Registered> registered;  // sorted by address
    // Where each is in it, by a hash of its address (index_of): a call into a replacement is made
    // tens of thousands of times a frame, and each searched the sorted list by halves, eight or
    // nine steps the processor can't foresee.
    std::vector<uint64_t> registered_at;  // address << 32 | (index + 1); 0: empty
    uint32_t registered_mask = 0;
    bool trace = false;  // MKDD_TRACE=1: log every call into a replacement
    MmioRead mmio_read = nullptr;
    MmioWrite mmio_write = nullptr;
};
State* g = nullptr;
uint64_t* g_calls = nullptr;  // call(): the functions by address
uint32_t g_call_mask = 0;
void list_calls(std::span<const FunctionEntry> functions);

void vreport(Cpu* c, const char* format, va_list args);

// The uncached mirror of MEM1 is the same memory, and the locked cache is
// 16 KB of memory of its own; hardware registers (the GameCube's, at
// 0xCC000000-0xCC008FFF) go to the MMIO handlers; anything else stops the
// runtime.
uint8_t* slow_ptr(Cpu& c, uint32_t a, unsigned size) {
    const uint64_t end = uint64_t{a} + size;
    if (a >= 0xC0000000u && end <= 0xC0000000u + kMem1Size)
        return c.mem + (a - 0x40000000u);
    if (a >= kLockedCache && end <= kLockedCache + kLockedCacheSize) return c.mem + a;
    return nullptr;
}
bool is_hardware(uint32_t a) { return a >= 0xCC000000u && a < 0xCC009000u; }
// The EFB's colour and depth, which the CPU reads and writes pixel by pixel (GXPeekARGB, GXPokeZ): the MMIO handlers' too.
bool is_efb(uint32_t a) { return a - 0xC8000000u < 0x00800000u; }
uint32_t on_read(Cpu& c, uint32_t a, unsigned size) {
    if (is_hardware(a) && g->mmio_read) [[likely]] return g->mmio_read(c, a, size);  // (no memory lies there)
    if (const uint8_t* p = slow_ptr(c, a, size))
        return size == 1 ? p[0] : size == 2 ? uint32_t{p[0]} << 8 | p[1] : uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
    if (is_efb(a) && g->mmio_read) return g->mmio_read(c, a, size);
    fatal(&c, "load of %u bytes from %08X: nothing is there", size, a);
}
void on_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if (is_hardware(a) && g->mmio_write) [[likely]] return g->mmio_write(c, a, v, size);
    if (uint8_t* p = slow_ptr(c, a, size)) {
        for (unsigned i = 0; i < size; ++i) p[i] = static_cast<uint8_t>(v >> (8 * (size - 1 - i)));
        return;
    }
    if (is_efb(a) && g->mmio_write) return g->mmio_write(c, a, v, size);
    fatal(&c, "store of %u bytes (%08X) to %08X: nothing is there", size, v, a);
}
void on_call(Cpu& c, uint32_t target) { call(c, target); }
void on_trap(Cpu& c, uint32_t pc, const char* why) { fatal(&c, "guest trap at %08X: %s", pc, why); }
uint32_t replaced_slot(uint32_t address) { return (address * 0x9E3779B1u) >> 16; }
const Registered* registered_at(uint32_t address) {
    if (g->registered_at.empty()) return nullptr;
    for (uint32_t i = replaced_slot(address);; ++i) {  // (at most a quarter full: an empty place ends it)
        const uint64_t e = g->registered_at[i & g->registered_mask];
        if (uint32_t(e >> 32) == address) [[likely]] return &g->registered[uint32_t(e) - 1];
        if (!e) return nullptr;
    }
}
void on_replaced(Cpu& c, uint32_t f) {
    if (const Registered* const r = registered_at(f)) [[likely]] {
        if (g->trace) [[unlikely]]
            emit("trace: %s (r3=%08X r4=%08X) from %08X\n", r->name, c.r[3], c.r[4], c.lr);
        r->fn(c);
        return;
    }
    const auto& rep = g->program.replaced;
    const auto e = std::lower_bound(rep.begin(), rep.end(), f, [](const ReplacedEntry& r, uint32_t a) { return r.address < a; });
    if (e != rep.end() && e->address == f && e->dropped)
        fatal(&c, "dropped code was called: %08X (%s), called from %08X", f, e->library, c.lr);
    fatal(&c, "no replacement yet for %08X (%s), called from %08X", f,
          e != rep.end() && e->address == f ? e->library : "?", c.lr);
}

IdleHook g_idle = nullptr;
void on_idle(Cpu& c) {
    if (g_idle) g_idle(c);
}

IdleHook g_poll = nullptr;
void on_poll(Cpu& c) {
    if (g_poll) g_poll(c);
    else g_poll_due.store(false, std::memory_order_relaxed);
}

const CpuHooks kHooks{on_read, on_write, on_call, on_trap, on_replaced, on_idle, on_poll};

bool in_ram(uint32_t a, uint32_t n) {
    return a >= kMem1 && a - kMem1 + n <= kMem1Size;
}

// The guest's call stack from its back chain: each frame's first word points
// to the caller's frame, whose second word holds the saved LR.
void backtrace(const Cpu& c) {
    emit("  r1=%08X lr=%08X (in %08X) r3=%08X r4=%08X r5=%08X\n", c.r[1], c.lr,
                 function_containing(c.lr), c.r[3], c.r[4], c.r[5]);
    uint32_t sp = c.r[1];
    for (int depth = 0; depth < 48 && in_ram(sp, 8); ++depth) {
        const uint32_t back = peek32(sp);
        if (back == 0xFFFFFFFFu || back == 0 || !in_ram(back, 8) || back <= sp) break;
        const uint32_t lr = peek32(back + 4);
        emit("  #%-2d %08X (in %08X)\n", depth, lr, function_containing(lr));
        sp = back;
    }
}

void vreport(Cpu* c, const char* format, va_list args) {
    std::string line = "mkdd: ";
    // MKDD_LOG_TIMES=1 (development): each line with the ms since the program's start.
    static const bool times = [] { const char* e = std::getenv("MKDD_LOG_TIMES"); return e && *e && *e != '0'; }();
    if (times) {
        char at[32];
        std::snprintf(at, sizeof at, "[%9.1f] ", process_age_ms());
        line += at;
    }
    line += format;
    line += '\n';
    vemit(line.c_str(), args);
    if (c) backtrace(*c);
    flush_all();
}

}  // namespace

uint8_t* detail::guest_memory_base = nullptr;

void init(const Program& program) {
    if (g) fatal(nullptr, "init called twice");
    g = new State;
    g->program = program;
    const char* t = std::getenv("MKDD_TRACE");
    g->trace = t && *t && *t != '0';
    if (!g->memory.reserve()) fatal(nullptr, "cannot reserve 4 GB of address space for the guest");
    if (!g->memory.commit(kMem1, kMem1Size) || !g->memory.commit(kLockedCache, kLockedCacheSize))
        fatal(nullptr, "cannot commit the guest's MEM1 and locked cache");
    for (size_t i = 1; i < program.functions.size(); ++i)
        if (program.functions[i - 1].address >= program.functions[i].address) fatal(nullptr, "function table isn't sorted");
    detail::guest_memory_base = g->memory.base();
    list_calls(program.functions);
}

void provide(std::span<const Provided> replacements) {
    const auto& rep = g->program.replaced;
    for (const Provided& p : replacements) {
        const auto e = std::lower_bound(rep.begin(), rep.end(), p.address,
                                        [](const ReplacedEntry& r, uint32_t a) { return r.address < a; });
        if (e == rep.end() || e->address != p.address)
            fatal(nullptr, "replacement %s at %08X: the plan lifts that function, or it isn't one", p.name, p.address);
        if (e->dropped) fatal(nullptr, "replacement %s at %08X: the plan drops that function", p.name, p.address);
        g->registered.push_back({p.address, p.name, p.fn});
    }
    std::sort(g->registered.begin(), g->registered.end(), [](const Registered& a, const Registered& b) { return a.address < b.address; });
    for (size_t i = 1; i < g->registered.size(); ++i)
        if (g->registered[i - 1].address == g->registered[i].address)
            fatal(nullptr, "%08X is replaced twice (%s, %s)", g->registered[i].address, g->registered[i - 1].name, g->registered[i].name);
    size_t places = 64;
    while (places < 4 * g->registered.size()) places *= 2;
    g->registered_at.assign(places, 0);
    g->registered_mask = static_cast<uint32_t>(places - 1);
    for (size_t k = 0; k < g->registered.size(); ++k) {
        uint32_t i = replaced_slot(g->registered[k].address);
        while (g->registered_at[i & g->registered_mask]) ++i;
        g->registered_at[i & g->registered_mask] = uint64_t{g->registered[k].address} << 32 | uint32_t(k + 1);
    }
}

void set_idle(IdleHook hook) { g_idle = hook; }
void set_poll(IdleHook hook) { g_poll = hook; }
void set_mmio(MmioRead read, MmioWrite write) {
    g->mmio_read = read;
    g->mmio_write = write;
}

Cpu new_cpu() {
    Cpu c;
    c.mem = detail::guest_memory_base;
    c.hooks = &kHooks;
    return c;
}

uint8_t* guest_base() { return detail::guest_memory_base; }

// Indirect calls (virtual functions, callbacks): every function in one table by a hash of its
// address, made at the start and never written again. An entry is one 64-bit word: the address, and
// how far the host's function lies from kAnchor (one program is less than 2 GB), so a call is one
// load and one compare. (Before: a cache of 4096 recent targets by the address's low bits, where two
// functions 16 KB apart that take turns each sent the other to the binary search over 14,000; and a
// hit went through two more loads, the function list's.)
namespace {
const char kAnchor = 0;
uint32_t call_slot(uint32_t address) { return (address * 0x9E3779B1u) >> 17; }
// The entries of what is called, close together: spread over that table's 256 KB each target was a line of memory
// of its own, and waiting for it most of an indirect call. (Any thread may write one: whole words.)
std::atomic<uint64_t> g_called[2048];
void call_host(Cpu& c, uint64_t entry) {
    reinterpret_cast<GuestFn>(reinterpret_cast<intptr_t>(&kAnchor) + static_cast<int32_t>(uint32_t(entry)))(c);
}
}  // namespace

void call(Cpu& c, uint32_t address) {
    std::atomic<uint64_t>& recent = g_called[(address * 0x9E3779B1u) >> 21];
    if (const uint64_t e = recent.load(std::memory_order_relaxed); uint32_t(e >> 32) == address && e) [[likely]]
        return call_host(c, e);
    if (g_call_mask) [[likely]]
        for (uint32_t i = call_slot(address);; ++i) {  // (at most half full: an empty place ends it)
            const uint64_t e = g_calls[i & g_call_mask];
            if (!e) break;  // (first: a null pointer called would match it)
            if (uint32_t(e >> 32) == address) [[likely]] {
                recent.store(e, std::memory_order_relaxed);
                return call_host(c, e);
            }
        }
    const auto& f = g->program.functions;
    const auto it = std::lower_bound(f.begin(), f.end(), address, [](const FunctionEntry& x, uint32_t a) { return x.address < a; });
    if (it == f.end() || it->address != address) [[unlikely]]
        fatal(&c, "call to %08X, which isn't the start of a function (from %08X)", address, c.lr);
    it->fn(c);
}

namespace {
void list_calls(std::span<const FunctionEntry> functions) {
    size_t places = 32768;  // (call_slot's 15 bits)
    while (places < 2 * functions.size()) places *= 2;
    g_calls = new uint64_t[places]();  // for as long as the program runs
    for (const FunctionEntry& f : functions) {
        const intptr_t from = reinterpret_cast<intptr_t>(f.fn) - reinterpret_cast<intptr_t>(&kAnchor);
        if (from != static_cast<int32_t>(from)) continue;  // (another module's: the search finds it)
        uint32_t i = call_slot(f.address);
        while (g_calls[i & (places - 1)]) ++i;
        g_calls[i & (places - 1)] = uint64_t{f.address} << 32 | static_cast<uint32_t>(from);
    }
    g_call_mask = static_cast<uint32_t>(places - 1);
}
}  // namespace

GuestFn wrapped(uint32_t address) {
    const auto& w = g->program.wrapped;
    const auto it = std::lower_bound(w.begin(), w.end(), address, [](const FunctionEntry& x, uint32_t a) { return x.address < a; });
    if (it == w.end() || it->address != address) fatal(nullptr, "%08X isn't a wrapped function: the plan (plan.tsv) has no wrap range for it", address);
    return it->fn;
}

uint32_t function_containing(uint32_t address) {
    if (!g) return 0;
    const auto& f = g->program.functions;
    const auto it = std::upper_bound(f.begin(), f.end(), address, [](uint32_t a, const FunctionEntry& e) { return a < e.address; });
    return it == f.begin() ? 0 : std::prev(it)->address;
}

void flush_log() {
    console_sink().drain(std::chrono::milliseconds(2000));
    file_sink().drain(std::chrono::milliseconds(2000));
    std::fflush(stderr);
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) std::fflush(f);
}

void set_log_file(std::FILE* file) {
    file_sink().drain(std::chrono::milliseconds(5000));  // (the old file's lines in it, before it is let go)
    g_log_bytes.store(0, std::memory_order_relaxed);
    g_log_file.store(file, std::memory_order_release);
}
void set_thread_cpu(Cpu* c) { tl_cpu = c; }
Cpu* thread_cpu() { return tl_cpu; }
void set_log_path(const char* path) { g_log_path = path ? path : ""; }
void set_build(const char* text) {
    std::snprintf(g_build_text, sizeof g_build_text, "%s (%s)", text, platform());
    g_build.store(g_build_text, std::memory_order_release);
}
const char* build() { return g_build.load(std::memory_order_acquire); }

void set_thread_role(const char* role) {
    tl_role = role;
    flight::name_thread(role);
#if defined(_WIN32)
    // Also the thread's description, which debuggers and MKDD_PROFILE's report show
    // (SetThreadDescription: Windows 10 1607 and newer).
    using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto set_description =
        reinterpret_cast<SetDescription>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
    wchar_t wide[128];
    if (set_description && MultiByteToWideChar(CP_UTF8, 0, role, -1, wide, 128) > 0) set_description(GetCurrentThread(), wide);
#endif
}

bool guest_address_of(const void* host, uint32_t& guest) {
    if (!g || !g->memory.base()) return false;
    const auto base = reinterpret_cast<uintptr_t>(g->memory.base()), at = reinterpret_cast<uintptr_t>(host);
    if (at < base || at - base > uintptr_t{0xFFFFFFFFu}) return false;
    guest = static_cast<uint32_t>(at - base);
    return true;
}

uint32_t lifted_function_near(const void* host_code) {
    if (!g || !host_code) return 0;
    const auto pc = reinterpret_cast<uintptr_t>(host_code);
    uintptr_t best = 0;
    uint32_t address = 0;
    // (A scan, not a search: the table is sorted by guest address, and the compiler placed the
    // host functions in an order of its own. Once, at a crash.)
    for (const FunctionEntry& e : g->program.functions) {
        const auto fn = reinterpret_cast<uintptr_t>(e.fn);
        if (fn <= pc && fn > best) best = fn, address = e.address;
    }
    // Further than a megabyte from any entry: not lifted code at all (the runtime, a library).
    return best && pc - best < (uintptr_t{1} << 20) ? address : 0;
}

namespace {
std::atomic<void (*)(const char*)> g_show_crash{nullptr};  // on_crash
}  // namespace
void on_crash(void (*show)(const char* what)) { g_show_crash.store(show, std::memory_order_release); }

void report_crash(const char* what) {
    begin_last_words();
    // Keep crash messages below the formatter's stack buffer, even after an allocation failure.
    emit("mkdd: crashed: %.900s\n", what);
    if (tl_cpu && g) {
        emit("  the guest's thread here:\n");
        backtrace(*tl_cpu);
    } else {
        emit("  (not on a guest thread: on %s)\n", tl_role ? tl_role : "a host thread of its own");
    }
    if (const char* build = g_build.load(std::memory_order_acquire)) emit("  build: %s\n", build);
    if (!g_log_path.empty()) emit("  this is in the log: %.900s\n", g_log_path.c_str());
    flush_all();
    // A save or settings file another thread is writing is finished first: the program ends with this
    // report. (Before the message: the player may end the program with it open.)
    (void)settle_writes();
    if (const auto show = g_show_crash.load(std::memory_order_acquire)) show(what);
}

namespace {
std::atomic<void (*)(const char*)> g_show_fatal{nullptr};  // on_fatal
std::atomic<void (*)()> g_finish_fatal{nullptr};  // on_fatal_exit
}  // namespace

void on_fatal(void (*show)(const char* message)) { g_show_fatal.store(show, std::memory_order_release); }
void on_fatal_exit(void (*finish)()) { g_finish_fatal.store(finish, std::memory_order_release); }

void fatal(Cpu* c, const char* format, ...) {
    begin_last_words();
    va_list args;
    va_start(args, format);
    const auto show = g_show_fatal.load(std::memory_order_acquire);
    char text[1024] = "";
    {
        va_list again;
        va_copy(again, args);
        if (std::vsnprintf(text, sizeof text, format, again) < 0)
            std::snprintf(text, sizeof text, "%s", format);
        va_end(again);
    }
    try {
        vreport(c, format, args);
    } catch (const std::bad_alloc&) {
        emit("mkdd: %.1000s\n", text);
        if (c) backtrace(*c);
    }
    va_end(args);
    if (!c && tl_role) emit("  (on %s)\n", tl_role);
    if (const char* build = g_build.load(std::memory_order_acquire)) emit("  build: %s\n", build);
    if (!g_log_path.empty()) emit("  this is in the log: %s\n", g_log_path.c_str());
    std::fflush(nullptr);
    if (show) show(text);
    if (const auto finish = g_finish_fatal.load(std::memory_order_acquire)) finish();
    std::_Exit(70);  // EX_SOFTWARE; other guest threads may be parked: no static destructors
}

double process_age_ms() {
#if defined(_WIN32)
    static const double before = [] {  // (the program's loading, before any of its code ran)
        FILETIME made{}, ended{}, kernel{}, user{}, now{};
        if (!GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user)) return 0.0;
        GetSystemTimePreciseAsFileTime(&now);
        const auto of = [](const FILETIME& t) { return uint64_t{t.dwHighDateTime} << 32 | t.dwLowDateTime; };
        return double(of(now) - std::min(of(made), of(now))) / 1e4;
    }();
#else
    static const double before = 0.0;
#endif
    static const auto first = std::chrono::steady_clock::now();
    return before + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - first).count();
}

void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vreport(nullptr, format, args);
    va_end(args);
}

}  // namespace qilin::rt
