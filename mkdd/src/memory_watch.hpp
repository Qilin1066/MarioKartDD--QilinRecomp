// Which of the game's memory has been written to, told by the processor (memory_watch.cpp).
//
// The recorder keeps what it made of display lists, vertex arrays and textures for as long as their memory
// holds the same bytes, and to know that it read all of them again every frame: megabytes that had been
// written once, as the course was loaded. Here a page that has been left alone for a while is made read-only;
// the first write to it faults, makes it writable again and is counted. While the counts stand still nothing
// was written, and nothing need be read. A page written to again and again is left writable for longer and
// longer, and what lies in it is compared as before.
//
// A stamp is the sum of the counts of the pages some bytes lie in, taken while all of them are read-only.
// Counts only grow, so the same sum later says that none of the pages was written to in between.
//
// The system's own writes into such a page (a file read straight into the game's memory) don't fault, they
// fail: open_memory around the place first.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mkdd {

namespace watch_detail {
constexpr uint32_t kMostPages = 24u << 20 >> 12;  // (4 KB pages; a system's larger ones are fewer)
struct Page {
    std::atomic<uint32_t> count{0};   // odd: read-only. One more each time it is made so, and each time it is opened
    std::atomic<uint32_t> opened{0};  // the frame it was last written to in
    std::atomic<uint8_t> wait{5};     // read-only again once 1 << wait frames have passed since
};
extern Page pages[kMostPages];
extern unsigned page_shift;
extern uint32_t memory_size;  // 0: not watching
extern std::atomic<uint64_t> openings;
}  // namespace watch_detail

// Watch the `size` bytes at `memory` (whole pages, readable and writable): false where it can't be done.
// `faults_come`: the program's own handler asks watch_fault (elsewhere than on Windows, where this sees to it).
bool start_memory_watch(uint8_t* memory, uint32_t size, bool faults_come);
bool memory_watched();

// The stamp of the bytes at `at` (their offset in the memory), whose pages are now read-only; 0 if one of them
// was written to lately, or none can be made so. Take it before reading the bytes it is to stand for.
uint64_t memory_stamp(uint32_t at, uint32_t size);
// Whether the bytes are as they were when `stamp` was given for them.
inline bool memory_same(uint32_t at, uint32_t size, uint64_t stamp) {
    using namespace watch_detail;
    if (!stamp) return false;
    uint64_t now = 0;
    for (uint32_t p = at >> page_shift, last = (at + size - 1) >> page_shift; p <= last; ++p) now += pages[p].count.load(std::memory_order_acquire);
    return now == stamp;
}
// One more each time pages are opened: while it stands still, whatever was the same still is.
inline uint64_t memory_openings() { return watch_detail::openings.load(std::memory_order_acquire); }
// As if the bytes had been written to: for writes the system makes.
void open_memory(uint32_t at, uint32_t size);
// Another frame has been recorded.
void next_watch_frame();

// A store refused at `address` (no other fault: it would be made again for ever): true if it was a write to a page made read-only here, which can now go on.
bool watch_fault(const void* address);

struct WatchCounts {
    uint64_t faults, closes, closed_pages;  // pages opened by a write, system calls that closed some, closed now
};
WatchCounts watch_counts();

}  // namespace mkdd
