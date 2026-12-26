// JAudio's native routine (runtime/include/qilin/rt/native_jaudio.hpp) against the game's own
// instructions, run by the reference interpreter (ref.hpp): no lifted code is needed, so this builds
// in seconds. Random channels, a part of them with the values floating point is hard at (infinities,
// NaNs, subnormals, any bits); every register and every byte of the three structures must be the same.
//
//   qilin_native_audio_check <main.dol> [trials]
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <vector>

#include "decoder.hpp"
#include "dol.hpp"
#include "qilin/rt/memory.hpp"
#include "qilin/rt/native_jaudio.hpp"
#include "ref.hpp"

using namespace qilin;

namespace {

constexpr uint32_t kEntry = 0x80093294u;  // GM4E01
constexpr uint32_t kReturn = 0xFFFFFFFCu, kArea = 0x80900000u, kAreaSize = 0x400, kDsp = kArea + 0x200, kOscillators = kArea + 0x300;
constexpr uint32_t kStack = 0x81700000u, kSmall2 = 0x803D45A0u, kSmall13 = 0x803D1420u, kSmallSize = 0x10000;

// The function from its entry until it returns to kReturn.
bool interpret(ref::State& s) {
    uint32_t pc = kEntry;
    for (unsigned steps = 0; steps < 5000; ++steps) {
        uint32_t raw = 0;
        std::memcpy(&raw, s.mem + pc, 4);
        const ppc::Insn in = ppc::decode(std::byteswap(raw));
        if (in.op == ppc::Op::b) {
            if (in.lk()) s.lr = pc + 4;
            pc = in.branch_target(pc);
        } else if (in.op == ppc::Op::bc) {
            pc = ref::branch_taken(s, in.rd(), in.ra()) ? in.branch_target(pc) : pc + 4;
        } else if (in.op == ppc::Op::bclr) {
            pc = ref::branch_taken(s, in.rd(), in.ra()) ? s.lr & ~3u : pc + 4;
            if (pc == kReturn) return true;
        } else {
            if (!ref::step(s, in, pc) || s.trapped) return false;
            pc += 4;
        }
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "usage: qilin_native_audio_check <main.dol> [trials]\n"), 2;
    const auto dol = Dol::load(argv[1]);
    if (!dol) return std::fprintf(stderr, "can't read %s\n", argv[1]), 2;
    const unsigned trials = argc > 2 ? static_cast<unsigned>(std::strtoul(argv[2], nullptr, 10)) : 200000;
    rt::GuestMemory memory;
    if (!memory.reserve() || !memory.commit(0x80000000u, 24u << 20)) return std::fprintf(stderr, "no memory\n"), 2;
    uint8_t* const mem = memory.base();
    std::memcpy(mem + dol->base(), dol->image().data(), dol->image().size());

    std::mt19937 random{2026};
    const auto next = [&] { return static_cast<uint32_t>(random()); };
    const auto number = [&](bool odd) -> uint32_t {
        static constexpr uint32_t kOdd[] = {0x7FC00000u, 0xFFC00001u, 0x7F800001u, 0x7F800000u, 0xFF800000u, 1u, 0x80000000u, 0x007FFFFFu, 0x00800000u, 0x7F7FFFFFu, 0x3F800001u, 0xBF800000u};
        if (odd && next() % 12 == 0) return kOdd[next() % std::size(kOdd)];
        if (odd && next() % 40 == 0) return next();
        if (next() % 6 == 0) return std::bit_cast<uint32_t>(static_cast<float>(next() % 3) * 0.5f);
        return std::bit_cast<uint32_t>((static_cast<float>(next() % 4000) - 1000.0f) / (next() % 3 ? 2000.0f : 700.0f));
    };
    const auto word = [&](uint32_t a, uint32_t v) { v = std::byteswap(v), std::memcpy(mem + a, &v, 4); };
    const auto half = [&](uint32_t a, uint32_t v) {
        const uint16_t h = std::byteswap(static_cast<uint16_t>(v));
        std::memcpy(mem + a, &h, 2);
    };
    const rt::CpuHooks hooks{};
    std::vector<uint8_t> before(kAreaSize), native(kAreaSize), small(kSmallSize), small_native(kSmallSize);
    unsigned refused = 0;
    for (unsigned trial = 0; trial < trials; ++trial) {
        const bool odd = trial % 4 != 0;
        for (uint32_t a = 0; a < kAreaSize; a += 4) word(kArea + a, number(odd));
        half(kArea + 140, trial % 50 == 0 ? next() : 0xFFFF), half(kArea + 138, next() % 4 == 0), half(kArea + 202, next() % 4 ? next() % 128 : next());
        word(kSmall13 - 32468, next() % 5 - 1), half(kSmall13 - 32472, next() % 3 ? 0x3FFF : next());
        rt::Cpu c;
        for (uint32_t& r : c.r) r = next();
        c.r[1] = kStack, c.r[2] = kSmall2, c.r[13] = kSmall13, c.r[3] = kArea, c.r[4] = kDsp, c.r[6] = kOscillators;
        c.lr = kReturn, c.ctr = next(), c.cr = next(), c.set_xer(next() & 0xE000007Fu);
        c.mem = mem, c.hooks = &hooks;
        for (unsigned n = 0; n < 32; ++n) {
            c.ps0[n] = rt::fp::load_single(number(true));
            c.ps1[n] = next() % 5 ? rt::fp::load_single(number(true)) : std::bit_cast<double>(uint64_t{next()} << 32 | next());
        }
        ref::State s;
        std::copy_n(c.r, 32, s.gpr);
        s.cr = c.cr, s.xer = c.xer(), s.lr = c.lr, s.ctr = c.ctr, s.mem = mem;
        for (unsigned n = 0; n < 32; ++n) s.ps0[n] = std::bit_cast<uint64_t>(c.ps0[n]), s.ps1[n] = std::bit_cast<uint64_t>(c.ps1[n]);

        std::memcpy(before.data(), mem + kArea, kAreaSize);
        const uint32_t small_at = kSmall13 - 0x8000;
        std::memcpy(small.data(), mem + small_at, kSmallSize);
        const bool taken = rt::try_native_update_effector(c);
        std::memcpy(native.data(), mem + kArea, kAreaSize), std::memcpy(small_native.data(), mem + small_at, kSmallSize);
        if (!taken) {  // to be done as lifted: nothing touched
            ++refused;
            if (native != before || c.r[3] != kArea) return std::printf("FAIL trial %u: refused, but something changed\n", trial), 1;
            continue;
        }
        std::memcpy(mem + kArea, before.data(), kAreaSize);
        if (!interpret(s)) return std::printf("FAIL trial %u: the original didn't return\n", trial), 1;
        bool same = c.cr == s.cr && c.lr == s.lr && c.ctr == s.ctr && c.xer() == s.xer && std::equal(c.r, c.r + 32, s.gpr);
        for (unsigned n = 0; n < 32; ++n) {
            if (std::bit_cast<uint64_t>(c.ps0[n]) == s.ps0[n] && std::bit_cast<uint64_t>(c.ps1[n]) == s.ps1[n]) continue;
            std::printf("f%u: %a, %a natively; %a, %a in the original\n", n, c.ps0[n], c.ps1[n], std::bit_cast<double>(s.ps0[n]), std::bit_cast<double>(s.ps1[n]));
            same = false;
        }
        if (std::memcmp(native.data(), mem + kArea, kAreaSize) != 0 || std::memcmp(small_native.data(), mem + small_at, kSmallSize) != 0) std::printf("memory\n"), same = false;
        if (!same) return std::printf("FAIL trial %u: native and original differ\n", trial), 1;
    }
    std::printf("updateEffectorParam: %u runs the same as the original's, %u left to the lifted code\n", trials - refused, refused);
    return refused == trials;
}
