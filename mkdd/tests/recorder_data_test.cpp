// What the recorder keeps between draws and frames: the vertices and indices kept for all frames
// (kept_geometry.hpp), the display lists kept (list_store.hpp), and what tells that memory changed
// (same_bytes.hpp, hash_bytes.hpp). No GPU, no game.
#include "qilin/rt/report.hpp"
#include "hash_bytes.hpp"
#include "kept_geometry.hpp"
#include "list_store.hpp"
#include "qilin/rt/cpu.hpp"
#include "qilin/rt/memory_fault.hpp"
#include "same_bytes.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// (The recorder's: no list here has any shapes.)
void mkdd::gx::ListShapesDelete::operator()(ListShapes*) const {}

namespace {
namespace gx = mkdd::gx;
int g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) std::printf("FAIL %s\n", what.c_str()), ++g_failures;
}

void hashes() {
    std::mt19937 random(1);
    std::vector<uint8_t> bytes(1000);
    for (uint8_t& b : bytes) b = uint8_t(random());
    // The vector form makes the plain one's lanes.
    uint64_t vector[8] = {1, 2, 3, 4, 5, 6, 7, 8}, plain[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    mkdd::hash_detail::stripes(bytes.data() + 1, 15, vector), mkdd::hash_detail::stripes_plain(bytes.data() + 1, 15, plain);
    check(std::equal(std::begin(vector), std::end(vector), std::begin(plain)), "hash: SSE2 or NEON makes the lanes the plain form does");
    // Every bit counts, wherever it is; so does the length; so does the order of two pieces.
    unsigned missed = 0;
    for (const size_t n : {size_t{1}, size_t{63}, size_t{64}, size_t{65}, size_t{200}, size_t{1000}}) {
        const uint64_t h = mkdd::hash_bytes(bytes.data(), n);
        for (size_t bit = 0; bit < 8 * n; ++bit) {
            bytes[bit / 8] ^= uint8_t(1u << (bit % 8));
            missed += mkdd::hash_bytes(bytes.data(), n) == h;
            bytes[bit / 8] ^= uint8_t(1u << (bit % 8));
        }
    }
    check(missed == 0, "hash: a change of any one bit changes it");
    const std::vector<uint8_t> zeros(256);
    check(mkdd::hash_bytes(zeros.data(), 64) != mkdd::hash_bytes(zeros.data(), 128) && mkdd::hash_bytes(zeros.data(), 3) != mkdd::hash_bytes(zeros.data(), 4),
          "hash: zeros of another length are something else");
    std::vector<uint8_t> turned(bytes.begin() + 64, bytes.begin() + 128);
    turned.insert(turned.end(), bytes.begin(), bytes.begin() + 64);
    check(mkdd::hash_bytes(turned.data(), 128) != mkdd::hash_bytes(bytes.data(), 128), "hash: the same pieces in another order are something else");
}

void comparing() {
    std::vector<uint8_t> a(300), b;
    for (size_t i = 0; i < a.size(); ++i) a[i] = uint8_t(i * 7);
    b = a;
    unsigned wrong = 0;
    for (size_t n = 0; n <= 200; ++n) {
        wrong += !mkdd::same_bytes(a.data() + 3, b.data() + 3, n);
        for (size_t at = 0; at < n; ++at) {
            b[3 + at] ^= 0x80;
            wrong += mkdd::same_bytes(a.data() + 3, b.data() + 3, n);
            b[3 + at] ^= 0x80;
        }
        b[3 + n] ^= 1, b[2] ^= 1;  // (the bytes beside don't count)
        wrong += !mkdd::same_bytes(a.data() + 3, b.data() + 3, n);
        b[3 + n] ^= 1, b[2] ^= 1;
    }
    check(wrong == 0, "same_bytes: any one byte, every length to 200");
    std::vector<uint8_t> block(256 + 3);
    for (size_t i = 0; i < block.size(); ++i) block[i] = uint8_t(i * 37 + (i >> 3) * 101);
    const uint64_t before = mkdd::block_sum(block.data() + 3);
    wrong = 0;
    for (size_t i = 0; i < 256; ++i) {
        block[i + 3] ^= 0x80;
        const uint64_t sum = mkdd::block_sum(block.data() + 3);
        wrong += sum != mkdd::block_sum_plain(block.data() + 3) || sum == before;
        block[i + 3] ^= 0x80;
    }
    check(wrong == 0, "block_sum: the plain one's, and another for each changed byte");
}

// Places given and freed at random for 2,000 frames, two buffers brought up to date in turn, as the
// renderer's are: each always holds what every list drawn in its frame was written with.
void geometry() {
    auto kept = std::make_unique<gx::KeptGeometry>();
    using K = gx::KeptGeometry;
    struct List {
        uint32_t at, n, value;
    };
    struct Gpu {
        std::vector<uint8_t> tiny, small;
        std::vector<uint32_t> indices;
        K::Held held;
    } gpu[2];
    std::vector<List> lists;
    std::mt19937 random(2);
    uint32_t value = 0;
    unsigned wrong = 0, none = 0, overlaps = 0;
    size_t written = 0;
    for (uint64_t frame = 1; frame <= 2000; ++frame) {
        gx::Frame f;
        kept->begin_frame(f, frame);
        for (unsigned k = 0; k < 4; ++k) {
            const uint32_t n = 1 + random() % 900;
            const uint32_t at = kept->place(K::kIndices, n);
            if (at == K::kNone) {
                ++none;
                continue;
            }
            for (const List& l : lists) overlaps += at < l.at + l.n && l.at < at + n;
            const std::vector<uint32_t> words(n, ++value);
            kept->write(K::kIndices, at, words.data(), n);
            lists.push_back({at, n, value});
        }
        Gpu& g = gpu[frame % 2];
        if (g.indices.size() < f.kept_indices) g.indices.assign(f.kept_indices, 0), g.held = {};
        g.tiny.resize(f.kept_tiny * sizeof(gx::TinyVertex)), g.small.resize(f.kept_small * sizeof(gx::SmallVertex));
        written += kept->copy(f, g.held, {g.tiny.data(), g.small.data(), reinterpret_cast<uint8_t*>(g.indices.data())});
        for (const List& l : lists)
            for (uint32_t i = 0; i < l.n; ++i) wrong += g.indices[l.at + i] != l.value;
        while (lists.size() > 60) {
            const size_t i = random() % lists.size();
            kept->release(K::kIndices, lists[i].at, lists[i].n, frame);
            lists[i] = lists.back(), lists.pop_back();
        }
    }
    check(wrong == 0, "kept geometry: both buffers hold every list drawn (" + std::to_string(wrong) + " indices wrong)");
    check(overlaps == 0, "kept geometry: no place given twice");
    check(none < 100, "kept geometry: room is found again as places are freed (" + std::to_string(none) + " refused)");
    check(written < size_t{2000} * 4 * 900 * 4 * 2 * 2, "kept geometry: only what is new is copied (" + std::to_string(written >> 20) + " MB)");
}

void lists() {
    mkdd::ListStore store;
    std::vector<uint8_t> memory(1 << 16);
    std::mt19937 random(3);
    for (uint8_t& b : memory) b = uint8_t(random());
    unsigned retired = 0;
    const auto retire = [&](mkdd::StoredList* l) { ++retired, delete l; };
    mkdd::StoredList* const a = store.at(0x1000, 64, memory.data(), retire);
    check(a && a == store.at(0x1000, 64, memory.data(), retire) && a != store.at(0x1000, 32, memory.data(), retire) && retired == 0,
          "lists: one called again is the one kept; a shorter one there is another");
    memory[63] ^= 1;
    mkdd::StoredList* const b = store.at(0x1000, 64, memory.data(), retire);
    check(b && retired == 1 && std::memcmp(b->bytes.get(), memory.data(), 64) == 0, "lists: one whose last byte changed is a new one");
    unsigned passed = 0;
    for (unsigned i = 0; i < 100; ++i) {
        ++memory[0];
        const mkdd::StoredList* const l = store.at(0x2000, 64, memory.data(), retire);
        passed += l == nullptr;
        if (l) check(std::memcmp(l->bytes.get(), memory.data(), 64) == 0, "lists: the kept bytes are memory's");
    }
    check(passed > 50, "lists: one that changes at every call is left to a copy (" + std::to_string(passed) + " of 100)");
    for (uint32_t i = 0; i < 400; ++i) store.at(0x10000 + 0x10000 * i, 0x10000, memory.data(), retire);
    check(store.bytes() <= (size_t{12} << 20), "lists: 25 MB of them called once each stay within 12 MB");
    store.clear(retire);
}

// Lifted code's stores to the write-gather pipe (cpu.hpp), by the address or known to be the pipe's: into its room
// without a call, but for a display list call's byte and what doesn't fit.
void pipe() {
    static std::string sent;
    uint8_t room[16] = {};
    qilin::rt::Cpu c{};
    qilin::rt::g_pipe_write = [](qilin::rt::Cpu&, uint32_t v, unsigned n) { sent += std::to_string(v) + "/" + std::to_string(n) + " "; };
    for (const bool known : {false, true}) {
        sent.clear();
        qilin::rt::g_pipe_at = room, qilin::rt::g_pipe_end = room + 9;
        const auto put = [&](unsigned n, uint32_t v) {
            constexpr uint32_t kPipe = 0xCC008000u;
            if (n == 1) known ? qilin::rt::write8_pipe(c, v) : qilin::rt::write8(c, kPipe, v);
            if (n == 2) known ? qilin::rt::write16_pipe(c, v) : qilin::rt::write16(c, kPipe, v);
            if (n == 4) known ? qilin::rt::write32_pipe(c, v) : qilin::rt::write32(c, kPipe, v);
        };
        put(1, 0x161), put(4, 0x01020304), put(2, 0x70506), put(1, 0x40), put(2, 0x40708), put(1, 9);
        const uint8_t there[] = {0x61, 1, 2, 3, 4, 5, 6, 9};
        const std::string what = known ? "pipe, known: " : "pipe: ";
        check(qilin::rt::g_pipe_at == room + 8 && std::memcmp(room, there, sizeof there) == 0, (what + "what fits is put there").c_str());
        check(sent == "64/1 1800/2 ", (what + "only a list's call and what doesn't fit are calls: " + sent).c_str());
    }
    qilin::rt::g_pipe_write = nullptr, qilin::rt::g_pipe_at = qilin::rt::g_pipe_end = nullptr;
}

// Pages told of writes: what was stamped is the same until somebody writes there, and never after.
uint8_t* pages(size_t size) {
#if defined(_WIN32)
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    void* const p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}
#if !defined(_WIN32)
// How a program ends that jumps into the watched memory: by its handler, not by the clock.
int end_of_a_jump(const uint8_t* to) {
    const pid_t child = fork();
    if (child == 0) {
        alarm(10);
        void (*code)() = nullptr;
        std::memcpy(&code, &to, sizeof code);
        code();
        std::_Exit(0);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) != child) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif
// Which faults are stores, from the processor's word for them.
void faults() {
    using qilin::rt::FaultAccess;
    check(qilin::rt::x86_fault(0x7) == FaultAccess::write && qilin::rt::x86_fault(0x5) == FaultAccess::other && qilin::rt::x86_fault(0x15) == FaultAccess::other &&
              qilin::rt::x86_fault(0) == FaultAccess::other,
          "faults: x86-64's store, and not its load, fetch or misaligned access");
    check(qilin::rt::arm64_fault(0x9200004F) == FaultAccess::write && qilin::rt::arm64_fault(0x9200000F) == FaultAccess::other &&
              qilin::rt::arm64_fault(0x8200000F) == FaultAccess::other && qilin::rt::arm64_fault(0x92000061) == FaultAccess::other &&
              qilin::rt::arm64_fault(0x9200014F) == FaultAccess::other,
          "faults: ARM64's store, and not its load, fetch, misaligned atomic or cache maintenance");
    check(qilin::rt::arm32_fault(0x80F) == FaultAccess::write && qilin::rt::arm32_fault(0x00F) == FaultAccess::other && qilin::rt::arm32_fault(0x8000080F) == FaultAccess::other,
          "faults: 32-bit ARM's store, and not its load or fetch");
}
void watching() {
    constexpr uint32_t kSize = 4u << 20;
    uint8_t* const memory = pages(kSize);
    // As the game does it (gpu.cpp's watch_memory): the program's own handler is asked first, and must be there.
#if !defined(_WIN32)
    check(!qilin::rt::on_memory_fault(mkdd::watch_fault), "watch: without the program's handler nothing is asked about a fault");
#endif
    qilin::rt::install_crash_handler();
    check(qilin::rt::on_memory_fault(mkdd::watch_fault), "watch: the program's handler asks the watch");
    check(memory && mkdd::memory_stamp(0, 64) == 0 && !mkdd::memory_same(0, 64, 0), "watch: nothing is told before it starts");
    if (!memory || !mkdd::start_memory_watch(memory, kSize, true)) return check(false, "watch: it starts");
    const auto frames = [](unsigned n) { while (n--) mkdd::next_watch_frame(); };
    std::memset(memory, 1, kSize);
    frames(40);
    const uint64_t a = mkdd::memory_stamp(100000, 70000), b = mkdd::memory_stamp(400000, 32);
    check(a && b && mkdd::memory_same(100000, 70000, a) && mkdd::memory_stamp(100000, 70000) == a, "watch: memory left alone is the same, and asking again changes nothing");
#if !defined(_WIN32)
    check(end_of_a_jump(memory + 64) == 70 && end_of_a_jump(memory + 100000) == 70, "watch: a jump into it is a crash, not a write");
#endif
    memory[99999 - 70000] = 2, memory[1000000] = 2;
    check(mkdd::memory_same(100000, 70000, a), "watch: a write elsewhere says nothing of it");
    memory[169999] = 2;
    check(memory[169999] == 2 && !mkdd::memory_same(100000, 70000, a) && mkdd::memory_same(400000, 32, b), "watch: a write to the last byte is seen, and lands");
    check(mkdd::memory_stamp(100000, 70000) == 0, "watch: not made read-only again at once");
    frames(70);
    const uint64_t c = mkdd::memory_stamp(100000, 70000);
    check(c && c != a && !mkdd::memory_same(100000, 70000, a), "watch: an old stamp never holds again");
    mkdd::open_memory(100000, 1);
    check(!mkdd::memory_same(100000, 70000, c), "watch: opened by hand is as written to");
    check(mkdd::memory_stamp(kSize - 32, 64) == 0 && mkdd::memory_stamp(kSize, 1) == 0 && mkdd::memory_stamp(5, 0) == 0, "watch: nothing outside the memory");
    // Written to every few frames: made read-only ever more seldom.
    const uint64_t before = mkdd::watch_counts().faults;
    for (unsigned i = 0; i < 4000; ++i) {
        frames(1);
        (void)mkdd::memory_stamp(2000000, 32);
        ++memory[2000000];
    }
    check(mkdd::watch_counts().faults - before < 12, "watch: a page written to every frame costs " + std::to_string(mkdd::watch_counts().faults - before) + " faults in 4,000 frames");
    // Four threads writing, one watching: whenever a stamp holds after a copy was made, the copy is what is there.
    std::atomic<bool> stop{false};
    std::vector<std::thread> writers;
    for (unsigned t = 0; t < 4; ++t)
        writers.emplace_back([&, t] {
            std::mt19937 random(t);
            while (!stop.load(std::memory_order_relaxed)) {
                const uint32_t at = 3000000 + (random() % 64) * 4096 + t * 64;
                reinterpret_cast<std::atomic<uint32_t>*>(memory + at)->fetch_add(1, std::memory_order_seq_cst);
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        });
    unsigned held = 0, wrong = 0;
    for (unsigned i = 0; i < 20000; ++i) {
        frames(8);
        const uint32_t at = 3000000 + (i % 64) * 4096;
        const uint64_t stamp = mkdd::memory_stamp(at, 256);
        if (!stamp) continue;
        const auto sum = [&] {
            uint32_t s = 0;
            for (unsigned t = 0; t < 4; ++t) s += reinterpret_cast<std::atomic<uint32_t>*>(memory + at + t * 64)->load(std::memory_order_seq_cst);
            return s;
        };
        const uint32_t was = sum(), now = sum();
        if (mkdd::memory_same(at, 256, stamp)) ++held, wrong += was != now;
    }
    stop = true;
    for (std::thread& t : writers) t.join();
    check(held > 0 && wrong == 0, "watch: four writers, " + std::to_string(held) + " stamps held, " + std::to_string(wrong) + " of them wrongly");
}
}  // namespace

int main() {
    hashes();
    comparing();
    geometry();
    lists();
    faults();
    pipe();
    watching();  // (last: from here on the lists' addresses are its memory's)
    if (g_failures) return std::printf("%d failed\n", g_failures), 1;
    std::printf("all passed\n");
    return 0;
}
