#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>

#include "latency.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"

int main() {
    using namespace std::chrono_literals;
    namespace latency = mkdd::latency;
    namespace rt = qilin::rt;

    const auto path = std::filesystem::temp_directory_path() /
                      ("mkdd-latency-test-" + std::to_string(std::random_device{}()) + ".log");
    std::FILE* log = rt::open_file(path, "wb");
    if (!log) return 1;
    rt::set_log_file(log);

    mkdd::GcPad pad{};
    latency::sample(pad, 0.0);
    std::this_thread::sleep_for(1050ms);
    latency::sample(pad, 0.0);
    const auto sampled = std::chrono::steady_clock::now();
    const bool started = pad.buttons == mkdd::kGcDown;

    std::this_thread::sleep_for(225ms);
    pad = {};
    latency::sample(pad, 0.0);
    const bool released = pad.buttons == 0;
    pad.buttons = mkdd::kGcDown;  // A player presses the same direction after the probe has released it.
    latency::pad_read(pad);
    latency::frame_handed(2);
    latency::frame_drawn(2);
    latency::presented(2);

    std::this_thread::sleep_until(sampled + 2050ms);
    pad = {};
    latency::sample(pad, 0.0);
    const bool retried = pad.buttons == mkdd::kGcUp;
    latency::pad_read(pad);
    latency::frame_handed(4);
    latency::frame_drawn(4);
    latency::presented(4);

    rt::set_log_file(nullptr);
    std::fclose(log);
    std::string text;
    {
        std::ifstream in(path, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::filesystem::remove(path);
    const bool passed = started && released && retried &&
                        text.find("press 1 timed out before a pad read") != text.npos &&
                        text.find("press 1 shown") == text.npos && text.find("press 2 shown") != text.npos;
    std::puts(passed ? "ok latency probe releases, disregards manual input after release, and recovers"
                     : "FAIL unexpected latency probe behavior");
    return passed ? 0 : 1;
}
