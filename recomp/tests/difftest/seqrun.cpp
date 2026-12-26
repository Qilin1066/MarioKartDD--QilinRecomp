// qilin_seqtest: every generated program (seqgen.cpp), run lifted and on the reference
// interpreter from the same random states; registers, CR, XER, LR, CTR, GQRs, the
// reservation, traps and memory must all agree at the end. (From Billy Hatcher
// QilinRecomp, where it found Clang's vzeroupper after preserve_all: cpu.hpp's QILIN_RARE.)
//
// A program that traps is compared on its memory and the trap alone: the trap hook
// never returns, and a caller's registers that its callee can't touch are still in
// the caller's locals then (what the crash report shows of them may be stale).
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <print>
#include <random>
#include <string>
#include <vector>

#include "decoder.hpp"
#include "qilin/rt/memory.hpp"
#include "ref.hpp"
#include "seq_cases.hpp"

using namespace qilin;
using seqtest::Case;

namespace {

constexpr uint32_t kWin = 0x80100000u, kWinSize = 0x10000u;
constexpr int kTrials = 32;

struct Trapped {};

uint32_t slow_read(rt::Cpu&, uint32_t a, unsigned) {
    std::println(stderr, "seqtest: unexpected access to {:08X}", a);
    std::abort();
}
void slow_write(rt::Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if (a - (kWin + 0x40000000u) < kWinSize && size == 4 && a % 4 == 0) {  // dcbz in the uncached mirror
        const uint32_t s = std::byteswap(v);
        std::memcpy(c.mem + (a - 0x40000000u), &s, 4);
        return;
    }
    std::println(stderr, "seqtest: unexpected store to {:08X}", a);
    std::abort();
}
const Case* g_case = nullptr;
void on_call(rt::Cpu& c, uint32_t target) {  // (only a double version that isn't compiled calls this way: cpu.hpp, run_double)
    if (g_case->callee && target == g_case->start + seqtest::kCalleeOffset) return g_case->callee(c);
    if (g_case->last && target == g_case->start + seqtest::kLastOffset) return g_case->last(c);
    std::println(stderr, "seqtest: unexpected indirect call to {:08X}", target);
    std::abort();
}
void on_trap(rt::Cpu&, uint32_t, const char*) { throw Trapped{}; }
void on_replaced(rt::Cpu&, uint32_t f) {
    std::println(stderr, "seqtest: unexpected call to replaced function {:08X}", f);
    std::abort();
}
unsigned g_polls = 0;
void on_poll(rt::Cpu&) { ++g_polls; }  // (leaves the Cpu as it found it, as the runtime's must)
const rt::CpuHooks kHooks{slow_read, slow_write, on_call, on_trap, on_replaced, [](rt::Cpu&) {}, on_poll};

// The program on the reference interpreter: branches here, everything else ref::step.
// False if it runs away (a generator bug: the loops are bounded).
bool run_reference(ref::State& s, const Case& t) {
    const uint32_t callee = t.callee_count ? t.start + seqtest::kCalleeOffset : 0;
    std::vector<uint32_t> returns;
    uint32_t pc = t.start;
    for (unsigned steps = 0; steps < 100000; ++steps) {
        uint32_t word;
        if (pc - t.start < 4 * t.count) word = t.words[(pc - t.start) / 4];
        else if (callee && pc - callee < 4 * t.callee_count) word = t.callee_words[(pc - callee) / 4];
        else if (pc - (t.start + seqtest::kLastOffset) < 4 * t.last_count) word = t.last_words[(pc - (t.start + seqtest::kLastOffset)) / 4];
        else return false;
        const ppc::Insn in = ppc::decode(word);
        switch (in.op) {
        case ppc::Op::b:
            if (in.lk()) {
                s.lr = pc + 4;
                returns.push_back(pc + 4);
            }
            pc = in.branch_target(pc);
            continue;
        case ppc::Op::bc: pc = ref::branch_taken(s, in.rd(), in.ra()) ? in.branch_target(pc) : pc + 4; continue;
        case ppc::Op::bclr:
            if (!ref::branch_taken(s, in.rd(), in.ra())) {
                pc += 4;
                continue;
            }
            if (returns.empty()) return true;
            pc = returns.back();
            returns.pop_back();
            continue;
        default:
            if (!ref::step(s, in, pc)) {
                std::println(stderr, "seqtest: the reference doesn't know {}", ppc::disasm(in, pc));
                std::exit(1);
            }
            if (s.trapped) return true;
            pc += 4;
            continue;
        }
    }
    return false;
}

std::string listing(const Case& t) {
    std::string s;
    for (unsigned i = 0; i < t.count; ++i) s += std::format("      {:08X}  {}\n", t.start + 4 * i, ppc::disasm(ppc::decode(t.words[i]), t.start + 4 * i));
    const uint32_t callee = t.start + seqtest::kCalleeOffset;
    for (unsigned i = 0; i < t.callee_count; ++i)
        s += std::format("      {:08X}  {}\n", callee + 4 * i, ppc::disasm(ppc::decode(t.callee_words[i]), callee + 4 * i));
    const uint32_t last = t.start + seqtest::kLastOffset;
    for (unsigned i = 0; i < t.last_count; ++i) s += std::format("      {:08X}  {}\n", last + 4 * i, ppc::disasm(ppc::decode(t.last_words[i]), last + 4 * i));
    return s;
}

// The window's random bytes, eight a step of a SplitMix64 seeded from the trial's generator: as
// random as a draw a byte, at a fraction of the cost (a mt19937 draw for each of 64 KiB a trial
// was most of the test's run).
static_assert(kWinSize % 8 == 0);
void fill_random(std::vector<uint8_t>& bytes, uint64_t seed) {
    for (size_t i = 0; i < bytes.size(); i += 8) {
        uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        std::memcpy(&bytes[i], &z, 8);
    }
}

}  // namespace

int main() {
    rt::GuestMemory memory;
    if (!memory.reserve() || !memory.commit(kWin, kWinSize)) {
        std::println(stderr, "seqtest: cannot reserve guest memory");
        return 1;
    }
    uint8_t* const win = memory.base() + kWin;
    std::vector<uint8_t> init(kWinSize), after(kWinSize);
    std::mt19937 rng(2122026);
    auto value = [&]() -> uint32_t {
        static const uint32_t special[] = {0, 1, 2, 31, 32, 33, 63, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFFEu, 0x8000u, 0xFFFF8000u};
        return rng() % 4 == 0 ? special[rng() % std::size(special)] : static_cast<uint32_t>(rng());
    };
    auto valid_gqr = [&]() {
        static const unsigned types[] = {0, 4, 5, 6, 7};
        return (static_cast<uint32_t>(rng()) & ~0x00070007u) | types[rng() % 5] | (types[rng() % 5] << 16);
    };
    // FPR halves: ordinary doubles, edge cases and raw patterns; or (every other trial) values a
    // single holds, as single-precision code sees them, so that single mode runs.
    auto fvalue = [&]() -> uint64_t {
        static const uint64_t special[] = {0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x7FF0000000000000ull,
                                           0x7FF8000000000000ull, 0x7FF0000000000001ull, 1, 0x3810000000000000ull, 0x41E0000000000000ull};
        switch (rng() % 4) {
        case 0: return special[rng() % std::size(special)];
        case 1: return (uint64_t{static_cast<uint32_t>(rng())} << 32) | static_cast<uint32_t>(rng());
        default: {
            const double v = std::ldexp(static_cast<double>(rng()) / 4294967296.0 + 0.5, static_cast<int>(rng() % 40) - 20);
            return std::bit_cast<uint64_t>(rng() % 2 ? -v : v);
        }
        }
    };
    auto svalue = [&]() -> uint64_t {
        static const uint32_t special[] = {0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0x7FC00000u, 0x7F800001u, 1, 0x00800000u, 0x7F7FFFFFu,
                                           0xFF800000u, 0xFFC00001u, 0xFFBFFFFFu, 0x807FFFFFu, 0x80800000u, 0x00800001u, 0xFF7FFFFFu};
        uint32_t f;
        switch (rng() % 8) {
        case 0: f = special[rng() % std::size(special)]; break;
        case 1: f = static_cast<uint32_t>(rng()); break;
        case 2: f = (static_cast<uint32_t>(rng()) & 0x807FFFFFu) | ((rng() % 4) << 23); break;        // the bottom: denormals to 2^-124
        case 3: f = (static_cast<uint32_t>(rng()) & 0x807FFFFFu) | ((60 + rng() % 10) << 23); break;  // products land at the bottom
        default: f = (static_cast<uint32_t>(rng()) & 0x807FFFFFu) | ((117 + rng() % 20) << 23); break;
        }
        return rt::fp::bits(rt::fp::load_single(f));
    };

    // The quantised-heavy programs (from kPsqFrom): GQRs of the integer types (now and then the
    // float type) with a few scales each way, and FPR halves around what those scales store at
    // the types' edges: the clamping bounds and the values either side, halves and the floats
    // either side of them, -0, and (one in three) the single-precision values above.
    static const unsigned kQuantScales[] = {0, 1, 7, 8, 31, 32, 57, 63};
    auto quant_gqr = [&]() {
        static const unsigned types[] = {4, 5, 6, 7, 4, 5, 6, 7, 0};
        const auto half = [&] { return types[rng() % std::size(types)] | kQuantScales[rng() % std::size(kQuantScales)] << 8; };
        return half() | half() << 16;
    };
    auto qvalue = [&]() -> uint64_t {
        if (rng() % 3 == 0) return svalue();
        static const float edges[] = {0.0f,   -0.0f,   1.0f,     -1.0f,    0.5f,     -0.5f,    1.5f,     2.5f,     -2.5f,  127.0f,  128.0f,
                                      -128.0f, -129.0f, 255.0f,   256.0f,   254.5f,   255.5f,   -128.5f,  127.5f,   100.5f, -100.5f, 32767.0f,
                                      32768.0f, -32768.0f, -32769.0f, 65535.0f, 65536.0f, 65535.5f, 32767.5f, -32768.5f};
        float e = edges[rng() % std::size(edges)];
        if (rng() % 3 == 0) e = std::nextafter(e, rng() % 2 ? 1e30f : -1e30f);
        const int scale = static_cast<int>(kQuantScales[rng() % std::size(kQuantScales)]);
        const float v = std::ldexp(e, -(scale < 32 ? scale : scale - 64));  // stored as e (multiplied by 2^scale)
        return rt::fp::bits(rt::fp::load_single(std::bit_cast<uint32_t>(v)));
    };

    unsigned failures = 0, runs = 0, trapped_runs = 0;
    for (unsigned k = 0; k < seqtest::kCaseCount; ++k) {
        const Case& t = seqtest::kCases[k];
        const bool quant = k >= seqtest::kPsqFrom;
        for (int trial = 0; trial < kTrials; ++trial, ++runs) {
            rt::Cpu c;
            for (uint32_t& r : c.r) r = value();
            c.r[1] = kWin + 0x8000u;
            c.r[25] = 1 + rng() % 3;  // the loop count
            c.r[26] = quant ? quant_gqr() : valid_gqr();  // what mtspr writes to a GQR
            c.r[27] = kWin + 0x6000u;  // the base update forms move
            c.r[28] = rng() % 0x400;   // the index
            c.r[29] = kWin + 0x3000u, c.r[30] = kWin + 0xB000u, c.r[31] = kWin + 0xE000u;
            // Through the uncached mirror as well (one trial in four), some of the bases: the slow
            // branches, and the copies of the blocks that share a test (lift.cpp, regions).
            const bool mirror = trial % 8 >= 6;
            for (unsigned r : {27u, 29u, 30u, 31u})
                if (mirror && rng() % 3) c.r[r] += 0x40000000u;
            c.cr = static_cast<uint32_t>(rng());
            c.set_xer(static_cast<uint32_t>(rng()) & (t.constants ? 0x3FFFFFFFu : 0xFFFFFFFFu));  // (SO and OV clear where the lift knows them so)
            c.r[2] = seqtest::kSmallData2, c.r[13] = seqtest::kSmallData13;
            c.lr = value();
            c.ctr = value();
            for (uint32_t& g : c.gqr) g = quant ? quant_gqr() : valid_gqr();  // (an invalid type traps from inside a helper: not compared here)
            const bool singles = trial % 2 == 1;
            uint64_t f0[32], f1[32];
            for (unsigned n = 0; n < 32; ++n) {
                f0[n] = singles ? (quant ? qvalue() : svalue()) : fvalue();
                f1[n] = singles ? (quant ? qvalue() : svalue()) : fvalue();
                c.ps0[n] = std::bit_cast<double>(f0[n]);
                c.ps1[n] = std::bit_cast<double>(f1[n]);
            }
            c.reserve = rng() % 2;
            c.reserved = kWin + (rng() % 0x400) * 4;
            const uint64_t seed = uint64_t{rng()} << 32;  // (two statements: the same draws, in order, with every compiler)
            fill_random(init, seed | rng());

            ref::State s;
            std::memcpy(s.gpr, c.r, sizeof s.gpr);
            s.cr = c.cr;
            s.xer = c.xer();
            s.lr = c.lr;
            s.ctr = c.ctr;
            std::memcpy(s.gqr, c.gqr, sizeof s.gqr);
            std::memcpy(s.ps0, f0, sizeof f0);
            std::memcpy(s.ps1, f1, sizeof f1);
            s.reserve = c.reserve;
            s.reserve_addr = c.reserved;
            s.mem = memory.base();
            s.mirror = mirror;
            s.lo = kWin, s.hi = kWin + kWinSize;  // (anything else is a generator bug: `fault`)

            // Lifted (with the safe points taken every other trial).
            std::memcpy(win, init.data(), kWinSize);
            c.mem = memory.base();
            c.hooks = &kHooks;
            rt::g_poll_due.store(trial % 4 >= 2, std::memory_order_relaxed);
            g_case = &t;
            bool trapped = false;
            try {
                t.fn(c);
            } catch (const Trapped&) {
                trapped = true;
            }
            rt::g_poll_due.store(false, std::memory_order_relaxed);
            std::memcpy(after.data(), win, kWinSize);

            // Reference.
            std::memcpy(win, init.data(), kWinSize);
            std::vector<std::string> diffs;
            if (!run_reference(s, t)) diffs.push_back("the reference ran away");
            if (s.fault) diffs.push_back(std::format("the reference reached {:08X}, outside the window", s.fault_at));

            if (trapped != s.trapped) diffs.push_back(std::format("trap {} vs {}", trapped, s.trapped));
            if (!trapped && !s.trapped) {
                const auto live = [&t](unsigned bit) { return (t.read_g >> bit & 1) != 0; };
                for (unsigned r = 0; r < 32; ++r)
                    if (live(r) && c.r[r] != s.gpr[r]) diffs.push_back(std::format("r{} {:08X} vs {:08X}", r, c.r[r], s.gpr[r]));
                uint32_t fields = 0;  // CR's
                for (unsigned n = 0; n < 8; ++n) fields |= live(32 + n) ? 0xF0000000u >> (4 * n) : 0u;
                if ((c.cr ^ s.cr) & fields) diffs.push_back(std::format("cr {:08X} vs {:08X}", c.cr, s.cr));
                const uint32_t xer = 0x7Fu | (live(42) ? 1u << 31 : 0u) | (live(43) ? 1u << 30 : 0u) | (live(44) ? 1u << 29 : 0u);
                if ((c.xer() ^ s.xer) & xer) diffs.push_back(std::format("xer {:08X} vs {:08X}", c.xer(), s.xer & 0xE000007Fu));
                if (live(40) && c.lr != s.lr) diffs.push_back(std::format("lr {:08X} vs {:08X}", c.lr, s.lr));
                if (live(41) && c.ctr != s.ctr) diffs.push_back(std::format("ctr {:08X} vs {:08X}", c.ctr, s.ctr));
                for (unsigned n = 0; n < 32; ++n) {
                    const uint64_t x0 = std::bit_cast<uint64_t>(c.ps0[n]), x1 = std::bit_cast<uint64_t>(c.ps1[n]);
                    if ((t.read_f >> n & 1) && x0 != s.ps0[n]) diffs.push_back(std::format("f{}.ps0 {:016X} vs {:016X}", n, x0, s.ps0[n]));
                    if ((t.read_f >> (32 + n) & 1) && x1 != s.ps1[n]) diffs.push_back(std::format("f{}.ps1 {:016X} vs {:016X}", n, x1, s.ps1[n]));
                }
                for (unsigned g = 0; g < 8; ++g)
                    if (c.gqr[g] != s.gqr[g]) diffs.push_back(std::format("gqr{} differs", g));
                if (static_cast<bool>(c.reserve) != s.reserve || (s.reserve && c.reserved != s.reserve_addr)) diffs.push_back("reservation differs");
            } else {
                ++trapped_runs;
            }
            if (std::memcmp(after.data(), win, kWinSize) != 0) {
                size_t i = 0;
                while (after[i] == win[i]) ++i;
                diffs.push_back(std::format("memory at {:08X}: {:02X} vs {:02X}", kWin + i, after[i], win[i]));
            }
            if (!diffs.empty()) {
                if (++failures <= 10) {
                    std::println(stderr, "FAIL case {} trial {} ({}):\n{}", k, trial, singles ? "singles" : "doubles", listing(t));
                    for (const std::string& d : diffs) std::println(stderr, "    {} (lifted vs reference)", d);
                }
                break;  // one report per case
            }
        }
    }
    std::println("seqtest: {} programs, {} runs ({} trapped), {} safe points taken, {} failing programs", seqtest::kCaseCount, runs,
                 trapped_runs, g_polls, failures);
    return failures ? 1 : 0;
}
