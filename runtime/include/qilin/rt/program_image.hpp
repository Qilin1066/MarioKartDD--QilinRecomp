// The program's own code and constants, read from the disk before they are needed.
//
// The system reads a program's file a page at a time, as each is first touched. The first time a piece of the
// game's code runs, the thread that runs it stands still for that read: a fraction of a millisecond on a good
// disk, tens to hundreds of them on one that other programs are writing to, or in a run just after an update,
// when none of the file is in memory yet.
#pragma once

#include <cstddef>
#include <cstdint>

namespace qilin::rt {

// On a thread of its own, at once: all of the program fetched in one go, then a byte of each page touched, so
// the game's threads don't even have the small faults. Nothing if the system has no thread or no such call.
// It ends without a word at the first page that can't be read (a bad place on the disk, a stick pulled out, a file
// cut short): the game may never need that one. And where memory is short: what is read then puts something else out.
void fetch_program_image();
// (What the thread does: the bytes gone through. `least_free`: the memory that has to stay free; 0: not looked at.)
constexpr size_t kLeastFree = size_t{256} << 20;
size_t fetch_program_image_now(size_t least_free = kLeastFree);
// (Its reading: a byte of each page, by the system, which answers for one that can't be read where a read of our own
// would end the program. The bytes from `at` to the end or to the first such page.)
size_t read_pages(const uint8_t* at, size_t size);

}  // namespace qilin::rt
