// Display lists kept by what they hold (gpu.cpp).
//
// A game calls the same few display lists over and over with the same bytes: a four-view race frame
// calls 1,953 of them, 301 distinct (1.2 MB), and the next frame most of the same ones again. Each
// used to be copied as it was called and read command by command every time. Here a list is kept
// once, with an identity (its StoredList): as long as its memory holds the same bytes, compared
// whole at every call, the call names the one kept, and what was worked out from its bytes (where
// its commands are, the vertices its primitives make) is worked out once.
//
// Two stores: the guest's side has one, which compares and copies as calls are sent (ListScan), and
// hands the decoder the kept lists; the decoder has its own for calls that come without (replays,
// tests, MKDD_GPU_COPY_LISTS=0), comparing as it reaches them. A StoredList's `bytes` never change:
// a list whose memory changed becomes a new one, and the old one is given to `retire`, whose owner
// frees it once the decoder has passed the calls that name it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include "memory_watch.hpp"
#include "recorder.hpp"
#include "same_bytes.hpp"

namespace mkdd {

struct StoredList {
    uint32_t address = 0, size = 0;  // physical, 32-byte aligned, as the decoder takes them
    std::unique_ptr<uint8_t[]> bytes;
    // ---- the store's owner's
    uint64_t called = 0;     // the store's count of calls at the last one
    uint64_t stamp = 0;      // its memory's, while that has held these bytes (memory_watch.hpp)
    uint32_t calls = 0;      // since these bytes were kept
    uint8_t short_lives = 0;  // how many times running the list was kept and hardly called before it changed
    uint32_t pass_over = 0;  // calls still to leave to a plain copy (it changes at nearly every call)
    StoredList* next = nullptr;
    // The list called after this one last time, which mostly is called after it again: only for fetching ahead
    // (it may be gone since; nothing here is read through).
    struct {
        const void* list = nullptr;
        const uint8_t *bytes = nullptr, *live = nullptr;
    } after;
    // The guest's scan of it (gpu.cpp's ListScan): its CP register writes and the vertex sizes its length went by.
    struct CpWrite {
        uint8_t reg;
        uint32_t value;
    };
    bool scanned = false, scan_mixed = false;  // mixed: primitives and CP writes both, walked again every time
    uint8_t scan_formats = 0;                  // a bit for each vertex format its primitives have
    std::array<unsigned, 8> scan_sizes{};
    std::vector<CpWrite> scan_cp;
    uint64_t scan_after = 0;  // the scan's registers' serial right after its writes: the same still, they change nothing
    // ---- the decoder's (its thread's alone)
    uint8_t apart[64] = {};  // (a cache line between the two threads' fields)
    uint32_t decoded = 0;
    enum class Kind : uint8_t { unknown, state, primitives, other } kind = Kind::unknown;
    uint8_t keep_failed = 0;
    std::vector<uint32_t> program;   // Kind::state: its register writes (gpu.cpp's compile_state_list)
    uint64_t cp_after = 0;           // the decoder's CP serial right after them
    bool cp_settles = false;         // it has CP writes, and right after them none of them changes anything
    gx::ListShapesPtr shapes;        // Kind::primitives: what its primitives draw (recorder.cpp)
};

class ListStore {
public:
    // The kept list with the bytes `live` holds now (`size` > 0), kept now if it is new or changed;
    // null for one that changes at nearly every call (the caller copies it). retire(StoredList*)
    // takes ownership of one no longer named by later calls.
    // Whether `live` is the game's memory at `address`, whose writes may be told (memory_watch.hpp):
    // then a list in memory not written to since isn't read again.
    template <class Retire>
    StoredList* at(uint32_t address, uint32_t size, const uint8_t* live, Retire&& retire) {
        ++calls_;
        StoredList** slot = &heads_[bucket(address, size)];
        while (*slot && ((*slot)->address != address || (*slot)->size != size)) slot = &(*slot)->next;
        StoredList* l = *slot;
        if (l) {
            if (l->pass_over) {
                --l->pass_over, l->called = calls_;
                return nullptr;
            }
            // (What the next call will compare is on its way from memory while this one is compared.)
            fetch_ahead(l->after.list);
            if (memory_same(address, size, l->stamp)) [[likely]] {
                if (differs && !same_bytes(l->bytes.get(), live, size) && memory_same(address, size, l->stamp)) [[unlikely]] differs(address);
                l->called = calls_, ++l->calls;
                note_order(l, live);
                return l;
            }
            l->stamp = memory_stamp(address, size);  // (before the bytes are read)
            fetch_ahead(l->after.bytes), fetch_ahead(l->after.live);
            if (same_bytes(l->bytes.get(), live, size)) [[likely]] {
                l->called = calls_, ++l->calls;
                note_order(l, live);
                return l;
            }
        }
        const uint64_t stamp = l ? l->stamp : memory_stamp(address, size);
        std::unique_ptr<StoredList> made(new (std::nothrow) StoredList);
        if (made) made->bytes.reset(new (std::nothrow) uint8_t[size]);
        if (!made || !made->bytes) return nullptr;  // (no memory left: this call goes on without, as one that isn't kept)
        made->address = address, made->size = size;
        std::memcpy(made->bytes.get(), live, size);
        made->called = calls_, made->calls = 1, made->stamp = stamp;
        bytes_ += size;
        if (l) {
            made->short_lives = l->calls < 3 ? uint8_t(l->short_lives + 1) : uint8_t(0);
            if (made->short_lives >= 4) made->short_lives = 2, made->pass_over = 64;
            made->next = l->next;
            bytes_ -= l->size;
            if (last_ == l) last_ = nullptr;
            retire(l);
        }
        *slot = made.release();
        StoredList* const now = *slot;
        note_order(now, live);
        if ((calls_ & 0xFFFF) == 0 || bytes_ > kMostBytes) sweep(now, retire);  // (last_ is `now`, which stays)
        return now;
    }
    template <class Retire>
    void clear(Retire&& retire) {
        for (StoredList*& head : heads_)
            for (; head;) {
                StoredList* const l = head;
                head = l->next;
                retire(l);
            }
        bytes_ = 0, last_ = nullptr;
    }
    size_t bytes() const { return bytes_; }
    void (*differs)(uint32_t address) = nullptr;  // checking: a list said to be unwritten is compared, and told here

private:
    void note_order(StoredList* l, const uint8_t* live) {
        if (last_ && last_->after.list != l) last_->after = {l, l->bytes.get(), live};
        last_ = l;
    }
    static constexpr size_t kMostBytes = size_t{12} << 20;
    static size_t bucket(uint32_t address, uint32_t size) {
        return ((address >> 5) * 0x9E3779B1u ^ size * 0x85EBCA77u) >> 20;  // 4096 of them
    }
    // Those not called for a long while (a few hundred frames), and past kMostBytes the longest unused, go.
    template <class Retire>
    void sweep(const StoredList* but, Retire& retire) {
        for (uint64_t age = uint64_t{1} << 18;; age /= 4) {
            for (StoredList*& head : heads_)
                for (StoredList** slot = &head; *slot;) {
                    StoredList* const l = *slot;
                    if (l == but || calls_ - l->called < age) {
                        slot = &l->next;
                        continue;
                    }
                    *slot = l->next;
                    bytes_ -= l->size;
                    retire(l);
                }
            if (bytes_ <= kMostBytes / 4 * 3 || age == 0) return;
        }
    }
    std::array<StoredList*, 4096> heads_{};
    StoredList* last_ = nullptr;  // the last one returned
    uint64_t calls_ = 0;
    size_t bytes_ = 0;
};

}  // namespace mkdd
