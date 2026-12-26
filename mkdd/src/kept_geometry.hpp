// The vertices and indices of display lists drawn unchanged frame after frame (recorder.cpp's kept
// lists), kept in one place for all frames: the recorder writes a list's here once, and the renderer
// copies it to the GPU's buffers once for each of them, where every frame used to hold and upload them
// all again (2.4 MB of a race's 2.5 a frame with one player).
//
// A frame's draws see one row of vertices of each compact layout, and one of indices: first those kept,
// Frame::kept_tiny, kept_small and kept_indices of them, then the frame's own. So a draw may use either,
// or both, and nothing that draws has to know which. How many are kept (their room) changes only between
// two frames.
//
// Two threads: the recorder writes and frees places, the renderer copies them (under the lock, both). A
// place freed is used again only once no frame that names it can still be waiting to be drawn.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

#include "gx.hpp"

namespace mkdd::gx {

class KeptGeometry {
public:
    enum Row : unsigned { kTiny, kSmall, kIndices, kRows };
    static constexpr uint32_t kNone = 0xFFFFFFFFu;
    static constexpr size_t kBytes[kRows] = {sizeof(TinyVertex), sizeof(SmallVertex), sizeof(uint32_t)};

    // ---- the recorder's thread
    // The next frame begins: rooms grow to what the last asked for, places freed long enough ago are free again.
    void begin_frame(Frame& f, uint64_t number) {
        for (unsigned r = 0; r < kRows; ++r) {
            Data& d = data_[r];
            if (d.wanted > d.room) {
                std::lock_guard l(lock_);
                const uint32_t room = std::min(kMost[r], std::max({d.wanted, d.room * 2, kLeast[r]}));
                try {
                    // (The room for all there can ever be at the first: memory nobody writes costs nothing, and growing
                    // copied what there was with the renderer kept out, up to 7 MB in the middle of a race.)
                    if (d.room == 0) d.bytes.reserve(size_t{kMost[r]} * kBytes[r]);
                    d.bytes.resize(size_t(room) * kBytes[r]);
                    give(d, d.room, room - d.room);
                    d.room = room;
                } catch (const std::bad_alloc&) {  // (the lists it was for stay with their frames; asked for again by the next)
                    d.wanted = d.room;
                }
            }
            size_t kept = 0;
            for (const Freed& x : d.freed) {
                if (x.frame + kFramesWaiting < number) give(d, x.at, x.n);
                else d.freed[kept++] = x;
            }
            d.freed.resize(kept);
        }
        f.kept_tiny = data_[kTiny].room, f.kept_small = data_[kSmall].room, f.kept_indices = data_[kIndices].room;
    }
    // Room for `n`; kNone where there is none yet (asked for from the next frame on) or no more.
    uint32_t place(Row r, uint32_t n) {
        Data& d = data_[r];
        for (auto it = d.free.begin(); it != d.free.end(); ++it) {
            if (it->second < n) continue;
            const uint32_t at = it->first, left = it->second - n;
            d.free.erase(it);
            if (left) d.free.emplace(at + n, left);
            return at;
        }
        const uint64_t wanted = uint64_t{d.room} + std::max(n, kStep);
        if (wanted <= kMost[r]) d.wanted = uint32_t(wanted);
        else full_ = true;
        return kNone;
    }
    void write(Row r, uint32_t at, const void* from, uint32_t n) {
        if (!n) return;
        std::lock_guard l(lock_);
        std::memcpy(data_[r].bytes.data() + size_t(at) * kBytes[r], from, size_t(n) * kBytes[r]);
        data_[r].top = std::max(data_[r].top, at + n);
        if (log_.size() == kLog) log_.clear(), log_from_ = serial_;
        log_.push_back({r, at, n});
        ++serial_;
    }
    void release(Row r, uint32_t at, uint32_t n, uint64_t frame) { data_[r].freed.push_back({frame, at, n}); }
    // Whether something found no room since the last call.
    bool take_full() { return std::exchange(full_, false); }
    uint64_t serial() const { return serial_; }
    // Bytes of the rows, and of them those ever written.
    size_t room_bytes() const { return data_[kTiny].room * kBytes[kTiny] + data_[kSmall].room * kBytes[kSmall] + data_[kIndices].room * kBytes[kIndices]; }
    size_t used_bytes() const { return data_[kTiny].top * kBytes[kTiny] + data_[kSmall].top * kBytes[kSmall] + data_[kIndices].top * kBytes[kIndices]; }
    const uint8_t* at(Row r, uint32_t i) const { return data_[r].bytes.data() + size_t(i) * kBytes[r]; }
    const TinyVertex* tiny() const { return reinterpret_cast<const TinyVertex*>(data_[kTiny].bytes.data()); }
    const SmallVertex* small() const { return reinterpret_cast<const SmallVertex*>(data_[kSmall].bytes.data()); }
    const uint32_t* indices() const { return reinterpret_cast<const uint32_t*>(data_[kIndices].bytes.data()); }

    // ---- the renderer's thread
    // What the GPU's buffers hold: a row's `room` is set to 0 when its buffer is made anew.
    struct Held {
        uint64_t serial = 0;
        uint32_t room[kRows] = {};  // how far each row has been brought up to `serial`
    };
    // Bring a buffer's rows (their first element at to[]) up to what frame `f` draws. Returns the bytes written.
    size_t copy(const Frame& f, Held& held, uint8_t* const (&to)[kRows]) {
        const uint32_t room[kRows] = {f.kept_tiny, f.kept_small, f.kept_indices};
        if (room[kTiny] == 0 && room[kSmall] == 0 && room[kIndices] == 0) return 0;
        std::lock_guard l(lock_);
        size_t bytes = 0;
        const auto put = [&](unsigned r, uint32_t first, uint32_t n, uint32_t end) {
            if (first >= end) return;
            n = std::min(n, end - first);
            std::memcpy(to[r] + size_t(first) * kBytes[r], data_[r].bytes.data() + size_t(first) * kBytes[r], size_t(n) * kBytes[r]);
            bytes += size_t(n) * kBytes[r];
        };
        if (held.serial < log_from_) std::fill(std::begin(held.room), std::end(held.room), 0u);
        // What was written since to the room it knows; and of a row's new room all that has been written.
        // (It was everything again, the room nobody had written to as well, whenever one row grew.)
        uint32_t known[kRows];
        for (unsigned r = 0; r < kRows; ++r) known[r] = std::min(held.room[r], room[r]);
        if (known[kTiny] | known[kSmall] | known[kIndices])
            for (size_t i = size_t(held.serial - log_from_); i < log_.size(); ++i) put(log_[i].row, log_[i].at, log_[i].n, known[log_[i].row]);
        for (unsigned r = 0; r < kRows; ++r) put(r, known[r], data_[r].top, std::min(room[r], data_[r].top));
        // (All written so far, those of later frames too: what a place holds changes only once this frame can't name it.)
        held.serial = serial_;
        std::memcpy(held.room, room, sizeof room);
        return bytes;
    }

private:
    static constexpr uint32_t kMost[kRows] = {1u << 18, 1u << 17, 1u << 20};  // 15 MB, 10 MB, 4 MB
    static constexpr uint32_t kStep = 1u << 13;
    static constexpr uint32_t kLeast[kRows] = {1u << 16, 1u << 15, 1u << 18};  // the first room (each longer one makes the renderer's buffers anew)
    // Frames a place outlives its last use by: two queued, one being drawn and the one kept for the pictures between.
    static constexpr uint64_t kFramesWaiting = 8;
    static constexpr size_t kLog = 4096;
    struct Freed {
        uint64_t frame;
        uint32_t at, n;
    };
    struct Data {
        PodBuffer<uint8_t> bytes;
        std::map<uint32_t, uint32_t> free;  // where, how many
        std::vector<Freed> freed;
        uint32_t room = 0, wanted = 0;
        uint32_t top = 0;  // the end of what has been written
    };
    struct Write {
        unsigned row;
        uint32_t at, n;
    };
    static void give(Data& d, uint32_t at, uint32_t n) {
        auto next = d.free.lower_bound(at);
        if (next != d.free.end() && at + n == next->first) n += next->second, next = d.free.erase(next);
        if (next != d.free.begin())
            if (const auto before = std::prev(next); before->first + before->second == at) {
                before->second += n;
                return;
            }
        d.free.emplace_hint(next, at, n);
    }
    std::mutex lock_;
    Data data_[kRows];
    std::vector<Write> log_;
    uint64_t serial_ = 0, log_from_ = 0;  // writes made; the first in log_
    bool full_ = false;
};
inline KeptGeometry& kept_geometry() {
    static KeptGeometry& g = *new KeptGeometry;  // (never destroyed: the GPU thread is detached)
    return g;
}

// A frame's vertex or index by its number in the row its draws see (the recorder's thread).
inline const TinyVertex& tiny_vertex(const Frame& f, uint32_t i) { return i < f.kept_tiny ? kept_geometry().tiny()[i] : f.tiny[i - f.kept_tiny]; }
inline const SmallVertex& small_vertex(const Frame& f, uint32_t i) {
    return i < f.kept_small ? kept_geometry().small()[i] : f.small[i - f.kept_small];
}
inline uint32_t frame_index(const Frame& f, uint32_t i) { return i < f.kept_indices ? kept_geometry().indices()[i] : f.indices[i - f.kept_indices]; }

}  // namespace mkdd::gx
