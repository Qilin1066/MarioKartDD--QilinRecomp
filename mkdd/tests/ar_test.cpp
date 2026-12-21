// The audio RAM replacements (ar.cpp) over synthetic guest memory: the
// allocator, transfers both ways and when their callback comes; and what the
// expansion interface says of its ports (exi.cpp).
#include <cstring>

#include "builds.hpp"
#include "boot.hpp"
#include "card.hpp"
#include "device_harness.hpp"

namespace rt = qilin::rt;
using namespace harness;

namespace {
bool card[2] = {};
}
namespace mkdd {
uint8_t* aram_base();  // ar.cpp's own block in this build
bool card_present(uint32_t slot) { return slot < 2 && card[slot]; }
}

int main() {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    rt::init({{}, {}});
    auto cpu = rt::new_cpu();
    constexpr uint32_t lengths = 0x80100000, from = 0x80200000, to = 0x80300000, id = 0x80100100, cb = 0x80200040;
    constexpr uint32_t uncached = 0x40000000u;
    const auto call_in = [&](std::span<const rt::Provided> table, const char* name, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        cpu.r[3] = a, cpu.r[4] = b, cpu.r[5] = c, cpu.r[6] = d;
        for (const auto& r : table)
            if (std::strcmp(name, r.name) == 0) { r.fn(cpu); return cpu.r[3]; }
        std::fprintf(stderr, "unknown replacement: %s\n", name);
        ++failures;
        return 0xDEADBEEFu;
    };
    const auto ar = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
        return call_in(mkdd::ar_replacements(), name, a, b, c, d);
    };
    const auto exi = [&](uint32_t channel, uint32_t device, uint32_t alias = 0) {
        return call_in(mkdd::exi_replacements(), "EXIGetID", channel, device, id | alias, 0);
    };
    const auto us = [](uint64_t n) { return n * mkdd::kTimerHz / 1000000; };

    check(ar("ARInit", lengths | uncached, 3) == 0x4000 && ar("ARInit", lengths, 3) == 0x4000, "ARInit gives the first free address, each time");
    check(ar("ARGetSize") == 0x01000000, "16 MB of ARAM");
    check(ar("ARAlloc", 0x1000) == 0x4000 && ar("ARAlloc", 0x2000) == 0x5000 && rt::peek32(lengths) == 0x1000 &&
          rt::peek32(lengths + 4) == 0x2000, "blocks are stacked, their lengths noted in the caller's uncached array");
    check(ar("ARRegisterDMACallback", cb) == 0 && ar("ARRegisterDMACallback", cb) == cb, "registering returns the callback before");

    for (uint32_t i = 0; i < 0x2000; ++i) rt::poke8(from + i, static_cast<uint8_t>(i * 7 + (i >> 8)));
    ar("ARStartDMA", 0, from, 0x4000, 0x2000);
    check(std::memcmp(mkdd::aram_base() + 0x4000, rt::guest_ptr(from), 0x2000) == 0, "main memory to ARAM");
    advance(cpu, us(100));
    check(callbacks.empty(), "8 KiB isn't done after 100 microseconds");
    advance(cpu, us(40));
    check(callbacks.size() == 1 && callbacks[0].fn == cb, "it is after 130 (63 MB a second), and the callback says so once");
    ar("ARStartDMA", 1, to, 0x4000, 0x2000);
    check(std::memcmp(rt::guest_ptr(to), rt::guest_ptr(from), 0x2000) == 0, "ARAM to main memory");
    advance(cpu, us(200));
    check(callbacks.size() == 2, "each transfer ends with one callback");

    // The registers hold addresses and the length in 32-byte units.
    std::memset(mkdd::aram_base() + 0x5000, 0, 0x100);
    std::memset(rt::guest_ptr(from), 0x5A, 0x100);
    ar("ARStartDMA", 0, from + 0x11, 0x5007, 0x47);
    const uint8_t* a = mkdd::aram_base() + 0x5000;
    check(a[0] == 0x5A && a[0x3F] == 0x5A && a[0x40] == 0, "odd addresses and lengths are rounded down to 32 bytes");
    advance(cpu, us(10));
    check(callbacks.size() == 3, "a short transfer is a short wait");
    ar("ARRegisterDMACallback", 0);
    ar("ARStartDMA", 0, from, 0x4000, 0x20);
    advance(cpu, us(10));
    check(callbacks.size() == 3, "without a callback a transfer just ends");
    ar("ARStartDMA", 0, from, 0x4000, 0x20);  // (a second one starting shows the first had ended)
    advance(cpu, us(10));

    ar("ARRegisterDMACallback", cb);
    constexpr uint32_t aram_end = 0x01000000u;
    std::memset(rt::guest_ptr(from), 0x12, 32);
    std::memset(rt::guest_ptr(from + 32), 0x34, 32);
    ar("ARStartDMA", 0, from, aram_end - 32, 0x04000047);
    check(std::memcmp(mkdd::aram_base() + aram_end - 32, rt::guest_ptr(from), 32) == 0 &&
              std::memcmp(mkdd::aram_base(), rt::guest_ptr(from + 32), 32) == 0,
          "the count register drops reserved bits and a transfer wraps across the end of ARAM");
    advance(cpu, us(10));
    ar("ARStartDMA", 1, to, aram_end - 32, 64);
    advance(cpu, us(10));
    check(std::memcmp(rt::guest_ptr(to), rt::guest_ptr(from), 64) == 0 && callbacks.size() == 5,
          "the reverse transfer reads both halves and completes once");

    callbacks.clear();
    ar("ARStartDMA", 0, from, 0x4000, 32);
    const auto masked_deadline = now + 20;  // 246 CPU cycles truncated to 20 timer ticks
    check(next_deadline() == masked_deadline && last_noted_deadline == masked_deadline, "ARAM publishes its hardware completion deadline");
    now = masked_deadline;
    for (const auto& source : sources) source.first();
    check(callbacks.empty() && pending.size() == 1 && next_deadline() == UINT64_MAX,
          "the first DMA finishes while its completion interrupt stays masked");
    std::memset(rt::guest_ptr(to), 0xFF, 32);
    ar("ARStartDMA", 1, to, 0x4000, 32);
    now += us(10);
    for (const auto& source : sources) source.first();
    check(callbacks.empty() && pending.size() == 1 && std::memcmp(rt::guest_ptr(to), rt::guest_ptr(from), 32) == 0,
          "a second DMA can finish while interrupts are masked, leaving one completion pending");
    deliver(cpu);
    check(callbacks.size() == 1 && callbacks[0].fn == cb, "unmasking delivers one ARAM completion");
    ar("ARStartDMA", 0, from, 0x4000, 32);
    now += us(10);
    ar("ARStartDMA", 1, to, 0x4000, 32);
    deliver(cpu);
    check(callbacks.size() == 2 && next_deadline() > now,
          "starting after an elapsed but unpolled deadline completes the old DMA without clearing the new one");
    advance(cpu, us(10));
    check(callbacks.size() == 3, "the new DMA gets its own interrupt when it later finishes");

    check(exi(0, 2) == 1 && rt::peek32(id) == 0, "serial port 1 answers as a bare connector: no Broadband Adapter");
    check(exi(0, 0) == 0 && exi(1, 0) == 0, "an empty card slot has no ID");
    card[0] = true;
    check(exi(0, 0) == 1 && rt::peek32(id) == 16 && exi(1, 0) == 0, "a slot with a card gives the card's size");
    check(exi(0, 2, uncached) == 1 && rt::peek32(id) == 0 && exi(0, 0, uncached) == 1 && rt::peek32(id) == 16,
          "EXI writes connector and memory-card IDs through the uncached MEM1 mirror");
    return failures ? 1 : 0;
}
