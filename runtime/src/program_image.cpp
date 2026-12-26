// program_image.hpp.
#include "qilin/rt/program_image.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <system_error>
#include <vector>

#include "qilin/rt/flight.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <unistd.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace qilin::rt {
namespace {

struct Range {
    const uint8_t* at;
    size_t size;
    bool written_to;  // (while this runs: asked for, not read)
};
size_t page_size() {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
#else
    const long asked = sysconf(_SC_PAGESIZE);
    return asked > 0 ? static_cast<size_t>(asked) : 4096;
#endif
}

// The parts of this program (or library: the app's) that are read from its file and may be read here.
std::vector<Range> parts() {
    std::vector<Range> found;
#if defined(_WIN32)
    const auto* const base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s)
        if ((s->Characteristics & IMAGE_SCN_MEM_READ) && !(s->Characteristics & IMAGE_SCN_MEM_DISCARDABLE) && s->SizeOfRawData)
            found.push_back({base + s->VirtualAddress, std::min<size_t>(s->SizeOfRawData, s->Misc.VirtualSize), (s->Characteristics & IMAGE_SCN_MEM_WRITE) != 0});
#elif defined(__APPLE__)
    Dl_info info{};
    if (!dladdr(reinterpret_cast<const void*>(&fetch_program_image_now), &info) || !info.dli_fbase) return found;
    const auto* const header = static_cast<const mach_header_64*>(info.dli_fbase);
    const auto* const base = static_cast<const uint8_t*>(info.dli_fbase);
    const auto* command = reinterpret_cast<const uint8_t*>(header + 1);
    uint64_t text = 0;
    for (int pass = 0; pass < 2; ++pass) {  // (__TEXT's address first: the others lie as far from it as they were linked)
        const uint8_t* at = command;
        for (uint32_t i = 0; i < header->ncmds; ++i) {
            const auto* const c = reinterpret_cast<const load_command*>(at);
            if (c->cmd == LC_SEGMENT_64) {
                const auto* const s = reinterpret_cast<const segment_command_64*>(at);
                if (pass == 0 && s->fileoff == 0 && s->filesize) text = s->vmaddr;
                if (pass == 1 && s->filesize && (s->initprot & 1))
                    found.push_back({base + (s->vmaddr - text), static_cast<size_t>(std::min(s->filesize, s->vmsize)), (s->initprot & 2) != 0});
            }
            at += c->cmdsize;
        }
    }
#else
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* to) {
            const auto here = reinterpret_cast<uintptr_t>(&fetch_program_image_now);
            const auto in = [&](const ElfW(Phdr)& p) { return here - (info->dlpi_addr + p.p_vaddr) < p.p_memsz; };
            if (std::none_of(info->dlpi_phdr, info->dlpi_phdr + info->dlpi_phnum, [&](const ElfW(Phdr)& p) { return p.p_type == PT_LOAD && in(p); })) return 0;
            for (int i = 0; i < info->dlpi_phnum; ++i) {
                const ElfW(Phdr)& p = info->dlpi_phdr[i];
                if (p.p_type == PT_LOAD && (p.p_flags & PF_R) && p.p_filesz)
                    static_cast<std::vector<Range>*>(to)->push_back({reinterpret_cast<const uint8_t*>(info->dlpi_addr + p.p_vaddr), static_cast<size_t>(p.p_filesz), (p.p_flags & PF_W) != 0});
            }
            return 1;
        },
        &found);
#endif
    return found;
}

// Asked for in one go: the system reads it in large pieces.
void ask_for(const Range& r, size_t page) {
#if defined(_WIN32)
    (void)page;
    struct Entry {  // (WIN32_MEMORY_RANGE_ENTRY: the headers have it for Windows 8 and up alone)
        void* at;
        SIZE_T size;
    };
    using Prefetch = BOOL(WINAPI*)(HANDLE, ULONG_PTR, Entry*, ULONG);
    static const auto prefetch =
        reinterpret_cast<Prefetch>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "PrefetchVirtualMemory")));
    Entry e{const_cast<uint8_t*>(r.at), r.size};
    if (prefetch) (void)prefetch(GetCurrentProcess(), 1, &e, 0);
#else
    const auto from = reinterpret_cast<uintptr_t>(r.at) & ~(uintptr_t{page} - 1), to = reinterpret_cast<uintptr_t>(r.at) + r.size;
    (void)madvise(reinterpret_cast<void*>(from), to - from, MADV_WILLNEED);
#endif
}

// Whether less than `least` bytes are free (on macOS: whether the system says it is short of memory).
bool memory_short(uint64_t least) {
    if (!least) return false;
#if defined(_WIN32)
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) && m.ullAvailPhys < least;
#elif defined(__APPLE__)
    int level = 0;  // 1: normal, 2: warning, 4: critical
    size_t size = sizeof level;
    return sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &size, nullptr, 0) == 0 && level > 1;
#else
    std::FILE* const f = std::fopen("/proc/meminfo", "re");
    if (!f) return false;
    char line[128];
    unsigned long long kb = 0;
    bool known = false;
    while (!known && std::fgets(line, sizeof line, f)) known = std::sscanf(line, "MemAvailable: %llu", &kb) == 1;
    std::fclose(f);
    return known && kb * 1024 < least;
#endif
}

// Reads bytes of ours through the system.
class QuietReader {
public:
    static constexpr size_t kAtOnce = 64;
    QuietReader(const QuietReader&) = delete;
    QuietReader& operator=(const QuietReader&) = delete;
#if defined(_WIN32)
    // (The pages come into this program's own memory, as by a read of its own: looked at with QueryWorkingSetEx. The
    // file read through the system's cache instead would fill that, which a program's pages don't come from.)
    QuietReader() = default;
    // How many of the first of them could be read.
    size_t read(const std::array<const uint8_t*, kAtOnce>& at, size_t n) {
        uint8_t byte = 0;
        for (size_t i = 0; i < n; ++i)
            if (!ReadProcessMemory(GetCurrentProcess(), at[i], &byte, 1, nullptr)) return i;
        return n;
    }
#else
    // Through a pipe of its own: a write from memory that can't be read is refused (EFAULT), or ends before it.
    QuietReader() {
        if (pipe(ends_) != 0) ends_[0] = ends_[1] = -1;
        for (const int end : ends_)
            if (end >= 0) (void)fcntl(end, F_SETFD, FD_CLOEXEC);
    }
    ~QuietReader() {
        for (const int end : ends_)
            if (end >= 0) close(end);
    }
    size_t read(const std::array<const uint8_t*, kAtOnce>& at, size_t n) {
        if (ends_[0] < 0) return 0;
        std::array<iovec, kAtOnce> from{};
        for (size_t i = 0; i < n; ++i) from[i] = {const_cast<uint8_t*>(at[i]), 1};
        ssize_t in = 0, out = 0;
        do in = write_from(from.data(), n);
        while (in < 0 && errno == EINTR);
        if (in <= 0) {  // (Linux refuses all that go into one page of the pipe for one that is bad: each by itself, up to that)
            size_t good = 0;
            while (n > 1 && good < n && read({at[good]}, 1) == 1) ++good;
            return good;
        }
        std::array<uint8_t, kAtOnce> bytes;
        for (ssize_t left = in; left > 0; left -= out) {  // (emptied for the next)
            do out = ::read(ends_[0], bytes.data(), static_cast<size_t>(left));
            while (out < 0 && errno == EINTR);
            if (out <= 0) return 0;
        }
        return static_cast<size_t>(in);
    }

private:
    ssize_t write_from(const iovec* from, size_t n) {
#if defined(__linux__)
        // The system asked directly: AddressSanitizer looks at what writev() is given, and a page may begin in the gap
        // it leaves between two variables.
        return static_cast<ssize_t>(syscall(SYS_writev, ends_[1], from, n));
#else
        return writev(ends_[1], from, static_cast<int>(n));
#endif
    }

    int ends_[2] = {-1, -1};
#endif
};

// read_pages; `least_free` looked at every few megabytes.
size_t read_pages(QuietReader& reader, const uint8_t* at, size_t size, size_t page, uint64_t least_free) {
    std::array<const uint8_t*, QuietReader::kAtOnce> next{};
    size_t looked = 0;
    for (size_t done = 0; done < size;) {
        if (done - looked >= size_t{4} << 20) {
            looked = done;
            if (memory_short(least_free)) return done;
        }
        // (A page's end where the range begins inside one: then each is another page.)
        const size_t inside = reinterpret_cast<uintptr_t>(at + done) & (page - 1);
        size_t n = 0, to = done;
        while (n < next.size() && to < size) next[n++] = at + to, to += page - (n == 1 ? inside : 0);
        const size_t got = reader.read(next, n);
        if (got < n) return static_cast<size_t>(next[got] - at);
        done = std::min(to, size);
    }
    return size;
}

}  // namespace

size_t read_pages(const uint8_t* at, size_t size) {
    QuietReader reader;
    return read_pages(reader, at, size, page_size(), 0);
}

size_t fetch_program_image_now(size_t least_free) {
    const size_t page = page_size();
    size_t bytes = 0;
    const std::vector<Range> all = parts();
    uint64_t wanted = least_free;
    for (const Range& r : all) wanted += least_free ? r.size : 0;
    if (memory_short(wanted)) return 0;
    for (const Range& r : all) ask_for(r, page);  // (a page that can't be read is passed over in silence)
    QuietReader reader;
    for (const Range& r : all) {
        if (r.written_to) continue;
        const size_t got = read_pages(reader, r.at, r.size, page, least_free);
        bytes += got;
        if (got < r.size) break;
    }
    return bytes;
}

void fetch_program_image() {
    try {
        start_thread([] {
            static constexpr flight::Stage kFetching{"reading the program from the disk ahead of need", flight::Kind::background};
            set_thread_role("the program's fetcher");
            flight::begin(kFetching);
            try {
                (void)fetch_program_image_now();
            } catch (const std::exception&) {}  // (no memory for the list: read as it is needed)
        }).detach();
    } catch (const std::system_error&) {}
}

}  // namespace qilin::rt
