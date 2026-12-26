// Graphics memory made ahead and given back on a thread of its own. The driver gives, maps and frees
// memory inside the system, waiting there for milliseconds where the computer is busy; on the drawing
// thread each such wait held up a picture, most of all as a course starts: every buffer outgrown at once,
// and once more for the other slot in the next frame.
//
// The thread has the drawing thread's priority, though nothing waits for it by itself: the driver holds a lock
// of its own in these calls, and on a full computer a thread below that wasn't run for 15 ms while it held it,
// the drawing thread waiting for the lock.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "priority.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/rt/fine_condition.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"

namespace mkdd {

class MemoryKeeper {
public:
    using Buffer = qilin::host::Buffer;
    using Image = qilin::host::Image;
    struct Picture {  // an image to make
        uint32_t width, height;
        VkFormat format;
        VkImageUsageFlags usage;
    };
    // `make`: a buffer of this size and use, or an empty one; called on the keeper's thread.
    using Make = std::function<Buffer(VkDeviceSize, VkBufferUsageFlags)>;

    explicit MemoryKeeper(const qilin::host::Gpu& gpu) : gpu_(gpu) {}
    MemoryKeeper(const MemoryKeeper&) = delete;
    MemoryKeeper& operator=(const MemoryKeeper&) = delete;
    ~MemoryKeeper() { stop(); }

    void start(Make make) {
        make_ = std::move(make);
        try {
            thread_ = qilin::rt::start_thread([this] { run(); });
        } catch (const std::system_error&) {  // (all of it on the drawing thread, as it was)
        }
    }
    // All that waits is given back, what was made ahead too. (The GPU is idle.)
    void stop() {
        if (thread_.joinable()) {
            {
                const std::lock_guard l(lock_);
                quit_ = true;
            }
            wake_.notify_all();
            thread_.join();
        }
        for (Ahead& a : ahead_) a.made.destroy(gpu_);
        for (Image& im : pictures_made_) im.destroy(gpu_);
        ahead_.clear(), pictures_made_.clear(), pictures_wanted_.clear();
    }

    // The drawing thread makes an image or a buffer itself: nothing is given back until it hasn't for a while.
    // (The driver has one lock for both: a frame's image waited 16 ms for what was being freed as a course began.)
    void making() { made_at_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed); }

    // What the GPU has finished with, and nothing names any more.
    void give_back(Buffer& b) {
        if (!b.buffer) return;
        if (!thread_.joinable()) return b.destroy(gpu_);
        {
            const std::lock_guard l(lock_);
            buffers_.push_back(b);
            freeing_bytes_ += b.size;
        }
        b = {};
        wake_.notify_one();
    }
    void give_back(Image& im) {
        if (!im.image) return;
        if (!thread_.joinable()) return im.destroy(gpu_);
        {
            const std::lock_guard l(lock_);
            images_.push_back(im);
            freeing_bytes_ += im.pool_size;
        }
        im = {};
        wake_.notify_one();
    }
    // A buffer for `place` (whoever will ask for it) of `size` bytes, its pages touched. One made for it before
    // that is as large does.
    void prepare(const void* place, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (!thread_.joinable()) return;
        {
            const std::lock_guard l(lock_);
            const auto it = std::find_if(ahead_.begin(), ahead_.end(), [place](const Ahead& a) { return a.place == place; });
            if (it == ahead_.end()) ahead_.push_back({place, size, usage, {}, true});
            else if (it->size >= size) return;
            else it->size = size, it->wanted = true;
        }
        wake_.notify_one();
    }
    // The one made for `place` if it is done and has `least` bytes; empty otherwise (never waits for it).
    Buffer take(const void* place, VkDeviceSize least) {
        const std::lock_guard l(lock_);
        const auto it = std::find_if(ahead_.begin(), ahead_.end(), [place](const Ahead& a) { return a.place == place; });
        if (it == ahead_.end() || !it->made.buffer || it->made.size < least) return {};
        const Buffer made = it->made;
        it->made = {};
        if (!it->wanted) ahead_.erase(it);
        return made;
    }
    // Images to be made ahead, unless some are still being made (false).
    bool prepare(const std::vector<Picture>& pictures) {
        if (!thread_.joinable()) return false;
        {
            const std::lock_guard l(lock_);
            if (!pictures_wanted_.empty() || making_pictures_ || !pictures_made_.empty()) return false;
            pictures_wanted_ = pictures;
        }
        wake_.notify_one();
        return true;
    }
    template <class F>
    void take_pictures(F&& each) {
        const std::lock_guard l(lock_);
        for (const Image& im : pictures_made_) each(im);
        pictures_made_.clear();
    }
    // Look whether the images' shared memory has room for a scene's (host::reserve_image_memory).
    void reserve_images() {
        if (!thread_.joinable()) return;
        {
            const std::lock_guard l(lock_);
            reserve_ = true;
        }
        wake_.notify_one();
    }
    // Until all asked for so far is done: before memory is asked for that may need what was given back.
    void finish() {
        if (!thread_.joinable()) return;
        std::unique_lock l(lock_);
        const auto done = [this] { return !busy_ && !making_due() && !freeing_due(); };
        if (done()) return;
        hurry_ = true;
        wake_.notify_one();
        done_.wait(l, done);
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kQuiet{500};
    static constexpr VkDeviceSize kMostWaiting = VkDeviceSize{64} << 20;  // to be given back; beyond it, at once
    struct Ahead {
        const void* place;
        VkDeviceSize size;
        VkBufferUsageFlags usage;
        Buffer made;
        bool wanted;  // not begun
    };
    // (under lock_)
    bool freeing_due() const { return !buffers_.empty() || !images_.empty(); }
    bool making_due() const {
        return reserve_ || !pictures_wanted_.empty() ||
               std::any_of(ahead_.begin(), ahead_.end(), [](const Ahead& a) { return a.wanted; });
    }
    void run() {
        using namespace qilin;
        rt::set_thread_role("the graphics memory's keeper");
        set_this_thread_priority(Priority::high);
        host::making_ahead_on_this_thread();
        // (A device lost meanwhile is the drawing thread's to find out and to replace, device_loss.hpp: nothing made here
        // then, where the call that said so had ended the program.)
        host::throw_lost(true);
        static constexpr rt::flight::Stage kNone{"no memory to make or give back", rt::flight::Kind::idle},
            kMaking{"making graphics memory ahead", rt::flight::Kind::background}, kFreeing{"giving graphics memory back", rt::flight::Kind::background};
        std::unique_lock l(lock_);
        for (;;) {
            busy_ = false;
            while (!making_due() && !quit_) {
                if (!freeing_due()) {
                    hurry_ = false;
                    done_.notify_all();
                    rt::flight::begin(kNone);
                    wake_.wait(l);
                    continue;
                }
                const auto quiet = Clock::time_point(Clock::duration(made_at_.load(std::memory_order_relaxed))) + kQuiet;
                if (hurry_ || freeing_bytes_ > kMostWaiting || Clock::now() >= quiet) break;
                rt::flight::begin(kNone);
                (void)wake_.wait_until(l, quiet);
            }
            busy_ = true;
            // What a frame may soon ask for first, one at a time; then what it is rid of.
            const auto next = quit_ ? ahead_.end() : std::find_if(ahead_.begin(), ahead_.end(), [](const Ahead& a) { return a.wanted; });
            if (next != ahead_.end()) {
                next->wanted = false;
                const void* const place = next->place;
                const VkDeviceSize size = next->size;
                const VkBufferUsageFlags usage = next->usage;
                Buffer old = std::exchange(next->made, {});
                l.unlock();
                rt::flight::begin(kMaking);
                old.destroy(gpu_);
                Buffer made;
                try {
                    made = make_(size, usage);
                } catch (const host::DeviceLost&) {
                }
                // (Its pages: the first write to each costs a trip into the system.)
                if (made.mapped)
                    for (VkDeviceSize at = 0; at < made.size; at += 4096) static_cast<volatile uint8_t*>(made.mapped)[at] = 0;
                l.lock();
                // (The entry stays while it is made: only take() removes one, and only one that is done.)
                const auto it = std::find_if(ahead_.begin(), ahead_.end(), [place](const Ahead& a) { return a.place == place; });
                if (it != ahead_.end()) {
                    if (made.buffer) it->made = made;
                    else if (!it->wanted) ahead_.erase(it);
                } else if (made.buffer) {
                    buffers_.push_back(made), freeing_bytes_ += made.size;
                }
                continue;
            }
            if (!quit_ && !pictures_wanted_.empty()) {
                making_pictures_ = true;
                const Picture p = pictures_wanted_.back();
                pictures_wanted_.pop_back();
                l.unlock();
                rt::flight::begin(kMaking);
                Image im;
                try {
                    im = Image::try_create(gpu_, p.width, p.height, p.format, p.usage);
                } catch (const host::DeviceLost&) {
                }
                l.lock();
                making_pictures_ = false;
                if (im.image) pictures_made_.push_back(im);
                else pictures_wanted_.clear();  // (no memory to spare)
                continue;
            }
            if (!quit_ && std::exchange(reserve_, false)) {
                l.unlock();
                rt::flight::begin(kMaking);
                host::reserve_image_memory(gpu_);
                l.lock();
                continue;
            }
            // One at a time: the drawing thread may want to make something meanwhile.
            if (!images_.empty()) {
                Image im = images_.back();
                images_.pop_back();
                freeing_bytes_ -= std::min(freeing_bytes_, im.pool_size);
                l.unlock();
                rt::flight::begin(kFreeing);
                im.destroy(gpu_);
                l.lock();
            } else if (!buffers_.empty()) {
                Buffer b = buffers_.back();
                buffers_.pop_back();
                freeing_bytes_ -= std::min(freeing_bytes_, b.size);
                l.unlock();
                rt::flight::begin(kFreeing);
                b.destroy(gpu_);
                l.lock();
            } else if (quit_) {
                busy_ = false;
                return;
            }
        }
    }

    const qilin::host::Gpu& gpu_;
    Make make_;
    std::thread thread_;
    std::mutex lock_;
    qilin::rt::FineCondition wake_;
    std::condition_variable done_;
    std::atomic<Clock::rep> made_at_{0};
    VkDeviceSize freeing_bytes_ = 0;  // of images_ and buffers_
    std::vector<Ahead> ahead_;
    std::vector<Picture> pictures_wanted_;
    std::vector<Image> pictures_made_, images_;
    std::vector<Buffer> buffers_;
    bool making_pictures_ = false, reserve_ = false, busy_ = false, hurry_ = false, quit_ = false;
};

}  // namespace mkdd
