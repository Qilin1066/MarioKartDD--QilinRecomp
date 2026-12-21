// The audio RAM library's replacements (dolphin/ar): the 16 MB of ARAM behind
// the DSP, which the game uses as a second store for files (JKRAram, lifted)
// and for its sound data.
//
// ARQ, the queue of transfers above this, is plain code and stays lifted. It
// starts one transfer at a time with ARStartDMA and is told of each one's end
// through the callback it registers; the console raises the ARAM interrupt
// for that and the library's handler calls the callback, so here the
// callback runs when the interrupt is dispatched. The transfer itself
// finishes at its deadline even while the interrupt is masked.
//
// A transfer copies between main memory and ARAM at 32 bytes in 246 cycles
// of the 486 MHz processor, about 63 MB a second: the rate Dolphin's authors
// measured on a console. The copy itself is made when the transfer starts,
// since nothing may touch either end before it is reported done.
#include <algorithm>

#include "audio.hpp"
#include "boot.hpp"
#include "build.hpp"
#include "later.hpp"
#include "os.hpp"

#ifdef MKDD_DEVICES_STANDALONE
// Without the audio layer (this file's test; every build until that layer is
// merged): a block of this file's own, under the names it will have there.
namespace mkdd {
uint8_t* aram_base() {
    static uint8_t* block = new uint8_t[kAramSize]();
    return block;
}
}  // namespace mkdd
#endif

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kUserBase = 0x4000;  // the first 16 KiB are the audio library's own
constexpr uint32_t kMainSize = 24u << 20;
constexpr uint64_t kDmaIdle = UINT64_MAX;

uint32_t g_callback = 0;
uint64_t g_dma_end = kDmaIdle;
bool g_dma_timer = false, g_dma_interrupt = false;
bool g_initialised = false;
uint32_t g_stack_pointer = kUserBase, g_free_blocks = 0, g_block_lengths = 0;

// (lengths[], count) -> the first address the game may use. `lengths` is the
// caller's array, where ARAlloc notes each block's size.
void ARInit(Cpu& c) {
    if (!g_initialised) {
        g_initialised = true;
        g_callback = 0;
        g_block_lengths = c.r[3];
        g_free_blocks = c.r[4];
    }
    c.r[3] = kUserBase;
}
void ARAlloc(Cpu& c) {  // (length) -> the block's address in ARAM
    const uint32_t length = c.r[3], at = g_stack_pointer;
    if (!g_initialised || g_free_blocks == 0)
        rt::fatal(&c, "ARAlloc(%u) with no block left to note it in (ARInit gave %s)", length, g_initialised ? "fewer" : "none: not called");
    if (uint64_t{at} + length > kAramSize) rt::fatal(&c, "ARAlloc(%u) at %08X: past the end of ARAM", length, at);
    g_stack_pointer += length;
    rt::write32(c, g_block_lengths, length);
    g_block_lengths += 4;
    --g_free_blocks;
    c.r[3] = at;
}
void ARGetSize(Cpu& c) { c.r[3] = kAramSize; }
void ARRegisterDMACallback(Cpu& c) {  // (callback) -> the one before
    const uint32_t was = g_callback;
    g_callback = c.r[3];
    c.r[3] = was;
}

void complete_dma(uint64_t now) {
    if (g_dma_end == kDmaIdle || now < g_dma_end) return;
    g_dma_end = kDmaIdle;
    // The hardware records completion in one interrupt bit.
    if (g_dma_interrupt) return;
    g_dma_interrupt = true;
    post_interrupt([](Cpu& cc) {
        g_dma_interrupt = false;
        if (g_callback) guest_callback(cc, g_callback, 0, 0);
    });
}

// (direction, main memory address, ARAM address, length): 0 to ARAM, 1 from
// it. The hardware's transfer registers keep the same 26 aligned bits.
void ARStartDMA(Cpu& c) {
    const uint32_t to_main = c.r[3], main = c.r[4] & kAramDmaMask, aram = c.r[5] & kAramDmaMask, length = c.r[6] & kAramDmaMask;
    if (to_main > 1) rt::fatal(&c, "ARStartDMA: direction %u", to_main);
    const uint64_t now = std::min(time_base(), kDmaIdle - 1);
    complete_dma(now);
    if (g_dma_end != kDmaIdle) rt::fatal(&c, "ARStartDMA(%u, %08X, %08X, %u) while a transfer is in flight", to_main, c.r[4], c.r[5], c.r[6]);
    if (uint64_t{main} + length > kMainSize || aram > kAramSize || (length && aram == kAramSize))
        rt::fatal(&c, "ARStartDMA(%u, %08X, %08X, %u): outside main memory or ARAM", to_main, c.r[4], c.r[5], c.r[6]);
    if (length) copy_aram_dma({rt::guest_ptr(0x80000000u | main), length}, aram, to_main != 0);
    g_dma_end = now + std::min(aram_dma_ticks(length, kTimerHz), kDmaIdle - 1 - now);
    if (!g_dma_timer) {
        g_dma_timer = true;
        add_timer_source([] { if (g_dma_end != kDmaIdle) complete_dma(time_base()); }, [] { return g_dma_end; });
    }
    note_deadline(g_dma_end);
    if (devices_log()) {
        static uint64_t count = 0, bytes = 0;
        ++count, bytes += length;
        if ((count & (count - 1)) == 0 || count % 1024 == 0)  // 1, 2, 4 ... then every 1024th
            rt::log("ar: transfer %llu (%s ARAM %08X, main %08X, %u bytes); %llu KiB so far", static_cast<unsigned long long>(count),
                    to_main ? "from" : "to", aram, main, length, static_cast<unsigned long long>(bytes >> 10));
    }
}

const build::Native kReplacements[] = {
    {"ARRegisterDMACallback", ARRegisterDMACallback},
    {"ARStartDMA", ARStartDMA},
    {"ARAlloc", ARAlloc},
    {"ARInit", ARInit},
    {"ARGetSize", ARGetSize},
};

}  // namespace

std::span<const rt::Provided> ar_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

}  // namespace mkdd
