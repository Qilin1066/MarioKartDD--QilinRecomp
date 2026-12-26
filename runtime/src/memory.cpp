#include "qilin/rt/memory.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace qilin::rt {

namespace {
// 4 GB, and 64 KB on either side that are never backed: an access of up to 8 bytes at the top of the
// space (lifted code reads 8 at once) faults there instead of running past the reservation.
constexpr uint64_t kSpace = uint64_t{1} << 32, kGuard = 65536, kReserved = kGuard + kSpace + kGuard;
#if defined(__linux__)
// Linux backs memory with 2 MB pages where a stretch is aligned to them and asks (commit): the
// guest's 24 MB then take a dozen of the processor's page entries instead of six thousand.
constexpr uint64_t kLargePage = uint64_t{2} << 20;
#endif
}

GuestMemory::~GuestMemory() {
    if (!base_) return;
#if defined(_WIN32)
    VirtualFree(base_ - kGuard, 0, MEM_RELEASE);
#else
    munmap(base_ - kGuard, kReserved);
#endif
}

bool GuestMemory::reserve() {
    if (base_) return true;
#if defined(_WIN32)
    void* p = VirtualAlloc(nullptr, kReserved, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) return false;
#else
#if defined(__linux__)
    constexpr uint64_t spare = kLargePage;
#else
    constexpr uint64_t spare = 0;
#endif
    void* p = mmap(nullptr, kReserved + spare, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return false;
#if defined(__linux__)
    // The part of it whose address 0 (after the guard) is aligned is kept, what is before and after given back.
    auto* const from = static_cast<uint8_t*>(p);
    const uint64_t before = (kLargePage - (reinterpret_cast<uintptr_t>(from) + kGuard) % kLargePage) % kLargePage;
    if (before) munmap(from, before);
    if (spare - before) munmap(from + before + kReserved, spare - before);
    p = from + before;
#endif
#endif
    base_ = static_cast<uint8_t*>(p) + kGuard;  // (before address 0 as well: a null register less a displacement, cpu.hpp's At)
    return true;
}

bool GuestMemory::commit(uint32_t address, uint32_t size) {
    if (!base_ || size == 0 || uint64_t{address} + size > kSpace) return false;
#if defined(_WIN32)
    return VirtualAlloc(base_ + address, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
    // mprotect needs page-aligned bounds.
    const long system_page = sysconf(_SC_PAGESIZE);
    if (system_page <= 0) return false;
    const uint64_t page = static_cast<uint64_t>(system_page);
    const uint64_t lo = address & ~(page - 1), hi = (uint64_t{address} + size + page - 1) & ~(page - 1);
    if (mprotect(base_ + lo, hi - lo, PROT_READ | PROT_WRITE) != 0) return false;
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    if (hi - lo >= kLargePage) (void)madvise(base_ + lo, hi - lo, MADV_HUGEPAGE);  // (refused: small pages, as before)
#endif
    return true;
#endif
}

}  // namespace qilin::rt
