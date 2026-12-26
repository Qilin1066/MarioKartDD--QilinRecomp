// The flight recorder (flight.hpp): the blocks it writes for pictures made late on purpose, none for a
// pause of the game's own, and what a note costs (--bench).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/rt/flight.hpp"
#include "qilin/rt/program_image.hpp"
#include "qilin/rt/report.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace flight = qilin::rt::flight;
using flight::Kind;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {
constexpr flight::Stage kGame{"the game", Kind::work}, kIdle{"nothing to do", Kind::idle}, kOther{"the other thread", Kind::wait}, kTool{"a dump", Kind::test},
    kBusy{"drawing", Kind::work};
constexpr uint64_t kPeriod = 16'683'350;

std::mutex g_lock;
std::vector<std::string> g_blocks;
void keep(const char* block) {
    const std::lock_guard l(g_lock);
    g_blocks.emplace_back(block);
}
std::vector<std::string> take(bool one = true) {
    // (The recorder lets the other threads end what they are at first. On a busy computer its block can come much later:
    // waited for, where there must be one, so that it isn't taken for the next check's.)
    for (int i = 0; i < 100; ++i) {
        std::this_thread::sleep_for(milliseconds(i ? 100 : 250));
        const std::lock_guard l(g_lock);
        if (!one || !g_blocks.empty()) break;
    }
    const std::lock_guard l(g_lock);
    return std::exchange(g_blocks, {});
}
int g_failed = 0;
void expect(bool ok, const char* what, const std::vector<std::string>& blocks) {
    if (ok) return;
    ++g_failed;
    std::printf("FAILED: %s\n", what);
    for (const std::string& b : blocks) std::printf("%s\n", b.c_str());
}
bool has(const std::vector<std::string>& blocks, const char* text) { return blocks.size() == 1 && blocks[0].find(text) != std::string::npos; }
void spin(milliseconds ms) {
    const auto until = steady_clock::now() + ms;
    while (steady_clock::now() < until) {}
}
// 200 pages of which the one after `good` can't be read: the reading ahead ends before it, and the program goes on.
// (Elsewhere than on Windows a mapped file cut short, whose pages past its end end a program that reads them.)
bool stops_at_a_bad_page(size_t good) {
    constexpr size_t kPages = 200;
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const size_t page = info.dwPageSize;
    auto* const at = static_cast<uint8_t*>(VirtualAlloc(nullptr, kPages * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    DWORD before = 0;
    if (!at || !VirtualProtect(at + good * page, page, PAGE_NOACCESS, &before)) return false;
#else
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    std::FILE* const file = std::tmpfile();
    if (!file || ftruncate(fileno(file), static_cast<off_t>(good * page)) != 0) return false;
    void* const map = mmap(nullptr, kPages * page, PROT_READ, MAP_SHARED, fileno(file), 0);
    if (map == MAP_FAILED) return false;
    auto* const at = static_cast<uint8_t*>(map);
#endif
    // Whole, from the middle of a page, up to the bad one, and nothing.
    const bool ok = qilin::rt::read_pages(at, kPages * page) == good * page && qilin::rt::read_pages(at + 100, kPages * page - 100) == good * page - 100 &&
                    qilin::rt::read_pages(at, good * page) == good * page && qilin::rt::read_pages(at, 0) == 0;
#if defined(_WIN32)
    VirtualFree(at, 0, MEM_RELEASE);
#else
    munmap(at, kPages * page);
    std::fclose(file);
#endif
    return ok;
}
}  // namespace

// Pictures that come late for a known reason, and what the recorder says of each.
void checks(flight::Pictures& pictures, std::atomic<uint64_t>& number) {
    // The first is never late; one 100 ms later that the thread was idle for isn't its doing.
    pictures.came(kPeriod);
    flight::begin(kIdle);
    std::this_thread::sleep_for(milliseconds(100));
    flight::begin(kGame);
    pictures.came(kPeriod);
    expect(take(false).empty(), "a pause of the game's own isn't reported", {});

    // Work: named, and as ours. (On a computer busy with other things most of the time may be the system's: then it says so.)
    pictures.restart();
    pictures.came(kPeriod);
    flight::begin(kBusy);
    spin(milliseconds(120));
    number += 7;
    flight::begin(kGame);
    pictures.came(kPeriod);
    auto blocks = take();
    expect(has(blocks, "why: our own work") || has(blocks, "why: the system"), "work is our own", blocks);
    expect(has(blocks, "drawing, 1"), "the stage is named", blocks);
    expect(has(blocks, "the test's thread: worked"), "the thread is named without its detail", blocks);
    expect(has(blocks, "in that time 7 things"), "counters", blocks);

    // Standing still while at work, with nobody else held: the system's doing.
    pictures.restart();
    pictures.came(kPeriod);
    std::this_thread::sleep_for(milliseconds(100));
    pictures.came(kPeriod);
    blocks = take();
    expect(has(blocks, "why: the system"), "at work without a processor", blocks);
#if defined(_WIN64)
    expect(has(blocks, "the test's thread asleep (priority"), "what the system says it waits for", blocks);
#endif

    // A wait for another thread, which is seen at its work.
    std::thread other([] {
        qilin::rt::set_thread_role("the other");
        flight::begin(kBusy);
        spin(milliseconds(80));
        flight::begin(kIdle);
    });
    pictures.restart();
    pictures.came(kPeriod);
    {
        const flight::Scope held(kOther);
        other.join();
    }
    pictures.came(kPeriod);
    blocks = take();
    expect(has(blocks, "held up for") && has(blocks, "most of it: the other thread"), "a wait names what it is for", blocks);
    expect(has(blocks, "the other: worked"), "a thread that has ended is still in the block", blocks);

    // Its time had come and it wasn't run: `woke`.
    pictures.restart();
    pictures.came(kPeriod);
    flight::begin(kIdle);
    const auto due = steady_clock::now() + milliseconds(5);
    std::this_thread::sleep_for(milliseconds(90));
    flight::woke(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(due.time_since_epoch()).count()));
    flight::begin(kGame);
    pictures.came(kPeriod);
    blocks = take();
    expect(has(blocks, "why: the system") && has(blocks, "due and not run"), "woken late", blocks);

    // A tool's work is told apart, on this thread.
    pictures.restart();
    pictures.came(kPeriod);
    {
        const flight::Scope dump(kTool);
        std::this_thread::sleep_for(milliseconds(60));
    }
    pictures.came(kPeriod);
    blocks = take();
    expect(has(blocks, "why: a development tool") && has(blocks, "TEST TOOL: a dump"), "a tool's work", blocks);

    // More notes than a ring holds: what is left is still read whole.
    pictures.restart();
    pictures.came(kPeriod);
    for (int i = 0; i < 5000; ++i) flight::begin(i & 1 ? kGame : kBusy);
    spin(milliseconds(60));
    pictures.came(kPeriod);
    blocks = take();
    expect(has(blocks, "why: "), "a ring written round", blocks);
}

int main(int argc, char** argv) {
#if defined(_WIN32)
    _putenv_s("MKDD_FLIGHT", "12");  // (with the looks at a thread that stands still)
#else
    setenv("MKDD_FLIGHT", "12", 1);
#endif
    if (const size_t bytes = qilin::rt::fetch_program_image_now(0); bytes < 65536) {
        std::printf("FAILED: only %zu bytes of the program found to read ahead\n", bytes);
        return 1;
    }
#if !defined(__APPLE__)  // (there the system says itself whether it is short)
    if (qilin::rt::fetch_program_image_now(SIZE_MAX / 2) != 0) return std::printf("FAILED: read ahead with too little memory free\n"), 1;
#endif
    for (const size_t good : {size_t{1}, size_t{64}, size_t{150}})
        if (!stops_at_a_bad_page(good)) return std::printf("FAILED: a page that can't be read, after %zu that can\n", good), 1;
    flight::set_writer(keep);
    qilin::rt::set_thread_role("the test's thread (and its detail)");
    std::atomic<uint64_t> number{0};
    flight::count("things", number);
    flight::start();
    if (!flight::on()) return std::printf("off (MKDD_FLIGHT)\n"), 0;
    flight::Pictures pictures("the test's pictures");
    flight::begin(kGame);

    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
        constexpr int n = 200000;
        auto t0 = steady_clock::now();
        for (int i = 0; i < n; ++i) flight::begin(i & 1 ? kGame : kIdle);
        std::printf("a note: %.0f ns\n", std::chrono::duration<double, std::nano>(steady_clock::now() - t0).count() / n);
        t0 = steady_clock::now();
        for (int i = 0; i < n; ++i) pictures.came(kPeriod);
        std::printf("a picture: %.0f ns\n", std::chrono::duration<double, std::nano>(steady_clock::now() - t0).count() / n);
        return 0;
    }

    // (These measure time, and a computer busy with other things holds threads up where it likes, which the recorder
    // then rightly says. What is wrong in the recorder fails every time.)
    for (int tries = 0; tries < 3; ++tries) {
        g_failed = 0;
        pictures.restart();
        flight::begin(kGame);
        checks(pictures, number);
        if (!g_failed) break;
    }
    if (!g_failed) std::printf("all passed\n");
    return g_failed ? 1 : 0;
}
