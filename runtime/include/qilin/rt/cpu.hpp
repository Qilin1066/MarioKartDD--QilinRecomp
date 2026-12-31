// The guest CPU state and memory access that lifted code compiles against.
//
// Lifted functions take a `Cpu&`. Inside a function the guest registers live in
// host locals; they are written back to the Cpu, and read again, only around
// calls and returns, where another function can see them
// (docs/recompiler-core.md, "Lifter").
//
// Runtime code: no std::format here (macOS 10.15, see CMakeLists.txt).
#pragma once

#if defined(QILIN_LIFTED_TEXT) && (defined(__GNUC__) || defined(__clang__))
// Lifted code is being compiled, which needs neither <atomic> nor <cmath> (nor does anything below but
// MSVC's part): they were half of this header's time, once for each of the player's 66 files.
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#else
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>  // __cpuid, __iso_volatile_load8
#if defined(__AVX2__) || defined(_M_X64)
#include <immintrin.h>  // fused(): MSVC's std::fma is a call even with /arch:AVX2
#endif
#endif
// Single mode's paired singles as vectors (ps::V, at the end): which implementation.
#if defined(QILIN_PS_SCALAR)
#define QILIN_PS_IMPL 0
#elif defined(QILIN_PS_NEON_SHIM) || defined(__aarch64__) || defined(_M_ARM64)
#define QILIN_PS_IMPL 2
#elif defined(__x86_64__) || defined(_M_X64)
#define QILIN_PS_IMPL 1
#else
#define QILIN_PS_IMPL 0
#endif
#if QILIN_PS_IMPL == 1
#include <emmintrin.h>
#if defined(__SSE4_1__) || defined(__AVX__)
#define QILIN_PS_SSE41 1
#include <smmintrin.h>
#endif
#if defined(__FMA__) && !defined(__clang__)  // (Clang's is half a second of a lifted file's compile; MSVC's comes in above)
#include <immintrin.h>
#endif
#elif QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)  // (the shim: the NEON code run on x86 by tests)
#include <arm_neon.h>
#endif

namespace qilin::rt::math {
#if defined(__GNUC__) || defined(__clang__)
[[gnu::always_inline]] inline double fabs(double v) { return __builtin_fabs(v); }
[[gnu::always_inline]] inline float fabs(float v) { return __builtin_fabsf(v); }
[[gnu::always_inline]] inline double fma(double a, double b, double c) { return __builtin_fma(a, b, c); }
[[gnu::always_inline]] inline float fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
[[gnu::always_inline]] inline double nearbyint(double v) { return __builtin_nearbyint(v); }
#else
using std::fabs, std::fma, std::nearbyint;
#endif
}  // namespace qilin::rt::math

// The lifted code's hottest helpers are forced inline: in a large lifted
// function the compiler's own limits otherwise leave a call (and its register
// spills) behind every load and store. Their rare paths stay out of line.
#if defined(_MSC_VER) && !defined(__clang__)
// A generated file with a very large function (main.cpp's kLargeCode: the movie decoder's) says so,
// and MSVC then weighs each call itself: with everything forced inline its optimiser took over 7 GB
// for that one file, 1.3 GB so. (Clang and GCC compile the same code either way.)
#if defined(QILIN_LARGE_FUNCTIONS)
#define QILIN_INLINE inline
#else
#define QILIN_INLINE __forceinline
#endif
#define QILIN_APART_FN __declspec(noinline)
#define QILIN_OUTLINE __declspec(noinline) inline
#define QILIN_COLD_OUTLINE __declspec(noinline) inline  // MSVC has no "cold"
#else
#define QILIN_INLINE [[gnu::always_inline]] inline
#define QILIN_APART_FN [[gnu::noinline]]
#define QILIN_OUTLINE [[gnu::noinline]] inline
#define QILIN_COLD_OUTLINE [[gnu::noinline, gnu::cold]] inline
#endif
// The floating-point helpers' rare paths (a NaN, a denormal, a tie), called from every
// check in single-mode code. With the usual convention such a call clobbers every
// vector register (all of them on x86-64 SysV, all but d8-d15's low halves on ARM64),
// so the lifted function keeps its floats on the stack around each of hundreds of
// checks, though the call almost never happens. Clang's preserve_all makes the rare
// path save what it uses instead. (GCC and MSVC have no such convention; Windows x64
// keeps xmm6-xmm15 anyway. Apple's Clang is left out until checked.)
// A single-mode function's double version (lift.cpp): taken only when a register
// holds a double where floats were expected, which hardly ever happens. Compiled
// for the functions a race runs, the others' go to run_double (at the end of this
// file). Out of the hot code's way, and
// built for size where the compiler can be told so per function (GCC's cold
// implies it; MSVC has no such attribute).
#if defined(__clang__)
#define QILIN_TWIN [[gnu::cold, clang::minsize]]
#elif defined(__GNUC__)
#define QILIN_TWIN [[gnu::cold]]
#else
#define QILIN_TWIN
#endif
// Not on x86-64 with AVX: Clang (17 to 23 at least) saves the ymm registers such a function
// uses, as preserve_all asks, then ends it with a vzeroupper all the same, which zeroes the
// upper halves of every ymm register its caller kept across the call (found by Billy Hatcher
// QilinRecomp's sequence test: an stmw stored zeros for guest registers held there). The usual
// convention there, under its own mangled name (abi_tag), so that a caller built with AVX
// never links to a copy from a file built without it, which keeps the other convention.
// (Without AVX only from Clang 22 on: 19 and 21 at least end such a function with a "pop rcx" that
// should only move the stack pointer, and the caller's value in rcx is gone. Seen in read16_any.)
#if defined(__clang__) && !defined(__apple_build_version__) && __clang_major__ >= 17 && defined(__x86_64__) && defined(__AVX__)
#define QILIN_RARE [[gnu::abi_tag("avx")]] QILIN_COLD_OUTLINE
#elif defined(__clang__) && !defined(__apple_build_version__) && ((defined(__x86_64__) && __clang_major__ >= 22) || (defined(__aarch64__) && __clang_major__ >= 17))
#define QILIN_RARE [[clang::preserve_all]] QILIN_COLD_OUTLINE
#else
#define QILIN_RARE QILIN_COLD_OUTLINE
#endif

namespace qilin::rt {

// psq_l and psq_st of the integer types are large, and a function of the movie decoder has
// hundreds: with all of them inline, MSVC's optimiser took over 7 GB for that one file. There
// they are calls, each to one out-of-line instance of the same template (Far).
// (With other compilers a function with very many of them, which no race runs, asks for the calls: psq_load_v<false, true>
// and the like, LiftInput::ints_by_call.)
#if defined(_MSC_VER) && !defined(__clang__)
inline constexpr bool kPsqIntsByCall = true;
#else
inline constexpr bool kPsqIntsByCall = false;
#endif

static_assert(std::endian::native == std::endian::little, "hosts are little-endian; the guest is big-endian");

struct Cpu;
using GuestFn = void (*)(Cpu&);

// Called for an access outside cached MEM1 (hardware registers, the
// write-gather pipe, uncached mirrors, the locked cache), for an indirect call,
// when guest code traps, and when a replaced or dropped function is called
// (the runtime runs its native replacement). Each must not return if it can't
// handle the case.
struct CpuHooks {
    uint32_t (*read)(Cpu&, uint32_t addr, unsigned size);
    void (*write)(Cpu&, uint32_t addr, uint32_t value, unsigned size);
    void (*call)(Cpu&, uint32_t target);  // bctrl / bctr / blrl to a computed address
    void (*trap)(Cpu&, uint32_t pc, const char* why);  // must not return
    void (*replaced)(Cpu&, uint32_t function);         // a function the plan replaces or drops was called
    void (*idle)(Cpu&);  // the back edge of a poll loop: a chance for interrupts to arrive (registers written back)
    void (*poll)(Cpu&);  // the back edge of any other loop, when g_poll_due is set: likewise, with only r1 written back
};

// Safe points in long loops. Interrupts reach lifted code only where it lets
// them (a replaced call, a poll loop); a loop that calls nothing (decompressing
// a file, decoding a movie frame) would hold them back for as long as it runs,
// and the sound's DMA interrupt can't wait 40 ms. So every backward branch
// tests this flag, one load and a branch that is never taken until the
// runtime's clock sets it (about every millisecond, and whenever something
// is due), and then calls hooks->poll. The hook must leave the Cpu as it found
// it (an interrupt's handler saves and restores it; a thread switch comes back
// to the same one): the function's registers stay in its locals, and only the
// stack pointer is written back first, for the handler's frame to go below.
// (On a cache line of its own: every loop reads it, and what the linker put beside it another thread may
// write all the time.)
#if defined(_MSC_VER) && !defined(__clang__)
alignas(128) inline std::atomic<bool> g_poll_due{false};
#else
// (std::atomic<bool> as far as it is used here, without its header. Lifted code only loads it, relaxed. What the
// runtime does with it carries news between threads: a store is never weaker than a release, an exchange is
// sequentially consistent, whatever order is asked for.)
struct PollFlag {
    bool value;
    template <class... Order>
    bool load(Order...) const { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
    template <class... Order>
    void store(bool now, Order...) { __atomic_store_n(&value, now, __ATOMIC_RELEASE); }
    template <class... Order>
    bool exchange(bool now, Order...) { return __atomic_exchange_n(&value, now, __ATOMIC_SEQ_CST); }
    void operator=(bool now) { store(now); }
};
alignas(128) inline PollFlag g_poll_due{false};
#endif
QILIN_INLINE bool poll_due() {
#if defined(_MSC_VER) && !defined(__clang__)
    // (What a relaxed load is on MSVC, as its <atomic> has it: std::atomic's own load is left a call in a large function.)
    return __iso_volatile_load8(reinterpret_cast<const volatile char*>(&g_poll_due)) != 0;
#else
    return __atomic_load_n(&g_poll_due.value, __ATOMIC_RELAXED);
#endif
}

struct Cpu {
    uint32_t r[32] = {};
    uint32_t cr = 0;  // CR0 in the top four bits, as mfcr reads it
    uint32_t lr = 0, ctr = 0;
    uint32_t xer_so = 0, xer_ov = 0, xer_ca = 0, xer_bc = 0;  // XER's bits, one per word
    uint32_t gqr[8] = {};
    double ps0[32] = {}, ps1[32] = {};  // FPRs: ps0 is the double the FP instructions use, ps1 the paired-single half
    uint32_t fpscr = 0;
    uint32_t reserve = 0, reserved = 0;  // lwarx's reservation
    uint8_t* mem = nullptr;              // base of the 4 GB guest address space
    const CpuHooks* hooks = nullptr;

    uint32_t xer() const { return xer_so << 31 | xer_ov << 30 | xer_ca << 29 | (xer_bc & 0x7F); }
    void set_xer(uint32_t v) {
        xer_so = v >> 31;
        xer_ov = (v >> 30) & 1;
        xer_ca = (v >> 29) & 1;
        xer_bc = v & 0x7F;
    }
};

// The safe point's hook, from the block a loop's back edge jumps to (rare: the loop keeps its registers).
QILIN_RARE void poll_now(Cpu& c) { c.hooks->poll(c); }

// The guest is a GameCube: cached MEM1 (0x80000000, 24 MB) and the 16 KB
// locked cache (0xE0000000) are plain host memory at mem + address, kept in
// the guest's byte order; there is no MEM2. Accesses from 0xC0000000 on
// take the slow branch: the uncached mirror of MEM1, the locked cache and the
// write-gather pipe are handled there, the rest (the hardware registers at
// 0xCC000000) by the hooks. Of the bits that tell those addresses from MEM1's one
// is enough, a single instruction on ARM64 (tbnz) and one constant on x86, at each of
// hundreds of thousands of places; nothing lies from 0x40000000 to 0x7FFFFFFF, which
// have it too. Anywhere else nothing backs, so an access faults
// and the crash report names the address.
constexpr uint32_t kSlowBit = 0x40000000u;
QILIN_INLINE bool is_slow(uint32_t a) { return (a & kSlowBit) != 0; }

// The write-gather pipe (0xCC008000-0xCC00801F), if the game's runtime set
// one: stores there go straight to it instead of through the hooks and the
// hardware-register table. A game streams megabytes a second through it, four
// bytes at a time. Only the stores' slow branch looks at it.
using PipeWrite = void (*)(Cpu&, uint32_t value, unsigned size);
inline PipeWrite g_pipe_write = nullptr;
// Where the pipe's next byte goes and where its room ends: a store that doesn't fill it is put there
// without the call. The room is many bursts of 32 (gpu.cpp), but for a byte of 0x40, the command that
// calls a display list: the pipe takes that itself, and copies the list as soon as its burst is full.
inline uint8_t* g_pipe_at = nullptr;
inline uint8_t* g_pipe_end = nullptr;
inline bool is_pipe(uint32_t a) { return (a & ~31u) == 0xCC008000u; }

// A guest address as the instruction has it: a register and a displacement. The host adds the two
// to the memory's base in one addressing mode (without wrapping at 4 GB: the reservation has
// unbacked room on both sides, memory.cpp, so such an access faults, as it did at the wrapped
// address), and whether the access takes the slow branch is the register's test alone, which all
// the accesses through one register share. A register just below the slow range
// would be misjudged: that memory isn't there (the uncached mirror's first 32 KB reached from
// below its start), and the access faults as loudly as the hooks would have stopped. One just below
// MEM1 with a displacement into it takes the slow branch, which has MEM1 too.
struct At {
    uint32_t base;
    int32_t disp;
    operator uint32_t() const { return base + static_cast<uint32_t>(disp); }
};
QILIN_INLINE At at(uint32_t base, int32_t disp) { return {base, disp}; }
QILIN_INLINE At operator+(At a, uint32_t n) { return {a.base, a.disp + static_cast<int32_t>(n)}; }

// Plain memory the slow branch can meet, for an access wholly inside it: the uncached
// mirror of MEM1 (0xC0000000), the same memory as 0x80000000, the locked cache, and MEM1
// itself (At). The address in mem, else 0 (the hooks take it: hardware).
inline uint32_t plain_memory(uint32_t a, unsigned size) {
    if (a - 0xC0000000u <= 0x01800000u - size) return a - 0x40000000u;
    if (a - 0xE0000000u <= 0x4000u - size || a - 0x80000000u <= 0x01800000u - size) return a;
    return 0;
}

// The slow branch of a load or store: the plain memory there (the uncached
// mirrors), the write-gather pipe, or the hooks. One function per size, so that
// each of the hundreds of thousands of places that may take it passes no more
// than the address (and the value). Rare (QILIN_RARE): the lifted function keeps
// its values in the registers any other call would take, so one that only loads,
// stores and computes saves none on entry.
template <unsigned N>
QILIN_RARE uint32_t read_slow(Cpu& c, uint32_t a) {
    const uint32_t m = plain_memory(a, N);
    if (!m) return c.hooks->read(c, a, N);
    if constexpr (N == 1) {
        return c.mem[m];
    } else if constexpr (N == 2) {
        uint16_t v;
        std::memcpy(&v, c.mem + m, 2);
        return std::byteswap(v);
    } else {
        uint32_t v;
        std::memcpy(&v, c.mem + m, 4);
        return std::byteswap(v);
    }
}
// A store to the pipe, put there if it leaves room and isn't such a byte; else false.
template <unsigned N>
QILIN_INLINE bool pipe_put(uint32_t v) {
    uint8_t* const at = g_pipe_at;  // (once: a byte stored may, for all the compiler knows, change it)
    if (g_pipe_end - at <= static_cast<std::ptrdiff_t>(N) || (N == 1 && v == 0x40)) [[unlikely]] return false;
    if constexpr (N == 1) {
        *at = static_cast<uint8_t>(v);
    } else if constexpr (N == 2) {
        const uint16_t s = std::byteswap(static_cast<uint16_t>(v));
        std::memcpy(at, &s, 2);
    } else {
        const uint32_t s = std::byteswap(v);
        std::memcpy(at, &s, 4);
    }
    g_pipe_at = at + N;
    return true;
}
// (All but the pipe with room for it, in a function of its own: the rare convention saves every
// register a call inside might use, 464 bytes on ARM64, and with the calls here each of the pipe's
// stores, tens of thousands a frame, saved and restored them.)
template <unsigned N>
QILIN_RARE void write_slow_other(Cpu& c, uint32_t a, uint32_t v) {
    if (is_pipe(a) && g_pipe_write) return g_pipe_write(c, v, N);
    const uint32_t m = plain_memory(a, N);
    if (!m) return c.hooks->write(c, a, v, N);
    if constexpr (N == 1) {
        c.mem[m] = static_cast<uint8_t>(v);
    } else if constexpr (N == 2) {
        const uint16_t s = std::byteswap(static_cast<uint16_t>(v));
        std::memcpy(c.mem + m, &s, 2);
    } else {
        const uint32_t s = std::byteswap(v);
        std::memcpy(c.mem + m, &s, 4);
    }
}
template <unsigned N>
QILIN_RARE void write_slow(Cpu& c, uint32_t a, uint32_t v) {
    if constexpr (N == 1) v &= 0xFFu;
    if constexpr (N == 2) v &= 0xFFFFu;
    if (is_pipe(a)) {
        if (pipe_put<N>(v)) [[likely]] return;
    }
    write_slow_other<N>(c, a, v);
}

// Lifted code reaches guest memory through `Mem`, the base it took from the Cpu on entry. A
// store through `c.mem + a` could, for all the compiler knows, change the Cpu itself (it's
// a byte store), so with the Cpu's own field every access after a store would load the
// base again first. The base never changes once the runtime has set it.
struct Mem {
    uint8_t* base;
    Cpu& c;
};
// And the other way round: the Cpu's fields needn't be loaded again after a store to the guest's memory.
#if defined(__clang__) && !defined(__apple_build_version__)
#if __has_builtin(__builtin_assume_separate_storage)
#define QILIN_SEPARATE(c, base) __builtin_assume_separate_storage(&(c), base)
#endif
#endif
#if !defined(QILIN_SEPARATE)
#define QILIN_SEPARATE(c, base) static_cast<void>(0)
#endif
QILIN_INLINE uint8_t* host(Mem m, uint32_t a) { return m.base + a; }
QILIN_INLINE uint8_t* host(Mem m, At a) { return m.base + a.base + static_cast<int64_t>(a.disp); }
QILIN_INLINE uint32_t read8(Mem m, uint32_t a) {
    if (is_slow(a)) [[unlikely]] return read_slow<1>(m.c, a);
    return m.base[a];
}
// The low two bytes the other way round (for a number with nothing above them, nothing else). ARM64 has an instruction for
// it, which Clang doesn't find: it turns all four and shifts them down, at each load and store of one.
QILIN_INLINE uint32_t swap16(uint32_t v) {
#if defined(__aarch64__) && defined(__clang__)
    if (!__builtin_constant_p(v)) {
        __asm__("rev16 %w0, %w1" : "=r"(v) : "r"(v));
        return v;
    }
#endif
    return std::byteswap(static_cast<uint16_t>(v));
}
QILIN_INLINE uint32_t read16(Mem m, uint32_t a) {
    if (is_slow(a)) [[unlikely]] return read_slow<2>(m.c, a);
    uint16_t v;
    std::memcpy(&v, m.base + a, 2);
    return swap16(v);
}
QILIN_INLINE uint32_t read32(Mem m, uint32_t a) {
    if (is_slow(a)) [[unlikely]] return read_slow<4>(m.c, a);
    uint32_t v;
    std::memcpy(&v, m.base + a, 4);
    return std::byteswap(v);
}
// Several bytes as one host access where none of them is in the slow range: one
// check, then plain loads and stores (eight bytes for lfd, stfd and a pair of
// floats; up to 128 for lmw and stmw). The guest's reservation reaches past 4 GB
// (memory.cpp), so an access running off the very top faults as the single ones would.
// The first byte's test: one that runs into the slow range from below faults there, where nothing backs either side.
QILIN_INLINE bool is_slow_n(uint32_t a, uint32_t) { return is_slow(a); }
QILIN_INLINE bool is_slow8(uint32_t a) { return is_slow_n(a, 8); }
QILIN_RARE uint64_t read64_slow(Cpu& c, uint32_t a) {
    const Mem m{c.mem, c};
    return uint64_t{read32(m, a)} << 32 | read32(m, a + 4);
}
QILIN_INLINE uint64_t read64(Mem m, uint32_t a) {
    if (is_slow8(a)) [[unlikely]] return read64_slow(m.c, a);
    uint64_t v;
    std::memcpy(&v, m.base + a, 8);
    return std::byteswap(v);
}
QILIN_INLINE void write8(Mem m, uint32_t a, uint32_t v) {
    if (is_slow(a)) [[unlikely]] return write_slow<1>(m.c, a, v);
    m.base[a] = static_cast<uint8_t>(v);
}
QILIN_INLINE void write16(Mem m, uint32_t a, uint32_t v) {
    if (is_slow(a)) [[unlikely]] return write_slow<2>(m.c, a, v);
    const auto s = static_cast<uint16_t>(swap16(v));
    std::memcpy(m.base + a, &s, 2);
}
QILIN_INLINE void write32(Mem m, uint32_t a, uint32_t v) {
    if (is_slow(a)) [[unlikely]] return write_slow<4>(m.c, a, v);
    const uint32_t s = std::byteswap(v);
    std::memcpy(m.base + a, &s, 4);
}
QILIN_RARE void write64_slow_else(Cpu& c, uint32_t a, uint64_t v) {
    const Mem m{c.mem, c};
    write32(m, a, static_cast<uint32_t>(v >> 32));
    write32(m, a + 4, static_cast<uint32_t>(v));
}
QILIN_RARE void write64_slow(Cpu& c, uint32_t a, uint64_t v) {
    if (a == 0xCC008000u && g_pipe_end - g_pipe_at > 8) [[likely]] {  // (a pair of floats: a matrix sent is six)
        const uint64_t s = std::byteswap(v);
        std::memcpy(g_pipe_at, &s, 8);
        g_pipe_at += 8;
        return;
    }
    write64_slow_else(c, a, v);
}
QILIN_INLINE void write64(Mem m, uint32_t a, uint64_t v) {
    if (is_slow8(a)) [[unlikely]] return write64_slow(m.c, a, v);
    const uint64_t s = std::byteswap(v);
    std::memcpy(m.base + a, &s, 8);
}
QILIN_INLINE void zero_block(Mem m, uint32_t a) {  // dcbz: the 32-byte block holding a
    a &= ~31u;
    if (is_slow(a)) [[unlikely]] {
        for (uint32_t k = 0; k < 32; k += 4) write_slow<4>(m.c, a + k, 0);
        return;
    }
    std::memset(m.base + a, 0, 32);
}
// lmw and stmw: the words from register `first` to r31, at a. After is_slow_n, plain memory
// (get32/put32); else these, from and to the Cpu's registers, which the lifted code writes
// back first or reads again after.
template <typename A>
QILIN_INLINE uint32_t get32(Mem m, A a) {
    uint32_t v;
    std::memcpy(&v, host(m, a), 4);
    return std::byteswap(v);
}
template <typename A>
QILIN_INLINE void put32(Mem m, A a, uint32_t v) {
    const uint32_t s = std::byteswap(v);
    std::memcpy(host(m, a), &s, 4);
}
template <typename A>
QILIN_INLINE uint32_t read16_plain(Mem m, A a) {
    uint16_t v;
    std::memcpy(&v, host(m, a), 2);
    return swap16(v);
}
template <typename A>
QILIN_INLINE void write16_plain(Mem m, A a, uint32_t v) {
    const auto s = static_cast<uint16_t>(swap16(v));
    std::memcpy(host(m, a), &s, 2);
}
QILIN_RARE void load_words_slow(Cpu& c, uint32_t a, unsigned first) {
    const Mem m{c.mem, c};
    for (unsigned r = first; r < 32; ++r) c.r[r] = read32(m, a + 4 * (r - first));
}
QILIN_RARE void store_words_slow(Cpu& c, uint32_t a, unsigned first) {
    const Mem m{c.mem, c};
    for (unsigned r = first; r < 32; ++r) write32(m, a + 4 * (r - first), c.r[r]);
}
// Through the stack pointer (r1 plus a displacement, as the lifter emits them): plain memory,
// without the test for the slow range. The stack is in MEM1 (or the locked cache); were r1
// ever in the slow range, the access would fault on the unbacked mirror, as loudly as the hooks
// would stop there, and the crash report names it. The lifter uses them for the small data
// bases (r2, r13) as well, on the same terms, and through a register whose own test an earlier
// access of the same block has made, or that holds an address the lifter knows (Emitter::regions).
template <typename A> QILIN_INLINE uint32_t read8_stack(Mem m, A a) { return *host(m, a); }
template <typename A> QILIN_INLINE uint32_t read16_stack(Mem m, A a) { return read16_plain(m, a); }
template <typename A> QILIN_INLINE uint32_t read32_stack(Mem m, A a) { return get32(m, a); }
template <typename A>
QILIN_INLINE uint64_t read64_stack(Mem m, A a) {
    uint64_t v;
    std::memcpy(&v, host(m, a), 8);
    return std::byteswap(v);
}
template <typename A> QILIN_INLINE void write8_stack(Mem m, A a, uint32_t v) { *host(m, a) = static_cast<uint8_t>(v); }
template <typename A> QILIN_INLINE void write16_stack(Mem m, A a, uint32_t v) { write16_plain(m, a, v); }
template <typename A> QILIN_INLINE void write32_stack(Mem m, A a, uint32_t v) { put32(m, a, v); }
template <typename A>
QILIN_INLINE void write64_stack(Mem m, A a, uint64_t v) {
    const uint64_t s = std::byteswap(v);
    std::memcpy(host(m, a), &s, 8);
}
// A float (lfs and stfs in single mode) and a float pair (psq_l and psq_st), as they stand in a
// host register: on ARM64 loaded, swapped and stored there, without a trip through an integer register.
#if defined(__aarch64__) && QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
template <typename A>
QILIN_INLINE float readf32_stack(Mem m, A a) {
    uint32_t v;
    std::memcpy(&v, host(m, a), 4);
    return vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_u32(vdup_n_u32(v)))), 0);
}
template <typename A>
QILIN_INLINE void writef32_stack(Mem m, A a, float v) {
    const uint32_t s = vget_lane_u32(vreinterpret_u32_u8(vrev32_u8(vreinterpret_u8_f32(vdup_n_f32(v)))), 0);
    std::memcpy(host(m, a), &s, 4);
}
// (lfd and stfd: every function that uses f14 to f31 saves and restores them.)
template <typename A>
QILIN_INLINE double readf64_stack(Mem m, A a) { return vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(vld1_u8(host(m, a)))), 0); }
template <typename A>
QILIN_INLINE void writef64_stack(Mem m, A a, double v) { vst1_u8(host(m, a), vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(v)))); }
#else
template <typename A> QILIN_INLINE double readf64_stack(Mem m, A a) { return std::bit_cast<double>(read64_stack(m, a)); }
template <typename A> QILIN_INLINE void writef64_stack(Mem m, A a, double v) { write64_stack(m, a, std::bit_cast<uint64_t>(v)); }
template <typename A> QILIN_INLINE float readf32_stack(Mem m, A a) { return std::bit_cast<float>(get32(m, a)); }
template <typename A> QILIN_INLINE void writef32_stack(Mem m, A a, float v) { put32(m, a, std::bit_cast<uint32_t>(v)); }
#endif
// Through any other register plus a displacement: the register's test (At).
QILIN_INLINE uint32_t read8(Mem m, At a) {
    if (is_slow(a.base)) [[unlikely]] return read_slow<1>(m.c, a);
    return read8_stack(m, a);
}
QILIN_INLINE uint32_t read16(Mem m, At a) {
    if (is_slow(a.base)) [[unlikely]] return read_slow<2>(m.c, a);
    return read16_stack(m, a);
}
QILIN_INLINE uint32_t read32(Mem m, At a) {
    if (is_slow(a.base)) [[unlikely]] return read_slow<4>(m.c, a);
    return read32_stack(m, a);
}
QILIN_INLINE uint64_t read64(Mem m, At a) {
    if (is_slow(a.base)) [[unlikely]] return read64_slow(m.c, a);
    return read64_stack(m, a);
}
QILIN_INLINE void write8(Mem m, At a, uint32_t v) {
    if (is_slow(a.base)) [[unlikely]] return write_slow<1>(m.c, a, v);
    write8_stack(m, a, v);
}
QILIN_INLINE void write16(Mem m, At a, uint32_t v) {
    if (is_slow(a.base)) [[unlikely]] return write_slow<2>(m.c, a, v);
    write16_stack(m, a, v);
}
QILIN_INLINE void write32(Mem m, At a, uint32_t v) {
    if (is_slow(a.base)) [[unlikely]] return write_slow<4>(m.c, a, v);
    write32_stack(m, a, v);
}
QILIN_INLINE void write64(Mem m, At a, uint64_t v) {
    if (is_slow(a.base)) [[unlikely]] return write64_slow(m.c, a, v);
    write64_stack(m, a, v);
}
QILIN_INLINE bool slow_at(uint32_t a) { return is_slow(a); }
QILIN_INLINE bool slow_at(At a) { return is_slow(a.base); }
template <typename A>
QILIN_INLINE float readf32(Mem m, A a) {
    if (slow_at(a)) [[unlikely]] return std::bit_cast<float>(read_slow<4>(m.c, a));
    return readf32_stack(m, a);
}
template <typename A>
QILIN_INLINE void writef32(Mem m, A a, float v) {
    if (slow_at(a)) [[unlikely]] return write_slow<4>(m.c, a, std::bit_cast<uint32_t>(v));
    writef32_stack(m, a, v);
}
QILIN_INLINE bool slow_pair_at(uint32_t a) { return is_slow8(a); }
QILIN_INLINE bool slow_pair_at(At a) { return is_slow(a.base); }
template <typename A>
QILIN_INLINE double readf64(Mem m, A a) {
    if (slow_pair_at(a)) [[unlikely]] return std::bit_cast<double>(read64_slow(m.c, a));
    return readf64_stack(m, a);
}
template <typename A>
QILIN_INLINE void writef64(Mem m, A a, double v) {
    if (slow_pair_at(a)) [[unlikely]] return write64_slow(m.c, a, std::bit_cast<uint64_t>(v));
    writef64_stack(m, a, v);
}
// Where an earlier test sent the block to its copy for the slow range (Emitter::regions): each
// access by its own address, in one small call.
QILIN_RARE uint32_t read8_any(Cpu& c, uint32_t a) { return read8(Mem{c.mem, c}, a); }
QILIN_RARE uint32_t read16_any(Cpu& c, uint32_t a) { return read16(Mem{c.mem, c}, a); }
QILIN_RARE uint32_t read32_any(Cpu& c, uint32_t a) { return read32(Mem{c.mem, c}, a); }
QILIN_RARE float readf32_any(Cpu& c, uint32_t a) { return std::bit_cast<float>(read32(Mem{c.mem, c}, a)); }
QILIN_RARE void writef32_any(Cpu& c, uint32_t a, float v) { write32(Mem{c.mem, c}, a, std::bit_cast<uint32_t>(v)); }
QILIN_RARE double readf64_any(Cpu& c, uint32_t a) { return std::bit_cast<double>(read64(Mem{c.mem, c}, a)); }
QILIN_RARE void writef64_any(Cpu& c, uint32_t a, double v) { write64(Mem{c.mem, c}, a, std::bit_cast<uint64_t>(v)); }
QILIN_RARE uint64_t read64_any(Cpu& c, uint32_t a) { return read64(Mem{c.mem, c}, a); }
QILIN_RARE void write8_any(Cpu& c, uint32_t a, uint32_t v) { write8(Mem{c.mem, c}, a, v); }
QILIN_RARE void write16_any(Cpu& c, uint32_t a, uint32_t v) { write16(Mem{c.mem, c}, a, v); }
QILIN_RARE void write32_any(Cpu& c, uint32_t a, uint32_t v) { write32(Mem{c.mem, c}, a, v); }
QILIN_RARE void write64_any(Cpu& c, uint32_t a, uint64_t v) { write64(Mem{c.mem, c}, a, v); }
// Stores to the write-gather pipe, where the lifter knows the address is the pipe's: no test of it.
QILIN_OUTLINE void write8_pipe(Cpu& c, uint32_t v) {
    if (!pipe_put<1>(v & 0xFFu)) [[unlikely]] write_slow<1>(c, 0xCC008000u, v);
}
QILIN_OUTLINE void write16_pipe(Cpu& c, uint32_t v) {
    if (!pipe_put<2>(v)) [[unlikely]] write_slow<2>(c, 0xCC008000u, v);
}
QILIN_OUTLINE void write32_pipe(Cpu& c, uint32_t v) {
    if (!pipe_put<4>(v)) [[unlikely]] write_slow<4>(c, 0xCC008000u, v);
}
QILIN_INLINE void writef32_pipe(Cpu& c, float v) { write32_pipe(c, std::bit_cast<uint32_t>(v)); }
// Several such stores with nothing between them that could look at the pipe (Emitter::pipe_runs): the room for
// all is looked at once, and each goes to `at`. Null: there isn't room for all, or a byte came that the
// pipe takes itself; then they go one by one, as above. g_pipe_at is right after each.
QILIN_INLINE uint8_t* pipe_room(std::ptrdiff_t bytes) { return g_pipe_end - g_pipe_at > bytes ? g_pipe_at : nullptr; }
QILIN_INLINE void next8_pipe(Cpu& c, uint8_t*& at, uint32_t v) {
    if (at && (v & 0xFFu) != 0x40u) [[likely]] {
        *at = static_cast<uint8_t>(v);
        g_pipe_at = at += 1;
    } else {
        write8_pipe(c, v), at = nullptr;
    }
}
QILIN_INLINE void next16_pipe(Cpu& c, uint8_t*& at, uint32_t v) {
    if (at) [[likely]] {
        const auto s = static_cast<uint16_t>(swap16(v));
        std::memcpy(at, &s, 2);
        g_pipe_at = at += 2;
    } else {
        write16_pipe(c, v);
    }
}
QILIN_INLINE void next32_pipe(Cpu& c, uint8_t*& at, uint32_t v) {
    if (at) [[likely]] {
        const uint32_t s = std::byteswap(v);
        std::memcpy(at, &s, 4);
        g_pipe_at = at += 4;
    } else {
        write32_pipe(c, v);
    }
}
QILIN_INLINE void nextf32_pipe(Cpu& c, uint8_t*& at, float v) { next32_pipe(c, at, std::bit_cast<uint32_t>(v)); }
// lmw and stmw through the stack pointer: never the slow way.
QILIN_INLINE constexpr bool is_slow_stack(uint32_t, uint32_t) { return false; }
// The same from the Cpu, for native code.
QILIN_INLINE uint32_t read8(Cpu& c, uint32_t a) { return read8(Mem{c.mem, c}, a); }
QILIN_INLINE uint32_t read16(Cpu& c, uint32_t a) { return read16(Mem{c.mem, c}, a); }
QILIN_INLINE uint32_t read32(Cpu& c, uint32_t a) { return read32(Mem{c.mem, c}, a); }
QILIN_INLINE uint64_t read64(Cpu& c, uint32_t a) { return read64(Mem{c.mem, c}, a); }
QILIN_INLINE void write8(Cpu& c, uint32_t a, uint32_t v) { write8(Mem{c.mem, c}, a, v); }
QILIN_INLINE void write16(Cpu& c, uint32_t a, uint32_t v) { write16(Mem{c.mem, c}, a, v); }
QILIN_INLINE void write32(Cpu& c, uint32_t a, uint32_t v) { write32(Mem{c.mem, c}, a, v); }
QILIN_INLINE void write64(Cpu& c, uint32_t a, uint64_t v) { write64(Mem{c.mem, c}, a, v); }
QILIN_INLINE void zero_block(Cpu& c, uint32_t a) { zero_block(Mem{c.mem, c}, a); }

// A CR field: less, greater, equal, and the last bit (SO, or a comparison's NaN). Each bit by a test of
// its own, not one of 8, 4 and 2 by turns: nearly always one bit is all that is looked at, and the rest is
// then no code, where of the other form a second comparison and branch stayed. (MSVC keeps the turns.)
QILIN_INLINE uint32_t cr_field(bool lt, bool gt, bool eq, uint32_t last) {
#if defined(_MSC_VER) && !defined(__clang__)
    return (lt ? 8u : gt ? 4u : eq ? 2u : 0u) | last;
#else
    return uint32_t{lt} << 3 | uint32_t{gt} << 2 | uint32_t{eq} << 1 | last;
#endif
}
// CR0 after a record form ("."): the sign of the result, and XER's SO.
QILIN_INLINE uint32_t record(uint32_t v, uint32_t so) {
    const int32_t s = static_cast<int32_t>(v);
    return cr_field(s < 0, s > 0, s == 0, so);
}
QILIN_INLINE uint32_t compare_signed(int32_t a, int32_t b, uint32_t so) { return cr_field(a < b, a > b, a == b, so); }
QILIN_INLINE uint32_t compare_unsigned(uint32_t a, uint32_t b, uint32_t so) { return cr_field(a < b, a > b, a == b, so); }

// a + b + carry_in, and the carry out.
QILIN_INLINE uint32_t add_carry(uint32_t a, uint32_t b, uint32_t cin, uint32_t& cout) {
    const uint64_t t = uint64_t{a} + b + cin;
    cout = static_cast<uint32_t>(t >> 32);
    return static_cast<uint32_t>(t);
}

QILIN_INLINE uint32_t sraw(uint32_t s, uint32_t n, uint32_t& ca) {
    n &= 63;
    const int32_t v = static_cast<int32_t>(s);
    if (n >= 32) {
        ca = v < 0;
        return v < 0 ? 0xFFFFFFFFu : 0;
    }
    ca = v < 0 && n && (s & ((1u << n) - 1));
    return static_cast<uint32_t>(v >> n);
}
// rlwnm, and rlwinm/rlwimi where the mask isn't a shift's (MSVC leaves std::rotl a call in a large function).
QILIN_INLINE uint32_t rotl32(uint32_t v, uint32_t n) { return (v << (n & 31)) | (v >> ((32 - n) & 31)); }
QILIN_INLINE uint32_t slw(uint32_t s, uint32_t n) { return (n & 32) ? 0 : s << (n & 31); }
QILIN_INLINE uint32_t srw(uint32_t s, uint32_t n) { return (n & 32) ? 0 : s >> (n & 31); }

// divw and divwu (750CL User's Manual): the quotient cut toward zero. The manual leaves a division by
// zero and 0x80000000 / -1 undefined; the results for them here: observed, no public source.
QILIN_INLINE uint32_t divw(uint32_t a, uint32_t b) {
    if (b + 1u <= 1u) [[unlikely]] {  // 0 or -1: the only divisors that can trap the host
        if (b != 0 && a != 0x80000000u) return 0u - a;
        return (a >> 31) ? 0xFFFFFFFFu : 0u;
    }
    return static_cast<uint32_t>(static_cast<int32_t>(a) / static_cast<int32_t>(b));
}
QILIN_INLINE uint32_t divwu(uint32_t a, uint32_t b) {
    if (b == 0) [[unlikely]] return 0;
    return a / b;
}
QILIN_INLINE uint32_t mulhw(uint32_t a, uint32_t b) {
    return static_cast<uint32_t>(static_cast<uint64_t>(int64_t{static_cast<int32_t>(a)} * static_cast<int32_t>(b)) >> 32);
}
QILIN_INLINE uint32_t mulhwu(uint32_t a, uint32_t b) { return static_cast<uint32_t>((uint64_t{a} * b) >> 32); }

// ---------------------------------------------------------------- floating point
//
// The FPU's results, bit for bit, on doubles (each half of an FPR): arithmetic, rounding to single,
// conversions to integers, compares, the estimates, and the quantised paired-single moves.
// Gekko, Broadway and the 750CL agree on all of it. The games run in non-IEEE mode (FPSCR[NI]
// = 1), rounding to nearest, with every floating-point exception disabled.
// Sources: IBM's PowerPC 750CL User's Manual and The Programming Environments (the architecture),
// IEEE 754, and Andrew Church's ppc750cl.s; "observed" marks what none of them says.
namespace fp {

constexpr uint64_t kSign = 0x8000000000000000ull, kExp = 0x7FF0000000000000ull, kFrac = 0x000FFFFFFFFFFFFFull;
constexpr uint64_t kQuiet = 0x0008000000000000ull, kDefaultNan = 0x7FF8000000000000ull;

QILIN_INLINE uint64_t bits(double d) { return std::bit_cast<uint64_t>(d); }
QILIN_INLINE double from_bits(uint64_t b) { return std::bit_cast<double>(b); }
// (Compares, not bit tests, wherever the two say the same: MSVC takes a double's bits through memory.)
QILIN_INLINE bool is_nan(double d) { return d != d; }
QILIN_INLINE double quiet(double d) { return from_bits(bits(d) | kQuiet); }

// An operation's NaN result: its first NaN operand in the order frA, frB, frC, made quiet (The
// Programming Environments, chapter 3); with none, an invalid operation's default NaN, which is
// positive (the host's own may not be: x86's is negative).
inline double nan2(double a, double b) {
    if (is_nan(a)) return quiet(a);
    if (is_nan(b)) return quiet(b);
    return from_bits(kDefaultNan);
}
inline double nan3(double a, double b, double c) {
    if (is_nan(a)) return quiet(a);
    return nan2(b, c);
}
// The same as calls, for the arithmetic below: small where they are used, and nearly never taken.
QILIN_RARE double nan2_rare(double a, double b) { return nan2(a, b); }
QILIN_RARE double nan3_rare(double a, double b, double c) { return nan3(a, b, c); }

// A double-precision result under NI: a subnormal becomes zero (750CL User's Manual, table 2-25), of
// its own sign (observed, no public source).
QILIN_INLINE double flush(double d) {
    if (math::fabs(d) < 0x1p-1022) [[unlikely]] return d * 0.0;  // (a zero of d's sign, for a zero as well)
    return d;
}

// Rounding to single: frsp, and every single-precision result. Under NI what is below the smallest
// normal single before rounding becomes zero (750CL User's Manual, table 2-25, note 1), of its own
// sign (observed, no public source). The rest is the host's conversion: IEEE 754's rounding, and for
// a NaN what frsp gives as well (x86 and ARM64 both make it quiet and keep the fraction's top 23 bits).
QILIN_INLINE double single(double v) {
    if (math::fabs(v) < 0x1p-126) [[unlikely]] return v * 0.0;  // (a zero of v's sign, for a zero as well)
    return static_cast<double>(static_cast<float>(v));
}

// A single-precision multiply takes its frC operand at 25 significant bits: the bit after them says
// whether the magnitude goes up, whatever FPSCR's rounding direction (Andrew Church's ppc750cl.s,
// fmuls and fmadds). A subnormal's 25 count from its first one. NaNs and infinities are left alone.
QILIN_RARE double round25_subnormal(uint64_t i) {  // any operand that is no normal number
    const uint64_t sign = i & kSign, magnitude = i ^ sign;
    const int spare = static_cast<int>(std::bit_width(magnitude)) - 25;
    if (magnitude >= kExp || spare <= 0) return from_bits(i);
    const uint64_t half = uint64_t{1} << (spare - 1);
    return from_bits(sign | ((magnitude + half) & ~(2 * half - 1)));  // (a carry out of the fraction makes the smallest normal)
}
QILIN_INLINE double round25(double d) {
    constexpr uint64_t kOne = uint64_t{1} << 52, kHalf = uint64_t{1} << 27;  // the exponent's unit; half of the last bit kept
    const uint64_t i = bits(d);
    // One more in the exponent leaves 1 there for a zero or subnormal, 0 for an infinity or NaN.
    if (((i + kOne) & kExp) <= kOne) [[unlikely]] return d == 0.0 ? d : round25_subnormal(i);
    return from_bits((i + kHalf) & ~(2 * kHalf - 1));  // (the carry may run into the exponent, as it should)
}

// a * b + c with one rounding: the FMA instruction where the build has it
// (GCC and Clang inline std::fma then; MSVC needs the intrinsic). An x86-64
// build for every CPU asks the CPU once instead and uses the instruction where
// it is there: the library's fma is a call at best, and software in MinGW's
// (80 ns against 5, measured), which is what a Windows player's build has.
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(__FMA__) && !(defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__))
#define QILIN_FMA_AT_RUN_TIME 1
#if defined(_MSC_VER) && !defined(__clang__)
inline bool detect_fma() {
    int r[4];
    __cpuid(r, 1);
    if (!(r[2] & (1 << 12)) || !(r[2] & (1 << 27)) || !(r[2] & (1 << 28))) return false;  // FMA, OSXSAVE, AVX
    return (_xgetbv(0) & 6) == 6;                                                         // the OS keeps the registers
}
QILIN_INLINE double fma_instruction(double a, double b, double c) { return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c))); }
QILIN_INLINE float fma_instruction(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
#else
// (cpuid itself: not every runtime library fills in __builtin_cpu_supports. And not by <cpuid.h>, whose macro __cpuid
// breaks MinGW's <intrin.h> in every file that includes it, or SDL.h, after this one.)
inline bool detect_fma() {
    unsigned a = 0, b, c = 0, d;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));  // the highest leaf there is
    if (a < 1) return false;
    a = 1, c = 0;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(c & (1u << 12)) || !(c & (1u << 27)) || !(c & (1u << 28))) return false;  // FMA, OSXSAVE, AVX
    __asm__("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 6) == 6;  // the OS keeps the registers
}
// (An asm statement inlines; a function with a target attribute can't be inlined into code built without it.)
QILIN_INLINE double fma_instruction(double a, double b, double c) {
    __asm__("vfmadd213sd %2, %1, %0" : "+x"(a) : "x"(b), "x"(c));  // a = b * a + c
    return a;
}
QILIN_INLINE float fma_instruction(float a, float b, float c) {
    __asm__("vfmadd213ss %2, %1, %0" : "+x"(a) : "x"(b), "x"(c));
    return a;
}
#endif
inline const bool g_fma = detect_fma();
#endif
QILIN_INLINE double fused(double a, double b, double c) {
#if defined(QILIN_FMA_AT_RUN_TIME)
    return g_fma ? fma_instruction(a, b, c) : math::fma(a, b, c);
#elif defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__)
    return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c)));
#else
    return math::fma(a, b, c);
#endif
}

// IEEE 754's operations, rounded to double; the caller applies flush() or single(). A NaN result is
// chosen as nan2 and nan3 say, whichever operand the host would have taken.
QILIN_INLINE double add(double a, double b) {
    const double r = a + b;
    if (is_nan(r)) [[unlikely]] return nan2_rare(a, b);
    return r;
}
QILIN_INLINE double sub(double a, double b) {
    const double r = a - b;
    if (is_nan(r)) [[unlikely]] return nan2_rare(a, b);
    return r;
}
QILIN_INLINE double mul(double a, double b) {  // (b is frC, through round25 already for single precision)
    const double r = a * b;
    if (is_nan(r)) [[unlikely]] return nan2_rare(a, b);
    return r;
}
QILIN_INLINE double div(double a, double b) {
    const double r = a / b;
    if (is_nan(r)) [[unlikely]] return nan2_rare(a, b);
    return r;
}
// a * c + b (or - b), rounded once. A NaN operand's order is frA, frB, frC, and frB's keeps its sign.
QILIN_INLINE double madd(double a, double c, double b, bool subtract) {
    const double r = fused(a, c, subtract ? -b : b);
    if (is_nan(r)) [[unlikely]] return nan3_rare(a, b, c);
    return r;
}
// The single-precision a * c + b (or - b) is rounded once, to single; here it is rounded to double
// and then (single()) to single. The two differ only where the double, `r`, lies half way between two
// singles and isn't exact: then the side the exact value is on decides, and the second rounding can't
// see it. This gives r if it is exact (a true tie, for single() to take to even), else its neighbour
// on the exact value's side. `cr` is c at 25 bits, `bs` b with the sign it is added with.
QILIN_RARE double madd_single_tie(double a, double cr, double bs, double r) {
    double error;  // of its sign: the exact value less r
    if (r == bs) {
        // The product was too small to count, and is the whole error; its own bits may be below a double's.
        if (a == 0.0 || cr == 0.0) return r;
        error = (a < 0.0) != (cr < 0.0) ? -1.0 : 1.0;
    } else {
        // Boldo and Muller, "Exact and approximated error of the FMA": the product as two doubles, and
        // each sum with what its rounding lost. (volatile: the compiler may otherwise fuse the product
        // into a sum below.)
        const volatile double rounded_product = a * cr;
        const double p = rounded_product, p_rest = fused(a, cr, -p);
        const auto lost = [](double x, double y, double sum) {
            const double y_in = sum - x;
            return (x - (sum - y_in)) + (y - y_in);
        };
        const double low = bs + p_rest, low_rest = lost(bs, p_rest, low);
        const double high = p + low, high_rest = lost(p, low, high);
        error = ((high - r) + high_rest) + low_rest;
    }
    if (error > 0.0) return from_bits(r > 0.0 ? bits(r) + 1 : bits(r) - 1);
    if (error < 0.0) return from_bits(r > 0.0 ? bits(r) - 1 : bits(r) + 1);
    return r;
}
// For single() to round: fmadds, fmsubs and the paired singles' (NaNs as madd's).
QILIN_INLINE double madd_single(double a, double c, double b, bool subtract) {
    const double cr = round25(c), bs = subtract ? -b : b, r = fused(a, cr, bs);
    if (is_nan(r)) [[unlikely]] return nan3(a, b, c);
    if ((bits(r) & 0x1FFFFFFFu) == 0x10000000u) [[unlikely]] return madd_single_tie(a, cr, bs, r);  // half way between singles
    return r;
}
// fnmadd, fnmsub and the paired ones negate the rounded result, but a NaN keeps its sign (750CL
// User's Manual, fnmadd).
QILIN_INLINE double neg_unless_nan(double d) { return is_nan(d) ? d : -d; }

// fctiw and fctiwz: the integer in the low word; NaNs and what is below the range give 0x80000000,
// what is above it 0x7FFFFFFF, both judged after rounding (The Programming Environments). The high
// word, which the manuals leave undefined, is 0xFFF80000, with its lowest bit set for -0 (Andrew
// Church's ppc750cl.s); set too for a negative number that becomes 0: observed, no public source.
QILIN_INLINE double int_pattern(uint32_t n, double b) {
    const uint64_t low = n;  // (low - 1 has its top bit only for 0)
    return from_bits(0xFFF8000000000000ull | ((low - 1) & bits(b)) >> 63 << 32 | low);
}
QILIN_INLINE double int_pattern_clamped(int64_t n, double b) {
    return int_pattern(n > INT32_MAX ? 0x7FFFFFFFu : n < INT32_MIN ? 0x80000000u : static_cast<uint32_t>(n), b);
}
// A number below 2^51 rounded to an integer in the FPU's own direction: from 2^52 a double's last bit
// is worth 1, so adding 2^52, of the number's sign, rounds, and taking it off again is exact.
QILIN_INLINE double round_to_integer(double b) {
#if defined(__aarch64__)
    return math::nearbyint(b);  // (one instruction)
#else
    const double unit = b < 0.0 ? -0x1p52 : 0x1p52;
    return (b + unit) - unit;
#endif
}
QILIN_COLD_OUTLINE double to_int_any(double b, bool truncate) {
    int64_t n;
    if (math::fabs(b) < 0x1p32) n = static_cast<int64_t>(truncate ? b : round_to_integer(b));
    else n = b > 0.0 ? INT64_MAX : INT64_MIN;  // (a NaN goes low)
    return int_pattern_clamped(n, b);
}
// (In range: the low word by the FPU's direction.)
QILIN_INLINE uint32_t round_to_int(double b) { return static_cast<uint32_t>(static_cast<int32_t>(round_to_integer(b))); }
QILIN_INLINE double to_int(double b, bool truncate) {
    // Up to here no rounding leaves the range. One comparison, and it is false for a NaN.
    if (!(math::fabs(b) < 2147483647.0)) [[unlikely]] return to_int_any(b, truncate);
#if QILIN_PS_IMPL == 1
    // int_pattern without leaving the vector registers (MSVC would go through memory, twice).
    const __m128d v = _mm_set_sd(b);
    const __m128i n = truncate ? _mm_cvttpd_epi32(v) : _mm_cvtpd_epi32(v);  // (by MXCSR's direction)
    const __m128i is_zero = _mm_cmpeq_epi32(n, _mm_setzero_si128()), sign = _mm_srli_epi64(_mm_castpd_si128(v), 63);
    const __m128i high = _mm_or_si128(_mm_slli_epi64(_mm_and_si128(is_zero, sign), 32), _mm_set1_epi64x(static_cast<long long>(0xFFF8000000000000ull)));
    return _mm_cvtsd_f64(_mm_castsi128_pd(_mm_or_si128(n, high)));
#else
    return int_pattern(truncate ? static_cast<uint32_t>(static_cast<int32_t>(b)) : round_to_int(b), b);
#endif
}

// fcmpu, fcmpo and the paired compares: the CR field, less, greater, equal or (a NaN) unordered.
QILIN_INLINE uint32_t compare(double a, double b) { return cr_field(a < b, a > b, a == b, uint32_t{a != a || b != b}); }

// lfs of a NaN: the same sign and fraction, with the fraction's new low bits zero.
QILIN_RARE double load_single_nan(uint32_t x) {
    return from_bits(uint64_t{x & 0x80000000u} << 32 | kExp | uint64_t{x & 0x7FFFFFu} << 29);
}
// lfs: the same number as a double. A NaN is found by its bits and moved as bits: the host's
// conversion would make a signalling one quiet.
QILIN_INLINE double load_single(uint32_t x) {
    if ((x << 1) > 0xFF000000u) [[unlikely]] return load_single_nan(x);
    return static_cast<double>(std::bit_cast<float>(x));
}
// stfs moves bits, it doesn't round (750CL User's Manual, table 2-44): the sign and the exponent's
// top bit, then the exponent's low seven bits and the fraction's first 23, whatever the value: a NaN
// stays signalling, and a number too large for a single isn't made an infinity. Only a value that is
// a subnormal single (exponent field 874 to 896: 2^-149 up to 2^-126) has its fraction, with the one
// before it, moved to its place. The manual doesn't say what a smaller one gives; here, the same bits
// as a larger one.
QILIN_INLINE uint32_t single_word(uint64_t i) {
    return (static_cast<uint32_t>(i >> 32) & 0xC0000000u) | (static_cast<uint32_t>(i >> 29) & 0x3FFFFFFFu);
}
QILIN_INLINE uint32_t store_single(double d) {
    const uint64_t i = bits(d);
    const uint32_t e = static_cast<uint32_t>(i >> 52) & 0x7FFu;
    if (e - 874u <= 896u - 874u) [[unlikely]]
        return (static_cast<uint32_t>(i >> 32) & 0x80000000u) | static_cast<uint32_t>(((i & kFrac) | (kFrac + 1)) >> (926u - e));
    return single_word(i);
}

// ---- fres, frsqrte, ps_res and ps_rsqrte
//
// The console estimates 1/x and 1/sqrt(x) to one part in 4096 (750CL User's Manual, chapter 12):
// the exponent by integer arithmetic, the fraction from a straight line over a short segment of x.
// Its lines are the best fits of 2/x on [1, 2) and 2/sqrt(x) on [1, 4), a segment's chord lowered
// by half of its largest gap, rounded to 14 or 15 bits; so they are worked out here, at compile
// time. The unit test compares all 64 with the values Andrew Church published with tests validated
// on a Wii U's processor (sources: docs/prior-art.md).
struct EstimateLine { uint32_t start, step; };  // the fraction where the segment begins, and what each step of x takes off it
struct EstimateLines { EstimateLine res[32], rsqrt[32]; };

consteval double estimate_root(double x) {  // Newton's method, for x in [1, 4]
    double r = x;
    for (int i = 0; i < 8; ++i) r = (r + x / r) / 2;
    return r;
}
// The line for a convex function's values at a segment's ends and middle, in units of 1/scale; `lines` segments share it.
consteval EstimateLine estimate_fit(double first, double middle, double last, double scale, int lines = 1) {
    const double gap = (first + last) / 2 - middle;
    return {static_cast<uint32_t>((first - 1 - gap / 2) * scale + 0.5), static_cast<uint32_t>((first - last) * scale / lines + 0.5)};
}
consteval EstimateLines estimate_lines() {
    EstimateLines t{};
    // 2/x: 32 segments of 1024 steps. From the 23rd on, one line serves two of them.
    for (int i = 0; i < 32;) {
        const int n = i < 22 ? 1 : 2;
        const double a = 1 + i / 32.0, c = 1 + (i + n) / 32.0;
        const EstimateLine whole = estimate_fit(2 / a, 4 / (a + c), 2 / c, 0x1p14, n);
        uint32_t left = whole.start;
        for (int k = 0; k < n; ++k, ++i) {
            const uint32_t step = whole.step < left ? whole.step : left;  // the last line stops at 1.0
            t.res[i] = {left << 10, step};
            left -= step;
        }
    }
    // 2/sqrt(x): 16 segments of 2048 steps an octave, [1, 2) to one bit less than [2, 4). They are
    // kept in the order of a double's bits 48 to 52, where 1.0 (an odd exponent) comes second.
    for (int i = 0; i < 32; ++i) {
        const double octave = i < 16 ? 1 : 2, a = octave * (1 + i % 16 / 16.0), c = a + octave / 16;
        const uint32_t unit = i < 16 ? 2 : 1;
        const EstimateLine l = estimate_fit(2 / estimate_root(a), 2 / estimate_root((a + c) / 2), 2 / estimate_root(c), 0x1p15 / unit);
        t.rsqrt[i ^ 16] = {(l.start * unit) << 11, (l.step < l.start ? l.step : l.start) * unit};
    }
    return t;
}
inline constexpr EstimateLines kEstimateLines = estimate_lines();

// Operands whose reciprocal is no normal single: zero, infinity, NaN; below 2^-128 the largest
// single; from 2^126 a zero (the result would be subnormal, and FPSCR[NI] is set).
QILIN_RARE double estimate_reciprocal_special(uint64_t b) {
    const uint64_t sign = b & kSign, magnitude = b ^ sign;
    if (magnitude > kExp) return from_bits(b | kQuiet);
    if (magnitude == 0) return from_bits(sign | kExp);
    return from_bits(magnitude < 0x37F0000000000000ull ? sign | 0x47EFFFFFE0000000ull : sign);
}
inline double estimate_reciprocal(double v) {
    const uint64_t b = bits(v);
    const uint32_t e = static_cast<uint32_t>(b >> 52) & 0x7FFu;
    if (e - 895u >= 254u) [[unlikely]] return estimate_reciprocal_special(b);
    const EstimateLine& l = kEstimateLines.res[(b >> 47) & 31];
    const uint32_t fraction = l.start - l.step * (static_cast<uint32_t>(b >> 37) & 1023u);  // 24 bits, the last one dropped
    return from_bits((b & kSign) | uint64_t{2045u - e} << 52 | uint64_t{fraction >> 1} << 29);
}

// A positive number: its exponent field `e` (zero or less for a subnormal, normalised), and `b`
// with the fraction and, in bit 52, the exponent's lowest bit.
QILIN_INLINE double estimate_rsqrt_line(int32_t e, uint64_t b) {
    const EstimateLine& l = kEstimateLines.rsqrt[(b >> 48) & 31];
    const uint32_t fraction = l.start - l.step * (static_cast<uint32_t>(b >> 37) & 2047u);  // 26 bits
    return from_bits(uint64_t{static_cast<uint32_t>(3068 - e) >> 1} << 52 | uint64_t{fraction} << 26);
}
QILIN_RARE double estimate_rsqrt_special(uint64_t b) {
    const uint64_t magnitude = b & ~kSign;
    if (magnitude > kExp) return from_bits(b | kQuiet);
    if (magnitude == 0) return from_bits(b | kExp);
    if (b & kSign) return from_bits(kDefaultNan);
    if (b == kExp) return 0.0;
    const int32_t shift = std::countl_zero(b) - 11, e = 1 - shift;
    return estimate_rsqrt_line(e, ((b << shift) & kFrac) | uint64_t{static_cast<uint32_t>(e) & 1u} << 52);
}
inline double estimate_rsqrt(double v) {
    const uint64_t b = bits(v);
    if (b - (uint64_t{1} << 52) >= kExp - (uint64_t{1} << 52)) [[unlikely]] return estimate_rsqrt_special(b);  // not a positive normal number
    return estimate_rsqrt_line(static_cast<int32_t>(b >> 52), b);
}

// ---- paired singles: GQR quantisation (psq_l / psq_st)
// A GQR holds the store type (bits 0-2) and scale (8-13), and the load type
// (16-18) and scale (24-29). Types: 0 float, 4 u8, 5 u16, 6 s8, 7 s16; 1-3 are
// invalid. The 6-bit scale s is a power of two: loads multiply by 2^-s and
// stores by 2^s, with s read as signed (32-63 mean -32..-1).
enum class Quant : unsigned { kFloat = 0, kU8 = 4, kU16 = 5, kS8 = 6, kS16 = 7 };
inline bool quant_valid(unsigned type) { return type == 0 || type - 4u < 4u; }
// An element's bytes (a reserved type is taken as a float, should its trap ever return).
inline unsigned quant_size(unsigned type) { return type < 4 ? 4u : 1u + (type & 1u); }
QILIN_INLINE float pow2f(int e) { return std::bit_cast<float>(static_cast<uint32_t>(127 + e) << 23); }  // 2^e, for a normal single
QILIN_INLINE int signed_scale(unsigned s) { return static_cast<int>((s & 63u) ^ 32u) - 32; }

// psq_l's element: the integer times 2^-scale, always exact; a float as lfs, without the scale
// (750CL User's Manual, table 2-47).
inline double dequantize(unsigned type, unsigned scale, uint32_t raw) {
    int32_t n;
    switch (type) {
    case 4: n = static_cast<uint8_t>(raw); break;
    case 5: n = static_cast<uint16_t>(raw); break;
    case 6: n = static_cast<int8_t>(raw); break;
    case 7: n = static_cast<int16_t>(raw); break;
    default: return load_single(raw);
    }
    return static_cast<double>(n) * static_cast<double>(pow2f(-signed_scale(scale)));
}

// psq_st's float: as stfs, but what would be a subnormal single, or is smaller, is a zero of its sign.
QILIN_INLINE uint32_t store_single_ftz(double d) {
    const uint64_t i = bits(d);
    if ((i & kExp) <= uint64_t{896} << 52) return static_cast<uint32_t>(i >> 32) & 0x80000000u;
    return single_word(i);
}

// psq_st's integers: the single times k = 2^scale, clamped to the type's range and cut toward zero;
// an infinity or a NaN gives the end its sign points to (750CL User's Manual, "Paired-Single Load and
// Store Instructions"; Andrew Church's ppc750cl.s). Without branches: as signed integers, a positive
// float's bits (a NaN's above infinity's) are in order and a negative one's are all below them, so an
// integer minimum with `hi` is right for everything positive and leaves the rest alone; then of the
// floats' maximum with `lo` a NaN, by now a negative one, is the operand not chosen.
#if QILIN_PS_IMPL == 1
QILIN_INLINE int32_t scale_and_clamp(float value, float k, float lo, float hi) {
    const __m128i x = _mm_castps_si128(_mm_mul_ss(_mm_set_ss(value), _mm_set_ss(k))), top = _mm_castps_si128(_mm_set_ss(hi));
#if defined(QILIN_PS_SSE41)
    const __m128i low = _mm_min_epi32(x, top);
#else
    const __m128i over = _mm_cmpgt_epi32(x, top);
    const __m128i low = _mm_or_si128(_mm_and_si128(over, top), _mm_andnot_si128(over, x));
#endif
    return _mm_cvttss_si32(_mm_max_ss(_mm_castsi128_ps(low), _mm_set_ss(lo)));  // (maxss gives its second operand for a NaN)
}
#else
QILIN_INLINE int32_t scale_and_clamp(float value, float k, float lo, float hi) {
    const int32_t x = std::bit_cast<int32_t>(value * k), top = std::bit_cast<int32_t>(hi);
    const float low = std::bit_cast<float>(x < top ? x : top);
    return static_cast<int32_t>(low > lo ? low : lo);
}
#endif
inline uint32_t quantize(unsigned type, unsigned scale, double value) {
    if (type < 4) return store_single_ftz(value);  // a float: the scale doesn't count
    const float v = static_cast<float>(value), k = pow2f(signed_scale(scale));
    switch (type) {
    case 4: return static_cast<uint32_t>(scale_and_clamp(v, k, 0.0f, 255.0f));
    case 5: return static_cast<uint32_t>(scale_and_clamp(v, k, 0.0f, 65535.0f));
    case 6: return static_cast<uint32_t>(scale_and_clamp(v, k, -128.0f, 127.0f)) & 0xFFu;
    default: return static_cast<uint32_t>(scale_and_clamp(v, k, -32768.0f, 32767.0f)) & 0xFFFFu;
    }
}

// ---- single mode: an FPR half kept as a float.
//
// A function whose floating point is all single precision (lfs, psq_l, the
// paired-single and "s" instructions: an engine's vector code) is lifted with
// its FPRs as float locals instead of doubles (lift.cpp). A float f stands
// for the double load_single(bits of f): exactly what the register would hold,
// as every single-precision result is such a double. Each operation below
// gives, bit for bit, what the double helpers above give for those doubles:
// the host's own float arithmetic where the result is an ordinary number
// (IEEE's rounding of a float operation is the single rounding Broadway does,
// and two floats' product or sum is exact enough in a double for that to hold
// there too), and the double helpers themselves for everything else (NaNs,
// infinities, results at or below the smallest normal single, where NI mode
// and the NaN rules differ from the host's). Tested against the double
// helpers on random and edge operands (qilin_tests), and with them against
// the reference interpreter (qilin_difftest).
QILIN_INLINE uint32_t fbits(float f) { return std::bit_cast<uint32_t>(f); }
QILIN_INLINE float ffrom(uint32_t b) { return std::bit_cast<float>(b); }
// Of a float that is no signalling NaN (what arithmetic makes is none, nor what fp::single rounds): the
// host's conversion keeps a quiet NaN's bits as well, and none is looked for.
QILIN_INLINE double to_d_made(float f) { return static_cast<double>(f); }
QILIN_INLINE double to_d(float f) {
    // (load_single, with the NaN found by the comparison the float is already in place for.)
    if (f != f) [[unlikely]] return load_single_nan(fbits(f));
    return static_cast<double>(f);
}
// store_single, as a float. A double that is a single's value (nearly every one: what made it was
// rounded to single) converts to those bits, a subnormal and an infinity too: two conversions and a
// comparison, in the registers the number is in. The rest, and NaNs, by the bits.
QILIN_RARE float to_f_cut(double d) { return ffrom(store_single(d)); }
QILIN_INLINE float to_f(double d) {
    const float f = static_cast<float>(d);
    if (static_cast<double>(f) != d) [[unlikely]] return to_f_cut(d);
    return f;
}
// A register's double as a float, and whether that loses nothing (it holds a single-precision value).
// The host's conversion where it is exact: then it is the manual's too, and keeps the value and the
// sign, an infinity's too; an inexact one changes it. False for a NaN, which that one can't tell. (A
// function's arguments are tested so together, one branch for all of them: Emitter::fetch_or.)
QILIN_INLINE bool to_f_same(double d, float& f) {
    f = static_cast<float>(d);
    return static_cast<double>(f) == d;
}
// The answer for any double, a NaN too: the manual's conversion, bit for bit (the host's would quiet a NaN).
QILIN_RARE uint64_t to_f_word(double d) {
    const uint32_t b = store_single(d);
    return uint64_t{bits(load_single(b)) == bits(d)} << 32 | b;
}
QILIN_INLINE bool to_f_bits(double d, float& f) {
    const uint64_t r = to_f_word(d);
    f = ffrom(static_cast<uint32_t>(r));
    return (r >> 32) != 0;
}
QILIN_INLINE bool to_f_exact(double d, float& f) {
    if (to_f_same(d, f)) [[likely]] return true;
    return to_f_bits(d, f);
}
// ordinary(), below, split in two for the common path: a normal number well inside the range (one comparison,
// taken almost always), then the rest of ordinary (zero, and on ARM64 the lowest exponent's
// tail), tested only where the first fails. As one expression the compiler computes both
// with flags and an OR at every check; so the first gets a branch of its own. (Plain code
// at each, not a helper taking the rare path as a lambda: MSVC takes many minutes over a large
// lifted function with thousands of those.)
// (Between the two tests, where the first has failed: ARM64's compilers would make the second part of
// the first, comparisons on conditions, and so every operation had both, thirteen instructions for five.)
#if (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__)
#define QILIN_APART __asm__ volatile("")
#else
#define QILIN_APART static_cast<void>(0)
#endif
QILIN_INLINE bool ordinary_normal(float r) {
#if defined(__aarch64__) || defined(_M_ARM64)
    // ARM64 can't take the constants below as immediates, and in a large function rebuilds
    // both at every check (four instructions): the exponent field instead, from 3 to 254. One more,
    // in its own eight bits, is 4 to 255 there and 0 to 3 for the rest, whose top six bits are 0: an
    // addition and a TST. (ordinary_rest has 1 and 2.)
    return ((fbits(r) + 0x00800000u) & 0x7E000000u) != 0;
#else
    // The bits without the sign: 0x00800001 to 0x7F7FFFFF. One compare.
    return (fbits(r) << 1) - 0x01000002u <= 0xFDFFFFFCu;
#endif
}
QILIN_INLINE bool ordinary_rest(float r) {
    const uint32_t u = fbits(r) << 1;
#if defined(__aarch64__) || defined(_M_ARM64)
    // Exponents 1, above its smallest value, and 2 (0x00800001 to 0x017FFFFF) are ordinary as well,
    // so the answer is exactly the x86 form's.
    return u == 0 || u - 0x01000002u < 0x01FFFFFEu;
#else
    return u == 0;
#endif
}
// What the operations below ask where ordinary_normal said no: whether the result stands as it is. A zero does. On
// ARM64 that is all that is asked (one comparison; ordinary_rest is eight instructions, at every operation and in the
// way of every zero): exponents 1 and 2, below 2^-124, take the long way, which gives them the same answer.
QILIN_INLINE bool stands(float r) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return r == 0.0f;
#else
    return ordinary_rest(r);
#endif
}
// A result the host's arithmetic gave as Broadway would: zero, or a normal
// number above the smallest normal single (at it, the value before rounding
// may have been below it: a zero in NI mode).
QILIN_INLINE bool ordinary(float r) { return ordinary_normal(r) || ordinary_rest(r); }
// A single-precision result from the double helpers (single mode's instructions on a double in
// the Cpu: the int-to-float idiom's fsubs on two lfd'd doubles above all) as its float:
// to_f(single(v)), bit for bit. Where the host's rounding of v is a normal single above the
// smallest, that is the answer (single() rounds the same way, and to_f() of a normal single's
// double is that single); anything else (zero, NI mode's zeros, infinities, NaNs) the long way.
QILIN_INLINE float single_to_f(double v) {
    const float f = static_cast<float>(v);
    if (ordinary_normal(f)) [[likely]] return f;
    return to_f(single(v));
}
QILIN_RARE float add_s_rare(float a, float b) { return to_f(single(add(to_d(a), to_d(b)))); }
QILIN_RARE float sub_s_rare(float a, float b) { return to_f(single(sub(to_d(a), to_d(b)))); }
QILIN_RARE float mul_s_rare(float a, float c) { return to_f(single(mul(to_d(a), round25(to_d(c))))); }
QILIN_RARE float div_s_rare(float a, float b) { return to_f(single(div(to_d(a), to_d(b)))); }
QILIN_RARE float madd_s_rare(float a, float c, float b, bool subtract) {
    return to_f(single(madd_single(to_d(a), to_d(c), to_d(b), subtract)));
}
QILIN_INLINE float add_s(float a, float b) {
    const float r = a + b;
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
    return stands(r) ? r : add_s_rare(a, b);
}
QILIN_INLINE float sub_s(float a, float b) {
    const float r = a - b;
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
    return stands(r) ? r : sub_s_rare(a, b);
}
QILIN_INLINE float mul_s(float a, float c) {  // (a single frC is its own 25-bit rounding)
    const float r = a * c;
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
    return stands(r) ? r : mul_s_rare(a, c);
}
QILIN_INLINE float div_s(float a, float b) {
    const float r = a / b;
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
    return stands(r) ? r : div_s_rare(a, b);
}
// fadds and its like on doubles in the Cpu, to a float: single_to_f(add(a, b)) and so on. A NaN isn't
// looked for first: its float isn't ordinary, and goes the long way with the rest.
#define QILIN_TO_F(name, op, by)                                                                    \
    QILIN_RARE float name##_rare(double a, double b) { return to_f(single(by(a, b))); }             \
    QILIN_INLINE float name(double a, double b) {                                                   \
        const float f = static_cast<float>(a op b);                                                 \
        if (ordinary_normal(f)) [[likely]] return f;                                                \
        return name##_rare(a, b);                                                                   \
    }
QILIN_TO_F(add_to_f, +, add)
QILIN_TO_F(sub_to_f, -, sub)
QILIN_TO_F(mul_to_f, *, mul)
QILIN_TO_F(div_to_f, /, div)
#undef QILIN_TO_F
// a * c + b (or - b), rounded once. Without a fused multiply-add: the product
// is exact as a double and the sum rounds once to double; rounding that to
// single is the single rounding of the exact value unless the double sits
// exactly halfway between two singles and the sum's own rounding put it there
// (it didn't if the sum was exact, which its error term tells: a weight of 1
// or a half times a float, plus a float, is such a sum, and often a true
// tie). Then the careful way decides. `fast` is false when it's needed.
QILIN_INLINE float madd_by_double(float a, float c, float b, bool subtract, bool& fast) {
    const double p = static_cast<double>(a) * static_cast<double>(c), bs = static_cast<double>(subtract ? -b : b);
    const double d = p + bs;
    const float r = static_cast<float>(d);
    fast = ordinary(r);
    if ((bits(d) & 0x1FFFFFFFull) == 0x10000000ull) {
        const double bb = d - p;
        if ((p - (d - bb)) + (bs - bb) != 0.0) fast = false;  // the sum was rounded: two roundings
    }
    return r;
}
#if defined(__FMA__) || defined(__aarch64__) || defined(_M_ARM64) || (defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__))
#define QILIN_FUSED_FLOAT 1
QILIN_INLINE float madd_fused(float a, float c, float b, bool subtract) {
#if defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(c), _mm_set_ss(subtract ? -b : b)));
#else
    return math::fma(a, c, subtract ? -b : b);
#endif
}
#endif
QILIN_INLINE float madd_s(float a, float c, float b, bool subtract) {
#if defined(QILIN_FUSED_FLOAT)
    const float r = madd_fused(a, c, b, subtract);
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
    return stands(r) ? r : madd_s_rare(a, c, b, subtract);
#else
    bool fast;
#if defined(QILIN_FMA_AT_RUN_TIME)
    // (One fused operation where the CPU has it, in place of a double product, a sum and the tie's check.)
    float r;
    if (g_fma) {
        r = fma_instruction(a, c, subtract ? -b : b);
        fast = ordinary(r);
    } else {
        r = madd_by_double(a, c, b, subtract, fast);
    }
#else
    const float r = madd_by_double(a, c, b, subtract, fast);
#endif
    return fast ? r : madd_s_rare(a, c, b, subtract);
#endif
}
QILIN_INLINE float neg_s(float f) { return ffrom(fbits(f) ^ 0x80000000u); }
QILIN_INLINE float abs_s(float f) { return ffrom(fbits(f) & 0x7FFFFFFFu); }
QILIN_INLINE float nabs_s(float f) { return ffrom(fbits(f) | 0x80000000u); }
QILIN_INLINE float neg_unless_nan_s(float f) { return f != f ? f : -f; }
// The double made of these words, less 2^52 (and 2^31 for a signed integer, whose sign bit was turned), as a compiler
// converts an integer (Emitter::find_conversions): the high word is 0x43300000, or it is just a subtraction.
QILIN_RARE double convert_other(uint32_t high, uint32_t low, uint64_t less) { return flush(sub(from_bits(uint64_t{high} << 32 | low), from_bits(less))); }
QILIN_INLINE double convert_double(uint32_t high, uint32_t low, uint64_t less) {
    if (high != 0x43300000u) [[unlikely]] return convert_other(high, low, less);
    return (less & 0x80000000u) ? static_cast<double>(static_cast<int32_t>(low ^ 0x80000000u)) : static_cast<double>(low);
}
QILIN_RARE float convert_other_f(uint32_t high, uint32_t low, uint64_t less) { return to_f(single(sub(from_bits(uint64_t{high} << 32 | low), from_bits(less)))); }
QILIN_INLINE float convert_float(uint32_t high, uint32_t low, uint64_t less) {
    if (high != 0x43300000u) [[unlikely]] return convert_other_f(high, low, less);
    return (less & 0x80000000u) ? static_cast<float>(static_cast<int32_t>(low ^ 0x80000000u)) : static_cast<float>(low);
}
// fnmadds, fnmsubs: neg_unless_nan_s(madd_s(...)). An ordinary result is no NaN: only the rest is asked.
QILIN_INLINE float nmadd_s(float a, float c, float b, bool subtract) {
#if defined(QILIN_FUSED_FLOAT)
    const float r = -madd_fused(a, c, b, subtract);
    if (ordinary_normal(r)) [[likely]] return r;
    QILIN_APART;
#if (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__)
    // (Clang makes one FNMADD of the two, which negates the product and b before it adds: where they
    // cancel, +0 for this one's -0. A zero is made again, the sum first.)
    if (r == 0.0f) {
        float sum = madd_fused(a, c, b, subtract);
        __asm__("" : "+w"(sum));
        return -sum;
    }
#endif
    return stands(r) ? r : neg_unless_nan_s(madd_s_rare(a, c, b, subtract));
#else
    return neg_unless_nan_s(madd_s(a, c, b, subtract));
#endif
}
// frsp on a single (and ps_sum's moved half): itself, but a denormal becomes a signed zero and a signalling NaN quiet.
QILIN_INLINE float single_s(float f) {
    const uint32_t m = fbits(f) & 0x7FFFFFFFu;
    return (m == 0 || m - 0x00800000u < 0x7F000000u) ? f : to_f(single(to_d(f)));
}
QILIN_INLINE float res_s(float f) { return to_f(estimate_reciprocal(to_d(f))); }
QILIN_INLINE float rsqrte_s(float f) { return to_f(single(estimate_rsqrt(to_d(f)))); }
QILIN_INLINE uint32_t compare_s(float a, float b) { return cr_field(a < b, a > b, a == b, uint32_t{a != a || b != b}); }

}  // namespace fp

// psq_l and psq_st by GQR i, any type, through read and write (hardware included). Types 1 to 3 are
// reserved (750CL User's Manual) and trap. psq_l of one element makes ps1 1.0.
QILIN_OUTLINE void psq_load_quantized(Cpu& c, uint32_t ea, unsigned i, bool w, double& ps0, double& ps1) {
    const uint32_t g = c.gqr[i];
    const unsigned type = (g >> 16) & 7, scale = (g >> 24) & 63;
    if (!fp::quant_valid(type)) [[unlikely]] c.hooks->trap(c, ea, "psq_l with an invalid GQR load type");
    const unsigned size = fp::quant_size(type);
    const auto element = [&](uint32_t a) { return fp::dequantize(type, scale, size == 1 ? read8(c, a) : size == 2 ? read16(c, a) : read32(c, a)); };
    const double v0 = element(ea), v1 = w ? 1.0 : element(ea + size);
    ps0 = v0;
    ps1 = v1;
}
QILIN_OUTLINE void psq_store_quantized(Cpu& c, uint32_t ea, unsigned i, bool w, double ps0, double ps1) {
    const uint32_t g = c.gqr[i];
    const unsigned type = g & 7, scale = (g >> 8) & 63;
    if (!fp::quant_valid(type)) [[unlikely]] c.hooks->trap(c, ea, "psq_st with an invalid GQR store type");
    const unsigned size = fp::quant_size(type);
    const auto element = [&](uint32_t a, double value) {
        const uint32_t v = fp::quantize(type, scale, value);
        if (size == 1) write8(c, a, v);
        else if (size == 2) write16(c, a, v);
        else write32(c, a, v);
    };
    element(ea, ps0);
    if (!w) element(ea + size, ps1);
}
template <typename A>
QILIN_INLINE void psq_load(Mem m, A ea, unsigned i, uint32_t g, bool w, double& ps0, double& ps1) {
    if (((g >> 16) & 7) == 0) [[likely]] {  // floats: lfs's conversion, two at a time
        if (w) {
            ps0 = fp::load_single(read32(m, ea)), ps1 = 1.0;
            return;
        }
        const uint64_t v = read64(m, ea);
        ps0 = fp::load_single(static_cast<uint32_t>(v >> 32)), ps1 = fp::load_single(static_cast<uint32_t>(v));
        return;
    }
    psq_load_quantized(m.c, ea, i, w, ps0, ps1);
}
template <typename A>
QILIN_INLINE void psq_store(Mem m, A ea, unsigned i, uint32_t g, bool w, double ps0, double ps1) {
    if ((g & 7) == 0) [[likely]] {
        if (w) return write32(m, ea, fp::store_single_ftz(ps0));
        return write64(m, ea, uint64_t{fp::store_single_ftz(ps0)} << 32 | fp::store_single_ftz(ps1));
    }
    psq_store_quantized(m.c, ea, i, w, ps0, ps1);
}

// Single mode's psq_l and psq_st (fp's single mode, above): floats move as their bits.
// The quantised types in floats throughout: an integer times a power of two is
// the same float whichever way it's reached (never a denormal: the scale stops
// at 2^-32), and a float's own value is what the double helpers scale too. A
// movie's decoder loads every DCT coefficient this way.
QILIN_OUTLINE void psq_load_quantized_s(Cpu& c, uint32_t ea, unsigned i, bool w, float& ps0, float& ps1) {
    const uint32_t g = c.gqr[i];
    const unsigned type = (g >> 16) & 7;
    const float k = fp::pow2f(-fp::signed_scale((g >> 24) & 63));
    float v0, v1 = 1.0f;
    switch (type) {
    case 4:
        v0 = static_cast<float>(read8(c, ea)) * k;
        if (!w) v1 = static_cast<float>(read8(c, ea + 1)) * k;
        break;
    case 5:
        v0 = static_cast<float>(read16(c, ea)) * k;
        if (!w) v1 = static_cast<float>(read16(c, ea + 2)) * k;
        break;
    case 6:
        v0 = static_cast<float>(static_cast<int8_t>(read8(c, ea))) * k;
        if (!w) v1 = static_cast<float>(static_cast<int8_t>(read8(c, ea + 1))) * k;
        break;
    case 7:
        v0 = static_cast<float>(static_cast<int16_t>(read16(c, ea))) * k;
        if (!w) v1 = static_cast<float>(static_cast<int16_t>(read16(c, ea + 2))) * k;
        break;
    default: {  // an invalid type: traps, as the double version does
        double d0, d1;
        psq_load_quantized(c, ea, i, w, d0, d1);
        v0 = fp::to_f(d0), v1 = fp::to_f(d1);
    }
    }
    ps0 = v0;
    ps1 = v1;
}
// One integer of type T in plain memory at a, scaled by k.
template <typename T>
QILIN_INLINE float dequantize_at(Mem m, uint32_t a, float k) {
    if constexpr (sizeof(T) == 1) return static_cast<float>(static_cast<int32_t>(static_cast<T>(m.base[a]))) * k;
    else return static_cast<float>(static_cast<int32_t>(static_cast<T>(read16_plain(m, a)))) * k;
}
// psq_l of integers of type T, scaled by k, from plain memory; false (nothing read) in the slow range.
template <typename T>
QILIN_INLINE bool psq_load_ints(Mem m, uint32_t ea, float k, bool w, float& ps0, float& ps1) {
    constexpr uint32_t n = sizeof(T);
    if (is_slow_n(ea, w ? n : 2 * n)) [[unlikely]] return false;
    ps1 = w ? 1.0f : dequantize_at<T>(m, ea + n, k);
    ps0 = dequantize_at<T>(m, ea, k);
    return true;
}
template <int = 0>
QILIN_APART_FN void psq_load_s_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, float& ps0, float& ps1);
template <bool Far = false, bool ByCall = kPsqIntsByCall, typename A>
QILIN_INLINE void psq_load_s(Mem m, A ea, unsigned i, uint32_t g, bool w, float& ps0, float& ps1) {
    if (((g >> 16) & 7) == 0) [[likely]] {
        if (w) {
            ps0 = fp::ffrom(read32(m, ea)), ps1 = 1.0f;
            return;
        }
        const uint64_t v = read64(m, ea);
        ps0 = fp::ffrom(static_cast<uint32_t>(v >> 32)), ps1 = fp::ffrom(static_cast<uint32_t>(v));
        return;
    }
    if constexpr (ByCall && !Far) {
        psq_load_s_far(m, ea, i, g, w, ps0, ps1);
    } else {
        // The integer types here too where the GQR isn't the SDK's float pair (GQR0; `i` is a
        // constant, so the test costs nothing there): the SDK's "fast cast" of a short, and a movie
        // decoder's coefficients (s16) and pixels (u8). A pair is one check of the range and one
        // load; the slow range and the invalid types go the general way.
        if (i != 0) {
            const float k = fp::pow2f(-fp::signed_scale((g >> 24) & 63));
            switch ((g >> 16) & 7) {
            case 4: if (psq_load_ints<uint8_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 5: if (psq_load_ints<uint16_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 6: if (psq_load_ints<int8_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 7: if (psq_load_ints<int16_t>(m, ea, k, w, ps0, ps1)) return; break;
            default: break;
            }
        }
        psq_load_quantized_s(m.c, ea, i, w, ps0, ps1);
    }
}
template <int>
QILIN_APART_FN void psq_load_s_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, float& ps0, float& ps1) { psq_load_s<true>(m, ea, i, g, w, ps0, ps1); }
// One element of an integer type for psq_st: k is 2^scale, lo and hi the type's ends.
QILIN_INLINE uint32_t quantize_s(float value, float k, float lo, float hi) {
    return static_cast<uint32_t>(fp::scale_and_clamp(value, k, lo, hi));
}
QILIN_OUTLINE void psq_store_quantized_s(Cpu& c, uint32_t ea, unsigned i, bool w, float ps0, float ps1) {
    const uint32_t g = c.gqr[i];
    const unsigned type = g & 7;
    const float k = fp::pow2f(fp::signed_scale((g >> 8) & 63));
    switch (type) {
    case 4:
        write8(c, ea, quantize_s(ps0, k, 0.0f, 255.0f));
        if (!w) write8(c, ea + 1, quantize_s(ps1, k, 0.0f, 255.0f));
        break;
    case 5:
        write16(c, ea, quantize_s(ps0, k, 0.0f, 65535.0f));
        if (!w) write16(c, ea + 2, quantize_s(ps1, k, 0.0f, 65535.0f));
        break;
    case 6:
        write8(c, ea, quantize_s(ps0, k, -128.0f, 127.0f));
        if (!w) write8(c, ea + 1, quantize_s(ps1, k, -128.0f, 127.0f));
        break;
    case 7:
        write16(c, ea, quantize_s(ps0, k, -32768.0f, 32767.0f));
        if (!w) write16(c, ea + 2, quantize_s(ps1, k, -32768.0f, 32767.0f));
        break;
    default: psq_store_quantized(c, ea, i, w, fp::to_d(ps0), w ? 0.0 : fp::to_d(ps1));  // an invalid type: traps
    }
}
QILIN_INLINE uint32_t psq_bits_s(float f) {  // a value in the single-subnormal range is stored as a signed zero
    const uint32_t b = fp::fbits(f);
    return (b & 0x7F800000u) ? b : b & 0x80000000u;
}
// psq_st of integers of type T, scaled by k, to plain memory; false (nothing written) in the slow range.
template <typename T>
QILIN_INLINE bool psq_store_ints(Mem m, uint32_t ea, float k, bool w, float ps0, float ps1) {
    constexpr uint32_t n = sizeof(T);
    constexpr float lo = static_cast<float>(std::numeric_limits<T>::min()), hi = static_cast<float>(std::numeric_limits<T>::max());
    if (is_slow_n(ea, w ? n : 2 * n)) [[unlikely]] return false;
    const uint32_t b0 = quantize_s(ps0, k, lo, hi);
    if constexpr (n == 1) {
        if (w) {
            m.base[ea] = static_cast<uint8_t>(b0);
            return true;
        }
        const uint16_t s = static_cast<uint16_t>((b0 & 0xFFu) | (quantize_s(ps1, k, lo, hi) & 0xFFu) << 8);  // (b0 at ea: memory order)
        std::memcpy(m.base + ea, &s, 2);
    } else {
        if (w) {
            write16_plain(m, ea, b0);
            return true;
        }
        put32(m, ea, (b0 & 0xFFFFu) << 16 | (quantize_s(ps1, k, lo, hi) & 0xFFFFu));
    }
    return true;
}
template <int = 0>
QILIN_APART_FN void psq_store_s_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, float ps0, float ps1);
template <bool Far = false, bool ByCall = kPsqIntsByCall, typename A>
QILIN_INLINE void psq_store_s(Mem m, A ea, unsigned i, uint32_t g, bool w, float ps0, float ps1, bool flushed = false) {
    if ((g & 7) == 0) [[likely]] {
        if (flushed) {
            if (w) return writef32(m, ea, ps0);
            return write64(m, ea, uint64_t{fp::fbits(ps0)} << 32 | fp::fbits(ps1));
        }
        if (w) return write32(m, ea, psq_bits_s(ps0));
        return write64(m, ea, uint64_t{psq_bits_s(ps0)} << 32 | psq_bits_s(ps1));
    }
    if constexpr (ByCall && !Far) {
        psq_store_s_far(m, ea, i, g, w, ps0, ps1);
    } else {
        // The integer types here too where the GQR isn't the SDK's float pair (GQR0; `i` is a
        // constant, so the test costs nothing there): a movie's pixels (u8, 96 pairs in each decoded
        // row) and coefficients (s16), JSystem's GQR2. A pair is one check of the range and one
        // store; the slow range and the invalid types go the general way.
        if (i != 0) {
            const float k = fp::pow2f(fp::signed_scale((g >> 8) & 63));
            switch (g & 7) {
            case 4: if (psq_store_ints<uint8_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 5: if (psq_store_ints<uint16_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 6: if (psq_store_ints<int8_t>(m, ea, k, w, ps0, ps1)) return; break;
            case 7: if (psq_store_ints<int16_t>(m, ea, k, w, ps0, ps1)) return; break;
            default: break;
            }
        }
        psq_store_quantized_s(m.c, ea, i, w, ps0, ps1);
    }
}
template <int>
QILIN_APART_FN void psq_store_s_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, float ps0, float ps1) { psq_store_s<true>(m, ea, i, g, w, ps0, ps1); }

// psq_l and psq_st through the stack pointer (a prologue saving the halves it uses, the
// epilogue restoring them, with the SDK's GQR0 of floats): the float pairs as plain stack
// memory, anything else the general way.
template <typename A>
QILIN_INLINE void psq_load_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, double& ps0, double& ps1) {
    if (((g >> 16) & 7) == 0 && !w) [[likely]] {
#if defined(__aarch64__) && QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
        // Both halves widened at once, unless one is a NaN.
        const float32x2_t q = vreinterpret_f32_u8(vrev32_u8(vld1_u8(host(m, ea))));
        const float least = vpmins_f32(q);
        if (least == least) [[likely]] {
            const float64x2_t d = vcvt_f64_f32(q);
            ps0 = vgetq_lane_f64(d, 0), ps1 = vgetq_lane_f64(d, 1);
            return;
        }
#endif
        const uint64_t v = read64_stack(m, ea);
        ps0 = fp::load_single(static_cast<uint32_t>(v >> 32)), ps1 = fp::load_single(static_cast<uint32_t>(v));
        return;
    }
    psq_load(m, ea, i, g, w, ps0, ps1);
}
template <typename A>
QILIN_INLINE void psq_store_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, double ps0, double ps1) {
    if ((g & 7) == 0 && !w) [[likely]] {
#if defined(__aarch64__) && QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
        // Both halves narrowed, where they are singles' values (one test: fp::to_f_same), turned together,
        // and a subnormal's bits dropped (ps::flush_subnormal).
        float f0, f1;
        if (int(fp::to_f_same(ps0, f0)) & int(fp::to_f_same(ps1, f1))) [[likely]] {
            const uint32x2_t b = vreinterpret_u32_f32(vset_lane_f32(f1, vdup_n_f32(f0), 1));
            const uint32x2_t none = vcgt_u32(vdup_n_u32(0x01000000u), vshl_n_u32(b, 1));
            return vst1_u8(host(m, ea), vrev32_u8(vreinterpret_u8_u32(vbic_u32(b, vshr_n_u32(none, 1)))));
        }
#endif
        return write64_stack(m, ea, uint64_t{fp::store_single_ftz(ps0)} << 32 | fp::store_single_ftz(ps1));
    }
    psq_store(m, ea, i, g, w, ps0, ps1);
}
template <typename A>
QILIN_INLINE void psq_load_s_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, float& ps0, float& ps1) {
    if (((g >> 16) & 7) == 0 && !w) [[likely]] {
        const uint64_t v = read64_stack(m, ea);
        ps0 = fp::ffrom(static_cast<uint32_t>(v >> 32)), ps1 = fp::ffrom(static_cast<uint32_t>(v));
        return;
    }
    psq_load_s(m, ea, i, g, w, ps0, ps1);
}
template <typename A>
QILIN_INLINE void psq_store_s_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, float ps0, float ps1, bool flushed = false) {
    if ((g & 7) == 0 && !w) [[likely]] return write64_stack(m, ea, flushed ? uint64_t{fp::fbits(ps0)} << 32 | fp::fbits(ps1)
                                                                          : uint64_t{psq_bits_s(ps0)} << 32 | psq_bits_s(ps1));
    psq_store_s(m, ea, i, g, w, ps0, ps1, flushed);
}

// ---- single mode's paired singles as one vector ("vector mode", lift.cpp)
//
// A single-mode function with paired-single work keeps each FPR as one ps::V: ps0 in lane 0,
// ps1 in lane 1 (on x86 lanes 2 and 3 are never looked at). Every operation gives, bit for bit,
// what the scalar single-mode helpers above give for the two halves: the host's own vector
// arithmetic is, lane by lane, the host's scalar arithmetic those helpers start from, and where
// a lane's result is not ordinary (fp::ordinary: a NaN, an infinity, at or below the smallest
// normal single) both lanes are done again by the scalar helpers themselves. Everything else is
// moving bits (signs, merges, loads and stores). The Cpu keeps its doubles: only a lifted
// function's locals are vectors. Tested lane by lane against the scalar helpers (qilin_tests).
//
// Three implementations: SSE2 (SSE4.1 and FMA where the build has them, FMA also at run time
// as fp::fused), NEON on ARM64, and plain pairs of floats (QILIN_PS_SCALAR forces it).
// The rare paths' convention: on Windows x64 vectors go in registers only with __vectorcall.
#if QILIN_PS_IMPL == 1 && defined(_MSC_VER) && defined(_M_X64)
#define QILIN_VCALL __vectorcall
#else
#define QILIN_VCALL
#endif
namespace ps {
// (Each implementation in a namespace of its own: tests build the others beside the default.)
#if QILIN_PS_IMPL == 1
inline namespace sse {
#elif QILIN_PS_IMPL == 2
inline namespace neon {
#else
inline namespace pairs {
#endif

// psq_l and psq_st's integer types (T: uint8_t, int8_t, uint16_t, int16_t) at host bytes p, in
// guest order (big-endian), w: one element. The lanes as integers, for the implementations that
// gather them one at a time (NEON, pairs), and the bytes to write for two lanes' (or one's)
// quantised values, as psq_store_ints writes them.
template <typename T>
QILIN_INLINE int32_t int_at(const uint8_t* p) {
    if constexpr (sizeof(T) == 1) return static_cast<int32_t>(static_cast<T>(p[0]));
    else {
        uint16_t v;
        std::memcpy(&v, p, 2);
        return static_cast<int32_t>(static_cast<T>(std::byteswap(v)));
    }
}
template <typename T>
QILIN_INLINE void put_ints(uint8_t* p, uint32_t b0, uint32_t b1, bool w) {
    if constexpr (sizeof(T) == 1) {
        if (w) {
            p[0] = static_cast<uint8_t>(b0);
            return;
        }
        const uint16_t v = static_cast<uint16_t>((b0 & 0xFFu) | (b1 & 0xFFu) << 8);  // (b0 at p: memory order)
        std::memcpy(p, &v, 2);
    } else {
        if (w) {
            const uint16_t v = std::byteswap(static_cast<uint16_t>(b0));
            std::memcpy(p, &v, 2);
            return;
        }
        const uint32_t v = std::byteswap((b0 & 0xFFFFu) << 16 | (b1 & 0xFFFFu));
        std::memcpy(p, &v, 4);
    }
}
template <typename T>
inline constexpr float kIntLo = static_cast<float>(std::numeric_limits<T>::min());
template <typename T>
inline constexpr float kIntHi = static_cast<float>(std::numeric_limits<T>::max());

#if QILIN_PS_IMPL == 1
using V = __m128;
QILIN_INLINE V zero() { return _mm_setzero_ps(); }
QILIN_INLINE float lo(V q) { return _mm_cvtss_f32(q); }
QILIN_INLINE float hi(V q) { return _mm_cvtss_f32(_mm_shuffle_ps(q, q, 0x55)); }
QILIN_INLINE V make(float a, float b) { return _mm_unpacklo_ps(_mm_set_ss(a), _mm_set_ss(b)); }
QILIN_INLINE V splat(float a) { return _mm_set1_ps(a); }
QILIN_INLINE V set_lo(V q, float a) { return _mm_move_ss(q, _mm_set_ss(a)); }
QILIN_INLINE V set_hi(V q, float a) { return _mm_unpacklo_ps(q, _mm_set_ss(a)); }
QILIN_INLINE __m128i ibits(V q) { return _mm_castps_si128(q); }
QILIN_INLINE V fbits(__m128i q) { return _mm_castsi128_ps(q); }
// The lanes (bits 0 and 1) that aren't fp::ordinary_normal: (b << 1) - 0x01000002 <= 0xFDFFFFFC
// unsigned, as a signed comparison (both sides with the top bit flipped).
QILIN_INLINE __m128i shifted(V r) { return _mm_add_epi32(ibits(r), ibits(r)); }
QILIN_INLINE int not_normal(V r) {
    const __m128i t = _mm_add_epi32(shifted(r), _mm_set1_epi32(0x7EFFFFFE));
    return _mm_movemask_ps(fbits(_mm_cmpgt_epi32(t, _mm_set1_epi32(0x7DFFFFFC)))) & 3;
}
// ... and of those, the ones that aren't zero either (fp::ordinary_rest): not ordinary.
QILIN_INLINE int not_ordinary(V r) {
    const __m128i u = shifted(r);
    const __m128i bad = _mm_cmpgt_epi32(_mm_add_epi32(u, _mm_set1_epi32(0x7EFFFFFE)), _mm_set1_epi32(0x7DFFFFFC));
    return _mm_movemask_ps(fbits(_mm_andnot_si128(_mm_cmpeq_epi32(u, _mm_setzero_si128()), bad))) & 3;
}
QILIN_INLINE int not_standing(V r) { return not_ordinary(r); }
QILIN_INLINE V add_fast(V a, V b) { return _mm_add_ps(a, b); }
QILIN_INLINE V sub_fast(V a, V b) { return _mm_sub_ps(a, b); }
QILIN_INLINE V mul_fast(V a, V b) { return _mm_mul_ps(a, b); }
QILIN_INLINE V div_fast(V a, V b) { return _mm_div_ps(a, b); }
QILIN_INLINE V sign() { return _mm_set1_ps(-0.0f); }
QILIN_INLINE V neg(V q) { return _mm_xor_ps(q, sign()); }
QILIN_INLINE V abs(V q) { return _mm_andnot_ps(sign(), q); }
QILIN_INLINE V nabs(V q) { return _mm_or_ps(q, sign()); }
QILIN_INLINE V neg_unless_nan(V q) { return _mm_xor_ps(q, _mm_and_ps(_mm_cmpord_ps(q, q), sign())); }
// a >= -0.0f ? c : b, per lane (false for a NaN, as the scalar comparison).
QILIN_INLINE V sel(V a, V c, V b) {
    const V m = _mm_cmple_ps(sign(), a);
#if defined(QILIN_PS_SSE41)
    return _mm_blendv_ps(b, c, m);
#else
    return _mm_or_ps(_mm_and_ps(m, c), _mm_andnot_ps(m, b));
#endif
}
QILIN_INLINE V merge00(V a, V b) { return _mm_unpacklo_ps(a, b); }
QILIN_INLINE V merge01(V a, V b) { return _mm_move_ss(b, a); }
QILIN_INLINE V merge10(V a, V b) { return _mm_unpacklo_ps(_mm_shuffle_ps(a, a, 0x55), b); }
QILIN_INLINE V merge11(V a, V b) {
    const V t = _mm_unpacklo_ps(a, b);
    return _mm_movehl_ps(t, t);
}
QILIN_INLINE V dup_lo(V q) { return _mm_shuffle_ps(q, q, 0x00); }
QILIN_INLINE V dup_hi(V q) { return _mm_shuffle_ps(q, q, 0x55); }
// Two big-endian words as read (ps0 the high one), and back: the low 64 bits hold ps1:ps0.
QILIN_INLINE V from_pair(uint64_t v) { return fbits(_mm_cvtsi64_si128(static_cast<long long>((v >> 32) | (v << 32)))); }
QILIN_INLINE uint64_t to_pair(V q) {
    const uint64_t v = static_cast<uint64_t>(_mm_cvtsi128_si64(ibits(q)));
    return (v >> 32) | (v << 32);
}
// psq_bits_s per lane: a value in the single-subnormal range keeps only its sign.
QILIN_INLINE V flush_subnormal(V q) {
    const __m128i b = ibits(q);
    const __m128i z = _mm_cmpeq_epi32(_mm_and_si128(b, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128());
    return fbits(_mm_andnot_si128(_mm_and_si128(z, _mm_set1_epi32(0x7FFFFFFF)), b));
}
// a * c + b with one rounding, both lanes, where the host has the instruction.
#if defined(__FMA__) || (defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__))
#define QILIN_PS_FUSED 1
#if defined(__clang__)
QILIN_INLINE V fma_fast(V a, V c, V b) { return __builtin_elementwise_fma(a, c, b); }
#else
QILIN_INLINE V fma_fast(V a, V c, V b) { return _mm_fmadd_ps(a, c, b); }
#endif
#elif defined(QILIN_FMA_AT_RUN_TIME)
#define QILIN_PS_FUSED_AT_RUN_TIME 1
#if defined(_MSC_VER) && !defined(__clang__)
QILIN_INLINE V fma_fast(V a, V c, V b) { return _mm_fmadd_ps(a, c, b); }
#else
QILIN_INLINE V fma_fast(V a, V c, V b) {
    __asm__("vfmadd213ps %2, %1, %0" : "+x"(a) : "x"(c), "x"(b));  // a = c * a + b
    return a;
}
#endif
#endif
// psq_l of integers: the n (w) or 2n bytes at p to 32-bit lanes (SSE4.1's extensions and byte
// shuffle, or SSE2's unpacks and shifts), converted, times k: exact both ways (an integer of 16
// bits or fewer is a single, and so is its product by a power of two from 2^-31 to 2^32), so
// the same float as psq_load_ints's per element. Lane 1 is 1.0 for w.
template <typename T>
QILIN_INLINE V load_ints(const uint8_t* p, bool w, float k) {
    __m128i x;
    if constexpr (sizeof(T) == 1) {
        if (w) x = _mm_cvtsi32_si128(p[0]);
        else {
            uint16_t v;
            std::memcpy(&v, p, 2);
            x = _mm_cvtsi32_si128(v);
        }
    } else {
        if (w) {
            uint16_t v;
            std::memcpy(&v, p, 2);
            x = _mm_cvtsi32_si128(v);
        } else {
            int32_t v;
            std::memcpy(&v, p, 4);
            x = _mm_cvtsi32_si128(v);
        }
    }
    __m128i n;
    if constexpr (std::is_same_v<T, uint8_t>) {
#if defined(QILIN_PS_SSE41)
        n = _mm_cvtepu8_epi32(x);
#else
        n = _mm_unpacklo_epi16(_mm_unpacklo_epi8(x, _mm_setzero_si128()), _mm_setzero_si128());
#endif
    } else if constexpr (std::is_same_v<T, int8_t>) {
#if defined(QILIN_PS_SSE41)
        n = _mm_cvtepi8_epi32(x);
#else
        const __m128i t = _mm_unpacklo_epi8(x, x);
        n = _mm_srai_epi32(_mm_unpacklo_epi16(t, t), 24);
#endif
    } else {
        // Big-endian halves: each one's bytes swapped into a lane (the top half of it for the
        // signed type, then shifted down with its sign).
        constexpr bool s = std::is_same_v<T, int16_t>;
#if defined(QILIN_PS_SSE41)
        n = s ? _mm_srai_epi32(_mm_shuffle_epi8(x, _mm_setr_epi8(-1, -1, 1, 0, -1, -1, 3, 2, -1, -1, -1, -1, -1, -1, -1, -1)), 16)
              : _mm_shuffle_epi8(x, _mm_setr_epi8(1, 0, -1, -1, 3, 2, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
#else
        const __m128i h = _mm_or_si128(_mm_slli_epi16(x, 8), _mm_srli_epi16(x, 8));
        n = s ? _mm_srai_epi32(_mm_unpacklo_epi16(_mm_setzero_si128(), h), 16) : _mm_unpacklo_epi16(h, _mm_setzero_si128());
#endif
    }
    const V r = _mm_mul_ps(_mm_cvtepi32_ps(n), _mm_set1_ps(k));
    return w ? set_hi(r, 1.0f) : r;
}
// psq_st of integers, both lanes as fp::scale_and_clamp gives them. The conversion makes 0x80000000 of
// every lane outside an int32's range and of every NaN: right for the negative ones, and one less,
// 0x7FFFFFFF, is right for the positive ones (whose bits are above those of the last float below 2^31).
// The packs then clamp to the type.
template <typename T>
QILIN_INLINE void store_ints(uint8_t* p, V q, float k, bool w) {
    const V x = _mm_mul_ps(q, _mm_set1_ps(k));
    const __m128i over = _mm_cmpgt_epi32(ibits(x), _mm_set1_epi32(0x4EFFFFFF));
    const __m128i n = _mm_add_epi32(_mm_cvttps_epi32(x), over);
    if constexpr (sizeof(T) == 1) {
        const __m128i h = _mm_packs_epi32(n, n);
        const uint32_t v = static_cast<uint32_t>(_mm_cvtsi128_si32(std::is_same_v<T, uint8_t> ? _mm_packus_epi16(h, h) : _mm_packs_epi16(h, h)));
        std::memcpy(p, &v, w ? 1 : 2);
    } else {
        __m128i h;
        if constexpr (std::is_same_v<T, int16_t>) {
            h = _mm_packs_epi32(n, n);
        } else {
#if defined(QILIN_PS_SSE41)
            h = _mm_packus_epi32(n, n);
#else
            // (SSE2 packs signed halves only: negative lanes to 0, then through the signed range and back.)
            const __m128i m = _mm_sub_epi32(_mm_andnot_si128(_mm_srai_epi32(n, 31), n), _mm_set1_epi32(0x8000));
            h = _mm_xor_si128(_mm_packs_epi32(m, m), _mm_set1_epi16(-0x8000));
#endif
        }
        const uint32_t v = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_or_si128(_mm_slli_epi16(h, 8), _mm_srli_epi16(h, 8))));
        std::memcpy(p, &v, w ? 2 : 4);
    }
}

#elif QILIN_PS_IMPL == 2
using V = float32x2_t;
QILIN_INLINE V zero() { return vdup_n_f32(0.0f); }
QILIN_INLINE float lo(V q) { return vget_lane_f32(q, 0); }
QILIN_INLINE float hi(V q) { return vget_lane_f32(q, 1); }
QILIN_INLINE V make(float a, float b) { return vset_lane_f32(b, vdup_n_f32(a), 1); }
QILIN_INLINE V splat(float a) { return vdup_n_f32(a); }
QILIN_INLINE V set_lo(V q, float a) { return vset_lane_f32(a, q, 0); }
QILIN_INLINE V set_hi(V q, float a) { return vset_lane_f32(a, q, 1); }
QILIN_INLINE uint32x2_t ibits(V q) { return vreinterpret_u32_f32(q); }
QILIN_INLINE V fbits(uint32x2_t q) { return vreinterpret_f32_u32(q); }
QILIN_INLINE bool any(uint32x2_t m) { return vget_lane_u64(vreinterpret_u64_u32(m), 0) != 0; }
// The lanes that aren't fp::ordinary_normal, (b << 1) - 0x01000002 <= 0xFDFFFFFC (unsigned); and
// of those, the ones that aren't zero either: not ordinary.
QILIN_INLINE uint32x2_t normal(uint32x2_t u) { return vcle_u32(vsub_u32(u, vdup_n_u32(0x01000002u)), vdup_n_u32(0xFDFFFFFCu)); }
// The first test by the exponent alone, 2 to 254 (as the scalar one on ARM64): plus one, in a word
// without the sign, it is 3 or more there, and 0 to 2 for the rest. The compiler makes a vector's
// constants anew in every block, and there is one per operation: these two are one instruction
// each, the exact test's three each. The two lanes' answer as a double against zero (it is no zero
// with either lane set: a NaN, or with the low one alone a subnormal, which FPCR's default keeps):
// one comparison, where gathering the lanes and taking them to an integer register were three steps.
QILIN_INLINE int not_normal(V r) {
    const uint32x2_t next = vsub_u32(vshl_n_u32(ibits(r), 1), vdup_n_u32(0xFF000000u)), bad = vcgt_u32(vdup_n_u32(0x03000000u), next);
#if defined(QILIN_PS_NEON_SHIM)
    return any(bad);
#else
    return vget_lane_f64(vreinterpret_f64_u32(bad), 0) != 0.0;
#endif
}
QILIN_INLINE int not_ordinary(V r) {
    const uint32x2_t u = vshl_n_u32(ibits(r), 1);
    return any(vbic_u32(vmvn_u32(normal(u)), vceq_u32(u, vdup_n_u32(0))));
}
// ... asked where not_normal has said that there is one: the same lanes less those that are zero (fp::stands).
QILIN_INLINE int not_standing(V r) {
    const uint32x2_t next = vsub_u32(vshl_n_u32(ibits(r), 1), vdup_n_u32(0xFF000000u)), bad = vcgt_u32(vdup_n_u32(0x03000000u), next);
    const uint32x2_t left = vbic_u32(bad, vceq_f32(r, vdup_n_f32(0.0f)));
#if defined(QILIN_PS_NEON_SHIM)
    return any(left);
#else
    return vget_lane_f64(vreinterpret_f64_u32(left), 0) != 0.0;
#endif
}
QILIN_INLINE V add_fast(V a, V b) { return vadd_f32(a, b); }
QILIN_INLINE V sub_fast(V a, V b) { return vsub_f32(a, b); }
QILIN_INLINE V mul_fast(V a, V b) { return vmul_f32(a, b); }
QILIN_INLINE V div_fast(V a, V b) { return vdiv_f32(a, b); }
// Signs: FNEG and FABS turn and clear the bit whatever the lane holds, a NaN too, and take no constant.
QILIN_INLINE uint32x2_t sign() { return vdup_n_u32(0x80000000u); }
QILIN_INLINE V neg(V q) { return vneg_f32(q); }
QILIN_INLINE V abs(V q) { return vabs_f32(q); }
QILIN_INLINE V nabs(V q) { return fbits(vorr_u32(ibits(q), sign())); }
QILIN_INLINE V neg_unless_nan(V q) { return fbits(veor_u32(ibits(q), vand_u32(vceq_f32(q, q), sign()))); }
QILIN_INLINE V sel(V a, V c, V b) { return vbsl_f32(vcgez_f32(a), c, b); }
QILIN_INLINE V merge00(V a, V b) { return vzip1_f32(a, b); }
QILIN_INLINE V merge01(V a, V b) { return vset_lane_f32(vget_lane_f32(a, 0), b, 0); }
QILIN_INLINE V merge10(V a, V b) { return vext_f32(a, b, 1); }
QILIN_INLINE V merge11(V a, V b) { return vzip2_f32(a, b); }
QILIN_INLINE V dup_lo(V q) { return vdup_lane_f32(q, 0); }
QILIN_INLINE V dup_hi(V q) { return vdup_lane_f32(q, 1); }
QILIN_INLINE V from_pair(uint64_t v) { return vreinterpret_f32_u64(vcreate_u64((v >> 32) | (v << 32))); }
QILIN_INLINE uint64_t to_pair(V q) {
    const uint64_t v = vget_lane_u64(vreinterpret_u64_f32(q), 0);
    return (v >> 32) | (v << 32);
}
QILIN_INLINE V flush_subnormal(V q) {
    // (Without its sign below 2^24: no exponent. That lane's all ones, moved down one, are what to clear.)
    const uint32x2_t b = ibits(q), z = vcgt_u32(vdup_n_u32(0x01000000u), vshl_n_u32(b, 1));
    return fbits(vbic_u32(b, vshr_n_u32(z, 1)));
}
#define QILIN_PS_FUSED 1
QILIN_INLINE V fma_fast(V a, V c, V b) { return vfma_f32(b, a, c); }  // b + a * c, one rounding
// psq_l of integers: the lanes gathered as integers, converted and scaled together (exact, as
// the SSE form says). Lane 1 is 1.0 for w.
template <typename T>
QILIN_INLINE V load_ints(const uint8_t* p, bool w, float k) {
#if defined(QILIN_PS_NEON_SHIM)
    const uint32_t a = static_cast<uint32_t>(int_at<T>(p)), b = w ? 0u : static_cast<uint32_t>(int_at<T>(p + sizeof(T)));
    const int32x2_t n = vreinterpret_s32_u64(vcreate_u64(uint64_t{b} << 32 | a));
#else
    // (Both numbers in one load, turned and widened where they are.)
    uint8x8_t v = vdup_n_u8(0);
    if constexpr (sizeof(T) == 2) {
        uint32_t two = 0;
        std::memcpy(&two, p, w ? 2 : 4);
        v = vrev16_u8(vreinterpret_u8_f32(vset_lane_f32(std::bit_cast<float>(two), vdup_n_f32(0.0f), 0)));
    } else {
        v = vld1_lane_u8(p, v, 0);
        if (!w) v = vld1_lane_u8(p + 1, v, 1);
    }
    int32x2_t n;
    if constexpr (std::is_same_v<T, int16_t>) n = vget_low_s32(vmovl_s16(vreinterpret_s16_u8(v)));
    else if constexpr (std::is_same_v<T, uint16_t>) n = vreinterpret_s32_u32(vget_low_u32(vmovl_u16(vreinterpret_u16_u8(v))));
    else if constexpr (std::is_same_v<T, int8_t>) n = vget_low_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(v)))));
    else n = vreinterpret_s32_u32(vget_low_u32(vmovl_u16(vget_low_u16(vmovl_u8(v)))));
#endif
    const V r = vmul_f32(vcvt_f32_s32(n), vdup_n_f32(k));
    return w ? set_hi(r, 1.0f) : r;
}
// psq_st of integers, both lanes as fp::scale_and_clamp: the integer minimum, then the maximum that
// gives the number where the other operand is a NaN.
template <typename T>
QILIN_INLINE void store_ints(uint8_t* p, V q, float k, bool w) {
    const int32x2_t x = vreinterpret_s32_f32(vmul_f32(q, vdup_n_f32(k)));
    const V low = vreinterpret_f32_s32(vmin_s32(x, vreinterpret_s32_f32(vdup_n_f32(kIntHi<T>))));
    const int32x2_t whole = vcvt_s32_f32(vmaxnm_f32(low, vdup_n_f32(kIntLo<T>)));
#if defined(QILIN_PS_NEON_SHIM)
    const uint64_t n = vget_lane_u64(vreinterpret_u64_s32(whole), 0);
    put_ints<T>(p, static_cast<uint32_t>(n), static_cast<uint32_t>(n >> 32), w);
#else
    // (In the type's range by now: its low bytes are the number, signed or not.)
    const uint8x8_t half = vreinterpret_u8_u16(vmovn_u32(vcombine_u32(vreinterpret_u32_s32(whole), vreinterpret_u32_s32(whole))));
    if constexpr (sizeof(T) == 2) {
        const uint8x8_t turned = vrev16_u8(half);
        if (w) vst1_lane_u8(p, turned, 0), vst1_lane_u8(p + 1, turned, 1);
        else {
            const float two = vget_lane_f32(vreinterpret_f32_u8(turned), 0);
            std::memcpy(p, &two, 4);
        }
    } else {
        vst1_lane_u8(p, half, 0);
        if (!w) vst1_lane_u8(p + 1, half, 2);
    }
#endif
}

#else
struct V {
    float a, b;
};
QILIN_INLINE V zero() { return {0.0f, 0.0f}; }
QILIN_INLINE float lo(V q) { return q.a; }
QILIN_INLINE float hi(V q) { return q.b; }
QILIN_INLINE V make(float a, float b) { return {a, b}; }
QILIN_INLINE V splat(float a) { return {a, a}; }
QILIN_INLINE V set_lo(V q, float a) { return {a, q.b}; }
QILIN_INLINE V set_hi(V q, float a) { return {q.a, a}; }
QILIN_INLINE V neg(V q) { return {fp::neg_s(q.a), fp::neg_s(q.b)}; }
QILIN_INLINE V abs(V q) { return {fp::abs_s(q.a), fp::abs_s(q.b)}; }
QILIN_INLINE V nabs(V q) { return {fp::nabs_s(q.a), fp::nabs_s(q.b)}; }
QILIN_INLINE V neg_unless_nan(V q) { return {fp::neg_unless_nan_s(q.a), fp::neg_unless_nan_s(q.b)}; }
QILIN_INLINE V sel(V a, V c, V b) { return {a.a >= -0.0f ? c.a : b.a, a.b >= -0.0f ? c.b : b.b}; }
QILIN_INLINE V merge00(V a, V b) { return {a.a, b.a}; }
QILIN_INLINE V merge01(V a, V b) { return {a.a, b.b}; }
QILIN_INLINE V merge10(V a, V b) { return {a.b, b.a}; }
QILIN_INLINE V merge11(V a, V b) { return {a.b, b.b}; }
QILIN_INLINE V dup_lo(V q) { return {q.a, q.a}; }
QILIN_INLINE V dup_hi(V q) { return {q.b, q.b}; }
QILIN_INLINE V from_pair(uint64_t v) { return {fp::ffrom(static_cast<uint32_t>(v >> 32)), fp::ffrom(static_cast<uint32_t>(v))}; }
QILIN_INLINE uint64_t to_pair(V q) { return uint64_t{fp::fbits(q.a)} << 32 | fp::fbits(q.b); }
QILIN_INLINE V flush_subnormal(V q) { return {fp::ffrom(psq_bits_s(q.a)), fp::ffrom(psq_bits_s(q.b))}; }
template <typename T>
QILIN_INLINE V load_ints(const uint8_t* p, bool w, float k) {
    return {static_cast<float>(int_at<T>(p)) * k, w ? 1.0f : static_cast<float>(int_at<T>(p + sizeof(T))) * k};
}
template <typename T>
QILIN_INLINE void store_ints(uint8_t* p, V q, float k, bool w) {
    put_ints<T>(p, quantize_s(q.a, k, kIntLo<T>, kIntHi<T>), w ? 0u : quantize_s(q.b, k, kIntLo<T>, kIntHi<T>), w);
}
#endif

// Both lanes by the scalar helpers: the rare paths, and the operations kept scalar.
QILIN_RARE V QILIN_VCALL add_rare(V a, V b) { return make(fp::add_s(lo(a), lo(b)), fp::add_s(hi(a), hi(b))); }
QILIN_RARE V QILIN_VCALL sub_rare(V a, V b) { return make(fp::sub_s(lo(a), lo(b)), fp::sub_s(hi(a), hi(b))); }
QILIN_RARE V QILIN_VCALL mul_rare(V a, V c) { return make(fp::mul_s(lo(a), lo(c)), fp::mul_s(hi(a), hi(c))); }
QILIN_RARE V QILIN_VCALL div_rare(V a, V b) { return make(fp::div_s(lo(a), lo(b)), fp::div_s(hi(a), hi(b))); }
QILIN_INLINE V madd_lanes(V a, V c, V b, bool subtract) {
    return make(fp::madd_s(lo(a), lo(c), lo(b), subtract), fp::madd_s(hi(a), hi(c), hi(b), subtract));
}
QILIN_RARE V QILIN_VCALL madd_rare(V a, V c, V b, bool subtract) { return madd_lanes(a, c, b, subtract); }

#if QILIN_PS_IMPL == 0
QILIN_INLINE V add(V a, V b) { return {fp::add_s(a.a, b.a), fp::add_s(a.b, b.b)}; }
QILIN_INLINE V sub(V a, V b) { return {fp::sub_s(a.a, b.a), fp::sub_s(a.b, b.b)}; }
QILIN_INLINE V mul(V a, V c) { return {fp::mul_s(a.a, c.a), fp::mul_s(a.b, c.b)}; }
QILIN_INLINE V div(V a, V b) { return {fp::div_s(a.a, b.a), fp::div_s(a.b, b.b)}; }
QILIN_INLINE V madd(V a, V c, V b, bool subtract) { return madd_lanes(a, c, b, subtract); }
QILIN_INLINE V nmadd(V a, V c, V b, bool subtract) { return neg_unless_nan(madd(a, c, b, subtract)); }
#else
// The host's result where both lanes are ordinary (one test of both, a second for zeros only
// where the first fails, as the scalar helpers), else both lanes the scalar way.
QILIN_INLINE V add(V a, V b) {
    const V r = add_fast(a, b);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return add_rare(a, b);
    }
    return r;
}
QILIN_INLINE V sub(V a, V b) {
    const V r = sub_fast(a, b);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return sub_rare(a, b);
    }
    return r;
}
QILIN_INLINE V mul(V a, V c) {  // (a single frC is its own 25-bit rounding, as fp::mul_s)
    const V r = mul_fast(a, c);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return mul_rare(a, c);
    }
    return r;
}
QILIN_INLINE V div(V a, V b) {
    const V r = div_fast(a, b);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return div_rare(a, b);
    }
    return r;
}
// a * c + b (or - b), rounded once: the fused instruction where fp::madd_s uses it, with its
// check; else (no FMA on this CPU) fp::madd_s per lane.
QILIN_INLINE V madd(V a, V c, V b, bool subtract) {
#if defined(QILIN_PS_FUSED) || defined(QILIN_PS_FUSED_AT_RUN_TIME)
#if defined(QILIN_PS_FUSED_AT_RUN_TIME)
    if (!fp::g_fma) return madd_lanes(a, c, b, subtract);
#endif
    const V r = fma_fast(a, c, subtract ? neg(b) : b);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return madd_rare(a, c, b, subtract);
    }
    return r;
#else
    return madd_lanes(a, c, b, subtract);
#endif
}
// neg_unless_nan(madd(...)): an ordinary result is no NaN.
QILIN_INLINE V nmadd(V a, V c, V b, bool subtract) {
#if defined(QILIN_PS_FUSED)
    const V r = neg(fma_fast(a, c, subtract ? neg(b) : b));
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return neg_unless_nan(madd_rare(a, c, b, subtract));
    }
    return r;
#else
    return neg_unless_nan(madd(a, c, b, subtract));
#endif
}
#endif

#if QILIN_PS_IMPL == 0
QILIN_INLINE V sum0(V a, V b, V c) { return make(fp::add_s(lo(a), hi(b)), fp::single_s(hi(c))); }
QILIN_INLINE V sum1(V a, V b, V c) { return make(fp::single_s(lo(c)), fp::add_s(lo(a), hi(b))); }
#else
// The sum and the half that only moves (an ordinary number is itself: fp::single_s) under one test
// of both lanes: what dot products and a matrix by a vector end in.
QILIN_RARE V QILIN_VCALL sum0_rare(V a, V b, V c) { return make(fp::add_s(lo(a), hi(b)), fp::single_s(hi(c))); }
QILIN_RARE V QILIN_VCALL sum1_rare(V a, V b, V c) { return make(fp::single_s(lo(c)), fp::add_s(lo(a), hi(b))); }
QILIN_INLINE V sum0(V a, V b, V c) {
    const V r = merge01(add_fast(a, dup_hi(b)), c);
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return sum0_rare(a, b, c);
    }
    return r;
}
QILIN_INLINE V sum1(V a, V b, V c) {
    const V r = merge01(c, add_fast(dup_lo(a), b));
    if (not_normal(r)) [[unlikely]] {
        QILIN_APART;
        if (not_standing(r)) return sum1_rare(a, b, c);
    }
    return r;
}
#endif
// ps_res, ps_rsqrte: the scalar helpers per lane (rare in hot code).
QILIN_INLINE V res(V b) { return make(fp::res_s(lo(b)), fp::res_s(hi(b))); }
QILIN_INLINE V rsqrte(V b) { return make(fp::rsqrte_s(lo(b)), fp::rsqrte_s(hi(b))); }

// A register's double into a lane, and whether that loses nothing, as fp::to_f_same and fp::to_f_bits.
#define QILIN_LANE_FETCH(name, by, set)          \
    QILIN_INLINE bool name(double d, V& q) {     \
        float f;                                 \
        const bool exact = fp::by(d, f);         \
        q = set(q, f);                           \
        return exact;                            \
    }
// Lane 0 of a vector that holds nothing yet (at the function's start; lane 1 is anything after it).
#if QILIN_PS_IMPL == 2
QILIN_LANE_FETCH(first_lo, to_f_same, [](V, float x) { return splat(x); })
#else
QILIN_LANE_FETCH(first_lo, to_f_same, set_lo)
#endif
QILIN_LANE_FETCH(same_lo, to_f_same, set_lo)
QILIN_LANE_FETCH(same_hi, to_f_same, set_hi)
QILIN_LANE_FETCH(bits_lo, to_f_bits, set_lo)
QILIN_LANE_FETCH(bits_hi, to_f_bits, set_hi)
#undef QILIN_LANE_FETCH

// Both lanes to a register's halves, as fp::to_d gives them.
QILIN_RARE void QILIN_VCALL put_nan(V q, double& ps0, double& ps1) {
    ps0 = fp::load_single(fp::fbits(lo(q)));
    ps1 = fp::load_single(fp::fbits(hi(q)));
}
QILIN_INLINE void put(V q, double& ps0, double& ps1) {
#if QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
    // (FMINP: a NaN if either is one.)
    const float least = vpmins_f32(q);
    if (least != least) [[unlikely]] return put_nan(q, ps0, ps1);
    const float64x2_t d = vcvt_f64_f32(q);
    vst1q_lane_f64(&ps0, d, 0), vst1q_lane_f64(&ps1, d, 1);
#elif QILIN_PS_IMPL == 1
    if (_mm_movemask_ps(_mm_cmpunord_ps(q, q)) & 3) [[unlikely]] return put_nan(q, ps0, ps1);
    const __m128d d = _mm_cvtps_pd(q);
    _mm_storel_pd(&ps0, d), _mm_storeh_pd(&ps1, d);
#else
    ps0 = fp::to_d(lo(q)), ps1 = fp::to_d(hi(q));
#endif
}
QILIN_INLINE void put_made(V q, double& ps0, double& ps1) {  // (as fp::to_d_made)
#if QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
    const float64x2_t d = vcvt_f64_f32(q);
    vst1q_lane_f64(&ps0, d, 0), vst1q_lane_f64(&ps1, d, 1);
#elif QILIN_PS_IMPL == 1
    const __m128d d = _mm_cvtps_pd(q);
    _mm_storel_pd(&ps0, d), _mm_storeh_pd(&ps1, d);
#else
    ps0 = fp::to_d_made(lo(q)), ps1 = fp::to_d_made(hi(q));
#endif
}

}  // inline namespace
}  // namespace ps

// A float pair in memory as a vector (ps0 at the lower address), and back.
#if QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
template <typename A>
QILIN_INLINE ps::V read_pair_stack(Mem m, A a) { return vreinterpret_f32_u8(vrev32_u8(vld1_u8(host(m, a)))); }
template <typename A>
QILIN_INLINE void write_pair_stack(Mem m, A a, ps::V q) { vst1_u8(host(m, a), vrev32_u8(vreinterpret_u8_f32(q))); }
#else
template <typename A>
QILIN_INLINE ps::V read_pair_stack(Mem m, A a) { return ps::from_pair(read64_stack(m, a)); }
template <typename A>
QILIN_INLINE void write_pair_stack(Mem m, A a, ps::V q) { write64_stack(m, a, ps::to_pair(q)); }
#endif
template <typename A>
QILIN_INLINE ps::V read_pair(Mem m, A a) {
    if (slow_pair_at(a)) [[unlikely]] return ps::from_pair(read64_slow(m.c, a));
    return read_pair_stack(m, a);
}
template <typename A>
QILIN_INLINE void write_pair(Mem m, A a, ps::V q) {
    if (slow_pair_at(a)) [[unlikely]] return write64_slow(m.c, a, ps::to_pair(q));
    write_pair_stack(m, a, q);
}

// A float pair to the write-gather pipe (a matrix's row): ps0 first.
QILIN_OUTLINE void write_pair_pipe(Cpu& c, ps::V q) {
    const uint64_t v = ps::to_pair(q);
    write32_pipe(c, static_cast<uint32_t>(v >> 32));
    write32_pipe(c, static_cast<uint32_t>(v));
}
QILIN_INLINE void next_pair_pipe(Cpu& c, uint8_t*& at, ps::V q) {
    if (at) [[likely]] {
#if QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
        vst1_u8(at, vrev32_u8(vreinterpret_u8_f32(q)));
#else
        const uint64_t s = std::byteswap(ps::to_pair(q));
        std::memcpy(at, &s, 8);
#endif
        g_pipe_at = at += 8;
    } else {
        write_pair_pipe(c, q);
    }
}

// (`flushed`: neither half can be below the smallest normal single, as nothing arithmetic made is.)
// psq_l and psq_st of a vector: psq_load_s and psq_store_s, with the float pairs as one move, and
// the integer types (where psq_load_s and psq_store_s take them inline: a GQR other than 0, and
// plain memory) converted, scaled and clamped as one vector. The rest the general way.
template <typename T>
QILIN_INLINE bool psq_load_ints_v(Mem m, uint32_t ea, float k, bool w, ps::V& q) {
    if (is_slow_n(ea, w ? sizeof(T) : 2 * sizeof(T))) [[unlikely]] return false;
    q = ps::load_ints<T>(m.base + ea, w, k);
    return true;
}
template <typename T>
QILIN_INLINE bool psq_store_ints_v(Mem m, uint32_t ea, float k, bool w, ps::V q) {
    if (is_slow_n(ea, w ? sizeof(T) : 2 * sizeof(T))) [[unlikely]] return false;
    ps::store_ints<T>(m.base + ea, q, k, w);
    return true;
}
template <int = 0>
QILIN_APART_FN void psq_load_v_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, ps::V& q);
template <bool Far = false, bool ByCall = kPsqIntsByCall, typename A>
QILIN_INLINE void psq_load_v(Mem m, A ea, unsigned i, uint32_t g, bool w, ps::V& q) {
    const unsigned type = (g >> 16) & 7;
    if (type == 0) [[likely]] {
        if (!w) q = read_pair(m, ea);
        else q = ps::make(readf32(m, ea), 1.0f);
        return;
    }
    if constexpr (ByCall && !Far) {
        psq_load_v_far(m, ea, i, g, w, q);
    } else {
        if (i != 0) {
            const float k = fp::pow2f(-fp::signed_scale((g >> 24) & 63));
            switch (type) {
            case 4: if (psq_load_ints_v<uint8_t>(m, ea, k, w, q)) return; break;
            case 5: if (psq_load_ints_v<uint16_t>(m, ea, k, w, q)) return; break;
            case 6: if (psq_load_ints_v<int8_t>(m, ea, k, w, q)) return; break;
            case 7: if (psq_load_ints_v<int16_t>(m, ea, k, w, q)) return; break;
            default: break;
            }
        }
        float a, b;
        psq_load_quantized_s(m.c, ea, i, w, a, b);
        q = ps::make(a, b);
    }
}
template <int>
QILIN_APART_FN void psq_load_v_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, ps::V& q) { psq_load_v<true>(m, ea, i, g, w, q); }
template <int = 0>
QILIN_APART_FN void psq_store_v_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, ps::V q);
template <bool Far = false, bool ByCall = kPsqIntsByCall, typename A>
QILIN_INLINE void psq_store_v(Mem m, A ea, unsigned i, uint32_t g, bool w, ps::V q, bool flushed = false) {
    const unsigned type = g & 7;
    if (type == 0) [[likely]] {
        if (!w) write_pair(m, ea, flushed ? q : ps::flush_subnormal(q));
        else if (flushed) writef32(m, ea, ps::lo(q));
        else write32(m, ea, psq_bits_s(ps::lo(q)));
        return;
    }
    if constexpr (ByCall && !Far) {
        psq_store_v_far(m, ea, i, g, w, q);
    } else {
        if (i != 0) {
            const float k = fp::pow2f(fp::signed_scale((g >> 8) & 63));
            switch (type) {
            case 4: if (psq_store_ints_v<uint8_t>(m, ea, k, w, q)) return; break;
            case 5: if (psq_store_ints_v<uint16_t>(m, ea, k, w, q)) return; break;
            case 6: if (psq_store_ints_v<int8_t>(m, ea, k, w, q)) return; break;
            case 7: if (psq_store_ints_v<int16_t>(m, ea, k, w, q)) return; break;
            default: break;
            }
        }
        psq_store_quantized_s(m.c, ea, i, w, ps::lo(q), w ? 0.0f : ps::hi(q));
    }
}
template <int>
QILIN_APART_FN void psq_store_v_far(Mem m, uint32_t ea, unsigned i, uint32_t g, bool w, ps::V q) { psq_store_v<true>(m, ea, i, g, w, q); }
template <typename A>
QILIN_INLINE void psq_load_v_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, ps::V& q) {
    if (((g >> 16) & 7) == 0) [[likely]] {
        q = w ? ps::make(readf32_stack(m, ea), 1.0f) : read_pair_stack(m, ea);
        return;
    }
    psq_load_v(m, ea, i, g, w, q);
}
template <typename A>
QILIN_INLINE void psq_store_v_stack(Mem m, A ea, unsigned i, uint32_t g, bool w, ps::V q, bool flushed = false) {
    if ((g & 7) == 0) [[likely]] {
        if (!w) return write_pair_stack(m, ea, flushed ? q : ps::flush_subnormal(q));
        return writef32_stack(m, ea, flushed ? ps::lo(q) : fp::ffrom(psq_bits_s(ps::lo(q))));
    }
    psq_store_v(m, ea, i, g, w, q, flushed);
}

// A single-mode function's double version where it isn't compiled (LiftInput::interpret_double,
// runtime/src/double_mode.cpp): the function's `count` instructions, the first at guest address
// `first`, run one by one from code[at] on the Cpu's registers until it returns or tail-calls.
// A word of 0: not one of its instructions. Its calls go through hooks->call.
void run_double(Cpu& c, const uint32_t* code, uint32_t count, uint32_t first, uint32_t at);

}  // namespace qilin::rt
