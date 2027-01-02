// Files written while the game plays, on a thread of their own.
//
// The settings a key or the menu changed, an F9 capture or an F12 screenshot are each made durable
// with a sync (10-150 ms on a hard disk, more on a busy one or a network folder; a capture is
// megabytes on top), and the thread that wrote them reads input and presents the picture: the game
// stopped for it. A FileWorker runs those writes in the order they are posted, one at a time.
//
// - A job returns what the player is to be told ("" for nothing): take_notes() hands those to the
//   thread that shows them, so a failed write is still seen.
// - A job posted with a slot replaces a job of the same slot that hasn't begun: of several settings
//   saves in a row only the newest is written, and an older copy is never written after it.
// - wait() returns once every job posted before it has run (at exit, before a restart, and in the
//   fatal handlers, so nothing asked for is lost). A crash waits for them too, without the lock
//   (qilin/rt/writes_under_way.hpp).
// - With no thread to be had (std::system_error), a job runs on the caller's thread, as before.
// Header only, but for the runtime library's count of files being written.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/rt/flight.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/writes_under_way.hpp"

namespace qilin::host {

class FileWorker {
public:
    using Job = std::function<std::string()>;
    static constexpr int kNoSlot = -1;
    static constexpr std::size_t kNotesKept = 16;  // (with nobody taking them, the oldest go)

    FileWorker() = default;
    FileWorker(const FileWorker&) = delete;
    FileWorker& operator=(const FileWorker&) = delete;
    // Runs what is left, then joins.
    ~FileWorker() {
        {
            const std::lock_guard hold(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    void post(Job job, int slot = kNoSlot) {
        (void)post_impl(std::move(job), slot, 0, 0);
    }

    // Jobs holding large buffers share a byte limit, including the job currently writing.
    bool post_bounded(Job job, std::size_t bytes, std::size_t limit) {
        return post_impl(std::move(job), kNoSlot, bytes, limit);
    }

private:
    bool post_impl(Job job, int slot, std::size_t bytes, std::size_t limit) {
        if (!job) return false;
        {
            const std::lock_guard hold(mutex_);
            if (bytes && (bytes > limit || retained_bytes_ > limit - bytes)) return false;
            if (slot != kNoSlot)
                for (Entry& queued : jobs_)
                    if (queued.slot == slot) {
                        queued.job = std::move(job);
                        return true;
                    }
            if (!thread_.joinable()) {
                try {
                    thread_ = std::thread([this] { run(); });
                    thread_id_ = thread_.get_id();
                } catch (const std::system_error&) {
                    thread_ = std::thread();
                }
            }
            if (thread_.joinable()) {
                jobs_.push_back(Entry{std::move(job), slot, bytes});
                rt::write_posted();
                job = nullptr;
            }
            retained_bytes_ += bytes;
        }
        if (!job) {
            wake_.notify_one();
            return true;
        }
        const rt::WriteHere here;
        auto said = run_job(job);  // (no thread: here)
        job = nullptr;
        {
            const std::lock_guard hold(mutex_);
            retained_bytes_ -= bytes;
        }
        note(std::move(said));
        return true;
    }

public:
    // True once every job posted before has run; false if `limit` passed first, or when called
    // from a job (which would wait for itself).
    bool wait(std::chrono::milliseconds limit = std::chrono::milliseconds(3'600'000)) {
        std::unique_lock hold(mutex_);
        if (thread_.joinable() && std::this_thread::get_id() == thread_id_) return false;
        return idle_.wait_for(hold, limit, [this] { return jobs_.empty() && !busy_; });
    }

    // What the jobs that ran since the last call had to say, oldest first.
    std::vector<std::string> take_notes() {
        const std::lock_guard hold(mutex_);
        return std::exchange(notes_, {});
    }

    // How many jobs wait or run: on a disk that has stopped answering, what holds much memory isn't added to them.
    std::size_t waiting() const {
        const std::lock_guard hold(mutex_);
        return jobs_.size() + (busy_ ? 1 : 0);
    }

    bool pending_in(int slot) const {
        const std::lock_guard hold(mutex_);
        if (busy_ && running_slot_ == slot) return true;
        for (const Entry& queued : jobs_)
            if (queued.slot == slot) return true;
        return false;
    }

    bool idle() const {
        const std::lock_guard hold(mutex_);
        return jobs_.empty() && !busy_;
    }

private:
    struct Entry {
        Job job;
        int slot = kNoSlot;
        std::size_t bytes = 0;
    };

    static std::string run_job(const Job& job) {
        try {
            return job();
        } catch (const std::exception& e) {
            return std::string("A file couldn't be written: ") + e.what();
        } catch (...) {
            return "A file couldn't be written.";
        }
    }

    void note(std::string text) {
        if (text.empty()) return;
        const std::lock_guard hold(mutex_);
        if (notes_.size() >= kNotesKept) notes_.erase(notes_.begin());
        notes_.push_back(std::move(text));
    }

    void run() {
        static constexpr rt::flight::Stage kWriting{"writing files", rt::flight::Kind::background}, kNone{"no files to write", rt::flight::Kind::idle};
        rt::set_thread_role("a file writer");
        std::unique_lock hold(mutex_);
        for (;;) {
            rt::flight::begin(kNone);
            wake_.wait(hold, [this] { return !jobs_.empty() || stop_; });
            if (jobs_.empty()) return;  // stopping, with nothing left to run
            Job job = std::move(jobs_.front().job);
            running_slot_ = jobs_.front().slot;
            const std::size_t bytes = jobs_.front().bytes;
            jobs_.pop_front();
            busy_ = true;
            hold.unlock();
            rt::flight::begin(kWriting);
            std::string said;
            {
                const rt::WriteRunning running;
                said = run_job(job);
            }
            job = nullptr;  // (what it holds let go of off the lock too)
            hold.lock();
            retained_bytes_ -= bytes;
            if (!said.empty()) {
                if (notes_.size() >= kNotesKept) notes_.erase(notes_.begin());
                notes_.push_back(std::move(said));
            }
            busy_ = false;
            running_slot_ = kNoSlot;
            if (jobs_.empty()) idle_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::deque<Entry> jobs_;
    std::vector<std::string> notes_;
    std::size_t retained_bytes_ = 0;
    bool busy_ = false, stop_ = false;
    int running_slot_ = kNoSlot;
    std::thread thread_;
    std::thread::id thread_id_;
};

// The program's one. Made at its first use and never destroyed: the program ends by std::_Exit, and a
// condition variable torn down by static destructors under a thread still waiting on it hangs glibc.
inline FileWorker& file_writes() {
    static FileWorker* const worker = new FileWorker;
    return *worker;
}

// The slot the settings file's saves share (newest wins).
inline constexpr int kSettingsFileSlot = 1;

}  // namespace qilin::host
