// The crash handler writes a report (report.hpp), run by CTest once for each
// kind and judged by what it prints: a bad access on a named host thread, and
// a stack overflow, which needs the handler's own stack (prepare_crash_stack); an abort, a pure
// virtual call, an exception nobody caught, and two threads crashing at once, whose reports mustn't mix.
// Memory refused is waited for (its new handler), and the reader of the log going away isn't the end.
// And the log file's size: it stops taking lines at 64 MiB, but a crash's report is still written.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/writes_under_way.hpp"

namespace {
bool g_fail_allocations = false;
volatile bool g_stop = false;
volatile int g_sum = 0;
volatile int* volatile g_nowhere = nullptr;

#if defined(_MSC_VER)
__declspec(noinline)
#else
[[gnu::noinline]]
#endif
int deeper(int n) {
    volatile char frame[512];
    frame[0] = static_cast<char>(n);
    if (g_stop) return n;
    const int below = deeper(n + 1);  // (not a tail call: the frame is used after it)
    g_sum = g_sum + frame[0];
    return below + frame[0];
}

struct Base {
    Base() { call(); }
    virtual ~Base() = default;
    void call() {  // (from the constructor: no derived act yet; through a pointer no compiler sees behind)
        Base* volatile self = this;
        self->act();
    }
    virtual void act() = 0;
};
struct Derived : Base {
    void act() override { g_sum = g_sum + 1; }
};
}  // namespace

void* operator new(std::size_t size) {
    if (g_fail_allocations) throw std::bad_alloc();
    if (void* data = std::malloc(size ? size : 1)) return data;
    throw std::bad_alloc();
}
void operator delete(void* data) noexcept { std::free(data); }
void operator delete(void* data, std::size_t) noexcept { std::free(data); }

int main(int argc, char** argv) {
    namespace rt = qilin::rt;
    if (argc != 2) {
        std::fprintf(stderr, "usage: qilin_crash_report_test overflow|fault|saving|writes|log|abort|purecall|throw|two-threads|memory|no-reader|out-of-memory|fatal-out-of-memory\n");
        return 2;
    }
    if (std::strcmp(argv[1], "writes") == 0) {  // (writes_under_way.hpp)
        using std::chrono::milliseconds;
        int failures = 0;
        const auto check = [&](bool ok, const char* what) {
            std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
            if (!ok) ++failures;
        };
        const auto settled = [](milliseconds limit, bool& done) {
            const auto from = std::chrono::steady_clock::now();
            done = rt::settle_writes(limit);
            return std::chrono::duration_cast<milliseconds>(std::chrono::steady_clock::now() - from).count();
        };
        bool done = false;
        settled(milliseconds(2000), done);
        check(done, "nothing is being written");
        rt::write_posted();
        auto took = settled(milliseconds(200), done);
        check(!done && took >= 190 && took < 2000, "a write that never ends is waited for no longer than the limit");
        {
            const rt::WriteRunning running;
            took = settled(milliseconds(5000), done);
            check(!done && took < 2000, "the thread that crashed while it wrote doesn't wait for itself");
        }
        settled(milliseconds(2000), done);
        check(done, "and nothing is left after it");
        return failures ? 1 : 0;
    }
    if (std::strcmp(argv[1], "log") == 0) {
        // Named for this run: the sister projects' tests, run at once, wrote one file of that name.
        const std::filesystem::path path =
            std::filesystem::temp_directory_path() / ("qilin_log_size_test-" + std::to_string(std::random_device{}()) + ".log");
        std::FILE* log = rt::open_file(path, "wb");
        if (!log) return std::printf("FAIL the log can't be made\n"), 1;
        std::fflush(stderr);
#if defined(_WIN32)
        const char* nowhere = "NUL";
#else
        const char* nowhere = "/dev/null";
#endif
        // The console gets the lines too, 70 MiB of them: it goes nowhere.
        if (!std::freopen(nowhere, "w", stderr)) {
            std::fclose(log);
            return std::printf("FAIL stderr can't be sent nowhere\n"), 1;
        }
        rt::set_log_file(log);
        const std::string line(64 << 10, 'x');
        for (int i = 0; i < 1120; ++i) rt::log("%s", line.c_str());  // 70 MiB
        rt::report_crash("the test's last words");
        rt::set_log_file(nullptr);
        std::fclose(log);
        std::string text;
        {
            std::ifstream in(path, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        std::error_code ec;
        std::filesystem::remove(path, ec);
        const size_t full = text.find("the log has reached 64 MiB");
        const bool ok = text.size() <= (size_t{64} << 20) + 4096 && full != std::string::npos &&
                        text.find("the log has reached", full + 1) == std::string::npos &&
                        text.find("crashed: the test's last words", full) != std::string::npos;
        std::printf("%s the log stops at 64 MiB, said once, and a crash after it is still written (%zu bytes)\n", ok ? "ok" : "FAIL", text.size());
        return ok ? 0 : 1;
    }
    rt::install_crash_handler();
    rt::set_build("the test's build 1.2.3");  // (named in the report, the platform after it)
    if (std::strcmp(argv[1], "fatal-out-of-memory") == 0) {
        rt::set_log_path(std::string(1600, 'p').c_str());
        const std::string operation(1600, 'x');
        g_fail_allocations = true;
        rt::fatal(nullptr, "memory exhausted while preparing this game buffer: %s", operation.c_str());
    }
    if (std::strcmp(argv[1], "abort") == 0) std::abort();
    if (std::strcmp(argv[1], "saving") == 0) {  // a crash while another thread writes a save
        rt::write_posted();
        std::thread([] {
            const rt::WriteRunning running;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            std::fputs("the save is written\n", stderr);
            std::fflush(stderr);
        }).detach();
        *g_nowhere = 1;
        return 1;
    }
    if (std::strcmp(argv[1], "purecall") == 0) {
        const Derived d;
        return 1;
    }
    if (std::strcmp(argv[1], "throw") == 0) throw std::runtime_error("the test's own words");
    if (std::strcmp(argv[1], "two-threads") == 0) {
        std::thread other([] { *g_nowhere = 1; });
        *g_nowhere = 1;
        other.join();
        return 1;
    }
    if (std::strcmp(argv[1], "memory") == 0) {
        // The handler `new` calls when the system refuses: some two seconds of trying again, then the
        // exception; the next refusal soon after doesn't wait again.
        const auto refused_after = [] {
            const auto from = std::chrono::steady_clock::now();
            try {
                for (int i = 0; i < 1000; ++i) std::get_new_handler()();
            } catch (const std::bad_alloc&) {
            }
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        };
        const double first = refused_after(), second = refused_after();
        const bool ok = first > 1.0 && first < 10.0 && second < 0.5;
        std::printf("%s refused memory is asked for again for %.1f s, then at once given up (%.1f s)\n", ok ? "ok" : "FAIL", first, second);
        return ok ? 0 : 1;
    }
#if !defined(_WIN32)
    if (std::strcmp(argv[1], "no-reader") == 0) {
        int ends[2];
        if (pipe(ends) != 0 || dup2(ends[1], 2) < 0) return 1;
        close(ends[0]), close(ends[1]);
        for (int i = 0; i < 3; ++i) rt::log("a line nobody reads");
        rt::flush_log();  // (its thread has tried by now, and the program is still here)
        return std::puts("ok the log's reader gone doesn't end the program"), 0;
    }
#endif
#if defined(_WIN32)
    if (std::strcmp(argv[1], "execute-fault") == 0) {
        const ULONG_PTR detail[] = {EXCEPTION_EXECUTE_FAULT, 0x10000};
        RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 2, detail);
        return 1;
    }
    if (std::strcmp(argv[1], "in-page-fault") == 0) {
        const ULONG_PTR detail[] = {EXCEPTION_READ_FAULT, 0x10000, 0xC000009C};
        RaiseException(EXCEPTION_IN_PAGE_ERROR, EXCEPTION_NONCONTINUABLE, 3, detail);
        return 1;
    }
#endif
    if (std::strcmp(argv[1], "out-of-memory") == 0) {
        rt::set_thread_role("the out-of-memory test");
        rt::set_log_path(std::string(1500, 'p').c_str());  // exceed the formatter's normal stack buffer
        try {
            throw std::bad_alloc();
        } catch (...) {
            g_fail_allocations = true;
            std::terminate();
        }
    }
    const bool overflow = std::strcmp(argv[1], "overflow") == 0;
    std::thread([overflow] {
        rt::set_thread_role("the test's thread");
        rt::prepare_crash_stack();
        if (overflow) g_sum = deeper(0);
        else *g_nowhere = 1;
    }).join();
    std::printf("FAIL the fault was not taken\n");
    return 1;
}
