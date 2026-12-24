// Starting threads. std::thread throws std::system_error where the system has no thread to give;
// uncaught, that ended the game. One the game can do without: start_thread, whose caller catches it and
// goes on another way. One it can't: needed_thread, tried again for a second, then stopped with the reason.
#pragma once

#include <atomic>
#include <chrono>
#include <system_error>
#include <thread>
#include <utility>

#include "qilin/rt/system.hpp"

namespace qilin::rt {

inline std::atomic<int> g_refuse_threads{0};  // (tests) so many of the next starts are refused

template <class F, class... Args>
std::thread start_thread(F&& f, Args&&... args) {
    if (g_refuse_threads.load(std::memory_order_relaxed) > 0 && g_refuse_threads.fetch_sub(1, std::memory_order_relaxed) > 0)
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again), "start_thread");
    return std::thread(std::forward<F>(f), std::forward<Args>(args)...);
}

// `body` can be copied: it is given again.
template <class F>
std::thread needed_thread(const char* what, const F& body) {
    for (int tries = 0;; ++tries) {
        try {
            return start_thread(body);
        } catch (const std::system_error& e) {
            if (tries == 10) fatal(nullptr, "the system has no thread for %s (%s): close other programs and start the game again", what, e.what());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

}  // namespace qilin::rt
