// run_double (lifted.hpp): a function's double version, from its own instructions.
//
// The lifter's single mode keeps FPRs as floats and leaves for the double version where a register
// holds a double that is no single. Compiled, those versions were a sixth of the lifted code and a
// third of its compile time, for code no profile of a race has caught running. Those of the
// functions a race does run are still compiled (qilin lift, hot_functions.hpp); the others run here,
// one instruction after the other, straight on the Cpu's registers.
//
// Each instruction does what the lifter emits for it in double mode (lift.cpp, Emitter::insn), with
// the same functions of cpu.hpp: difftest holds every form of it to the reference, and seqtest half
// of the programs' double versions.
#include <bit>
#include <cstdint>

#include "qilin/rt/cpu.hpp"
#include "qilin/rt/lifted.hpp"

namespace qilin::rt {

namespace {

constexpr uint32_t mask(unsigned mb, unsigned me) {  // MASK(mb, me): bits mb to me, wrapping where mb > me
    const uint32_t from = 0xFFFFFFFFu >> mb, to = 0xFFFFFFFFu << (31 - me);
    return mb <= me ? from & to : from | to;
}
uint32_t sign8(uint32_t v) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v))); }
uint32_t sign16(uint32_t v) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v))); }

uint32_t cr_field(const Cpu& c, unsigned n) { return c.cr >> (28 - 4 * n) & 15u; }
void set_cr(Cpu& c, unsigned n, uint32_t v) {
    const unsigned shift = 28 - 4 * n;
    c.cr = (c.cr & ~(15u << shift)) | v << shift;
}
uint32_t cr_bit(const Cpu& c, unsigned n) { return c.cr >> (31 - n) & 1u; }

// An instruction's fields.
struct Word {
    uint32_t w;
    unsigned d() const { return w >> 21 & 31; }  // also S, TO, BO, crbD
    unsigned a() const { return w >> 16 & 31; }  // also BI, crbA
    unsigned b() const { return w >> 11 & 31; }  // also SH, crbB
    unsigned c() const { return w >> 6 & 31; }   // also MB
    unsigned me() const { return w >> 1 & 31; }
    unsigned crfd() const { return w >> 23 & 7; }
    uint32_t simm() const { return sign16(w); }
    uint32_t uimm() const { return w & 0xFFFFu; }
    bool rc() const { return w & 1; }  // also LK
};

// Decrements CTR if BO says so; true if the branch is taken.
bool taken(Cpu& c, Word i) {
    const unsigned bo = i.d();
    bool go = true;
    if (!(bo & 4)) go = (--c.ctr == 0) == ((bo & 2) != 0);
    if (!(bo & 16)) go = go && cr_bit(c, i.a()) == (bo >> 3 & 1);
    return go;
}

[[noreturn]] void trap(Cpu& c, uint32_t pc, const char* why) {
    c.hooks->trap(c, pc, why);
    for (;;) {}  // (the hook never returns)
}

double single_of(double v, bool negate) { return negate ? fp::neg_unless_nan(fp::single(v)) : fp::single(v); }

// Primary opcode 4: the paired singles' arithmetic, and their loads and stores with an index.
void paired(Cpu& c, Mem m, uint32_t pc, Word i) {
    const unsigned d = i.d();
    const double a0 = c.ps0[i.a()], a1 = c.ps1[i.a()], b0 = c.ps0[i.b()], b1 = c.ps1[i.b()], c0 = c.ps0[i.c()], c1 = c.ps1[i.c()];
    const auto set = [&](double x, double y) { c.ps0[d] = x, c.ps1[d] = y; };
    const auto madd = [&](double x, double y, bool subtract, bool negate) {
        const double r0 = single_of(fp::madd_single(a0, x, b0, subtract), negate), r1 = single_of(fp::madd_single(a1, y, b1, subtract), negate);
        set(r0, r1);
    };
    switch (i.w >> 1 & 31) {
    case 6: case 7: {  // psq_lx, psq_stx (and with update: bit 25)
        const bool store = i.w & 2, update = i.w & 0x40, w = i.w & 0x400;
        const unsigned g = i.w >> 7 & 7;
        const uint32_t ea = (update || i.a() ? c.r[i.a()] : 0u) + c.r[i.b()];
        if (store) psq_store(m, ea, g, c.gqr[g], w, c.ps0[d], c.ps1[d]);
        else psq_load(m, ea, g, c.gqr[g], w, c.ps0[d], c.ps1[d]);
        if (update) c.r[i.a()] = ea;
        return;
    }
    case 10: set(fp::single(fp::add(a0, b1)), fp::single(c1)); return;  // ps_sum0
    case 11: set(fp::single(c0), fp::single(fp::add(a0, b1))); return;  // ps_sum1
    case 12: set(fp::single(fp::mul(a0, fp::round25(c0))), fp::single(fp::mul(a1, fp::round25(c0)))); return;  // ps_muls0
    case 13: set(fp::single(fp::mul(a0, fp::round25(c1))), fp::single(fp::mul(a1, fp::round25(c1)))); return;  // ps_muls1
    case 14: madd(c0, c0, false, false); return;  // ps_madds0
    case 15: madd(c1, c1, false, false); return;  // ps_madds1
    case 18: set(fp::single(fp::div(a0, b0)), fp::single(fp::div(a1, b1))); return;
    case 20: set(fp::single(fp::sub(a0, b0)), fp::single(fp::sub(a1, b1))); return;
    case 21: set(fp::single(fp::add(a0, b0)), fp::single(fp::add(a1, b1))); return;
    case 23: set(a0 >= -0.0 ? c0 : b0, a1 >= -0.0 ? c1 : b1); return;  // ps_sel
    case 24: set(fp::estimate_reciprocal(b0), fp::estimate_reciprocal(b1)); return;
    case 25: set(fp::single(fp::mul(a0, fp::round25(c0))), fp::single(fp::mul(a1, fp::round25(c1)))); return;
    case 26: set(fp::single(fp::estimate_rsqrt(b0)), fp::single(fp::estimate_rsqrt(b1))); return;
    case 28: madd(c0, c1, true, false); return;
    case 29: madd(c0, c1, false, false); return;
    case 30: madd(c0, c1, true, true); return;
    case 31: madd(c0, c1, false, true); return;
    default: break;
    }
    switch (i.w >> 1 & 1023) {
    case 0: case 32: set_cr(c, i.crfd(), fp::compare(a0, b0)); return;   // ps_cmpu0, ps_cmpo0
    case 64: case 96: set_cr(c, i.crfd(), fp::compare(a1, b1)); return;  // ps_cmpu1, ps_cmpo1
    case 40: set(fp::from_bits(fp::bits(b0) ^ fp::kSign), fp::from_bits(fp::bits(b1) ^ fp::kSign)); return;
    case 72: set(b0, b1); return;
    case 136: set(fp::from_bits(fp::bits(b0) | fp::kSign), fp::from_bits(fp::bits(b1) | fp::kSign)); return;
    case 264: set(fp::from_bits(fp::bits(b0) & ~fp::kSign), fp::from_bits(fp::bits(b1) & ~fp::kSign)); return;
    case 528: set(a0, b0); return;  // ps_merge00, 01, 10, 11
    case 560: set(a0, b1); return;
    case 592: set(a1, b0); return;
    case 624: set(a1, b1); return;
    default: trap(c, pc, "an instruction the double version doesn't know");
    }
}

// Primary opcode 59: single precision, into both halves.
void singles(Cpu& c, uint32_t pc, Word i) {
    const double a = c.ps0[i.a()], b = c.ps0[i.b()], f = c.ps0[i.c()];
    double v;
    switch (i.w >> 1 & 31) {
    case 18: v = fp::single(fp::div(a, b)); break;
    case 20: v = fp::single(fp::sub(a, b)); break;
    case 21: v = fp::single(fp::add(a, b)); break;
    case 24: v = fp::estimate_reciprocal(b); break;
    case 25: v = fp::single(fp::mul(a, fp::round25(f))); break;
    case 28: v = single_of(fp::madd_single(a, f, b, true), false); break;
    case 29: v = single_of(fp::madd_single(a, f, b, false), false); break;
    case 30: v = single_of(fp::madd_single(a, f, b, true), true); break;
    case 31: v = single_of(fp::madd_single(a, f, b, false), true); break;
    default: trap(c, pc, "an instruction the double version doesn't know");
    }
    c.ps0[i.d()] = c.ps1[i.d()] = v;
}

// Primary opcode 63: double precision, into ps0 (frsp: both halves).
void doubles(Cpu& c, uint32_t pc, Word i) {
    const double a = c.ps0[i.a()], b = c.ps0[i.b()], f = c.ps0[i.c()];
    double& d = c.ps0[i.d()];
    switch (i.w >> 1 & 31) {
    case 18: d = fp::flush(fp::div(a, b)); return;
    case 20: d = fp::flush(fp::sub(a, b)); return;
    case 21: d = fp::flush(fp::add(a, b)); return;
    case 23: d = a >= -0.0 ? f : b; return;
    case 25: d = fp::flush(fp::mul(a, f)); return;
    case 26: d = fp::estimate_rsqrt(b); return;
    case 28: d = fp::flush(fp::madd(a, f, b, true)); return;
    case 29: d = fp::flush(fp::madd(a, f, b, false)); return;
    case 30: d = fp::neg_unless_nan(fp::flush(fp::madd(a, f, b, true))); return;
    case 31: d = fp::neg_unless_nan(fp::flush(fp::madd(a, f, b, false))); return;
    default: break;
    }
    switch (i.w >> 1 & 1023) {
    case 0: case 32: set_cr(c, i.crfd(), fp::compare(a, b)); return;
    case 12: d = c.ps1[i.d()] = fp::single(b); return;
    case 14: d = fp::to_int(b, false); return;
    case 15: d = fp::to_int(b, true); return;
    case 40: d = fp::from_bits(fp::bits(b) ^ fp::kSign); return;
    case 72: d = b; return;
    case 136: d = fp::from_bits(fp::bits(b) | fp::kSign); return;
    case 264: d = fp::from_bits(fp::bits(b) & ~fp::kSign); return;
    default: trap(c, pc, "an instruction the double version doesn't know");
    }
}

// TO's conditions of tw and twi.
bool traps(unsigned to, uint32_t x, uint32_t y) {
    const int32_t sx = static_cast<int32_t>(x), sy = static_cast<int32_t>(y);
    return ((to & 16) && sx < sy) || ((to & 8) && sx > sy) || ((to & 4) && x == y) || ((to & 2) && x < y) || ((to & 1) && x > y);
}

// Primary opcode 31: integer arithmetic and logic on registers, indexed loads and stores, special registers.
void registers(Cpu& c, Mem m, uint32_t pc, Word i) {
    const unsigned d = i.d(), a = i.a();
    uint32_t* const r = c.r;
    const uint32_t s = r[d], x = r[a], y = r[i.b()], ea = (a ? x : 0u) + y;
    const uint32_t so = c.xer_so;
    uint32_t& ca = c.xer_ca;
    const auto result = [&](unsigned to, uint32_t v) {
        r[to] = v;
        if (i.rc()) set_cr(c, 0, record(v, so));
    };
    const auto load = [&](uint32_t v) { r[d] = v; };
    const auto update = [&](uint32_t v) { r[d] = v, r[a] = x + y; };
    switch (i.w >> 1 & 1023) {
    case 0: set_cr(c, i.crfd(), compare_signed(static_cast<int32_t>(x), static_cast<int32_t>(y), so)); return;
    case 32: set_cr(c, i.crfd(), compare_unsigned(x, y, so)); return;
    case 4:
        if (traps(d, x, y)) trap(c, pc, d == 31 ? "unconditional trap" : "conditional trap");
        return;
    // Arithmetic (rD).
    case 8: result(d, add_carry(~x, y, 1u, ca)); return;                // subfc
    case 10: result(d, add_carry(x, y, 0u, ca)); return;                // addc
    case 11: result(d, mulhwu(x, y)); return;
    case 40: result(d, y - x); return;                                  // subf
    case 75: result(d, mulhw(x, y)); return;
    case 104: result(d, 0u - x); return;                                // neg
    case 136: result(d, add_carry(~x, y, ca, ca)); return;              // subfe
    case 138: result(d, add_carry(x, y, ca, ca)); return;               // adde
    case 200: result(d, add_carry(~x, 0u, ca, ca)); return;             // subfze
    case 202: result(d, add_carry(x, 0u, ca, ca)); return;              // addze
    case 232: result(d, add_carry(~x, 0xFFFFFFFFu, ca, ca)); return;    // subfme
    case 234: result(d, add_carry(x, 0xFFFFFFFFu, ca, ca)); return;     // addme
    case 235: result(d, x * y); return;                                 // mullw
    case 266: result(d, x + y); return;                                 // add
    case 459: result(d, divwu(x, y)); return;
    case 491: result(d, divw(x, y)); return;
    // Logic and shifts (rA).
    case 24: result(a, slw(s, y)); return;
    case 26: result(a, static_cast<uint32_t>(std::countl_zero(s))); return;
    case 28: result(a, s & y); return;
    case 60: result(a, s & ~y); return;
    case 124: result(a, ~(s | y)); return;
    case 284: result(a, ~(s ^ y)); return;
    case 316: result(a, s ^ y); return;
    case 412: result(a, s | ~y); return;
    case 444: result(a, s | y); return;
    case 476: result(a, ~(s & y)); return;
    case 536: result(a, srw(s, y)); return;
    case 792: result(a, sraw(s, y, ca)); return;
    case 824: result(a, sraw(s, i.b(), ca)); return;
    case 922: result(a, sign16(s)); return;
    case 954: result(a, sign8(s)); return;
    // Loads.
    case 20: load(read32(m, ea)), c.reserve = 1, c.reserved = ea; return;  // lwarx
    case 23: load(read32(m, ea)); return;
    case 55: update(read32(m, x + y)); return;
    case 87: load(read8(m, ea)); return;
    case 119: update(read8(m, x + y)); return;
    case 279: load(read16(m, ea)); return;
    case 311: update(read16(m, x + y)); return;
    case 343: load(sign16(read16(m, ea))); return;
    case 375: update(sign16(read16(m, x + y))); return;
    case 534: load(std::byteswap(read32(m, ea))); return;
    case 790: load(std::byteswap(static_cast<uint16_t>(read16(m, ea)))); return;
    // Stores.
    case 150:  // stwcx.
        if (c.reserve && c.reserved == ea) write32(m, ea, s), set_cr(c, 0, 2u | so);
        else set_cr(c, 0, so);
        c.reserve = 0;
        return;
    case 151: write32(m, ea, s); return;
    case 183: write32(m, x + y, s), r[a] = x + y; return;
    case 215: write8(m, ea, s); return;
    case 247: write8(m, x + y, s), r[a] = x + y; return;
    case 407: write16(m, ea, s); return;
    case 439: write16(m, x + y, s), r[a] = x + y; return;
    case 662: write32(m, ea, std::byteswap(s)); return;
    case 918: write16(m, ea, std::byteswap(static_cast<uint16_t>(s))); return;
    // Floating-point loads and stores.
    case 535: c.ps0[d] = c.ps1[d] = fp::load_single(read32(m, ea)); return;
    case 567: c.ps0[d] = c.ps1[d] = fp::load_single(read32(m, x + y)), r[a] = x + y; return;
    case 599: c.ps0[d] = fp::from_bits(read64(m, ea)); return;
    case 631: c.ps0[d] = fp::from_bits(read64(m, x + y)), r[a] = x + y; return;
    case 663: write32(m, ea, fp::store_single(c.ps0[d])); return;
    case 695: write32(m, x + y, fp::store_single(c.ps0[d])), r[a] = x + y; return;
    case 727: write64(m, ea, fp::bits(c.ps0[d])); return;
    case 759: write64(m, x + y, fp::bits(c.ps0[d])), r[a] = x + y; return;
    case 983: write32(m, ea, static_cast<uint32_t>(fp::bits(c.ps0[d]))); return;
    // Caches and ordering: nothing to do on a coherent host, but for dcbz.
    case 54: case 86: case 246: case 278: case 598: case 854: case 982: return;
    case 1014: zero_block(m, ea); return;
    // The condition register and the special ones.
    case 19: r[d] = c.cr; return;
    case 144: {
        uint32_t fields = 0;
        for (unsigned n = 0; n < 8; ++n) fields |= i.w >> 12 & 0x80u >> n ? 0xF0000000u >> 4 * n : 0u;
        c.cr = (c.cr & ~fields) | (s & fields);
        return;
    }
    case 512:  // mcrxr
        set_cr(c, i.crfd(), so << 3 | c.xer_ov << 2 | ca << 1);
        c.xer_so = c.xer_ov = ca = 0u;
        return;
    case 339: case 467: {  // mfspr, mtspr
        const unsigned n = i.b() << 5 | a;
        const bool to = i.w & 0x100;
        if (n == 1) {
            if (to) c.set_xer(s);
            else r[d] = c.xer();
        } else if (uint32_t* const special = n == 8 ? &c.lr : n == 9 ? &c.ctr : n - 912u < 8u ? &c.gqr[n - 912u] : nullptr) {
            if (to) *special = s;
            else r[d] = *special;
        } else {
            break;
        }
        return;
    }
    default: break;
    }
    trap(c, pc, "an instruction the double version doesn't know");
}

}  // namespace

void run_double(Cpu& c, const uint32_t* code, uint32_t count, uint32_t first, uint32_t at) {
    const Mem m{c.mem, c};
    uint32_t* const r = c.r;
    for (;;) {
        const uint32_t pc = first + 4 * at;
        // Out of the function, or into another one that lies in its middle: a tail call.
        if (at >= count || !code[at]) return c.hooks->call(c, pc);
        const Word i{code[at++]};
        const unsigned d = i.d(), a = i.a();
        // To another of the function's instructions, with the safe point of a loop's back edge.
        const auto go = [&](uint32_t target) {
            if (target <= pc && poll_due()) [[unlikely]] poll_now(c);
            at = (target - first) / 4;
        };
        const auto base = [&] { return (a ? r[a] : 0u) + i.simm(); };
        const auto update = [&] { return r[a] + i.simm(); };
        switch (i.w >> 26) {
        case 3:
            if (traps(d, r[a], i.simm())) trap(c, pc, d == 31 ? "unconditional trap" : "conditional trap");
            break;
        case 4: paired(c, m, pc, i); break;
        case 7: r[d] = r[a] * i.simm(); break;
        case 8: r[d] = add_carry(~r[a], i.simm(), 1u, c.xer_ca); break;
        case 10: set_cr(c, i.crfd(), compare_unsigned(r[a], i.uimm(), c.xer_so)); break;
        case 11: set_cr(c, i.crfd(), compare_signed(static_cast<int32_t>(r[a]), static_cast<int32_t>(i.simm()), c.xer_so)); break;
        case 12: r[d] = add_carry(r[a], i.simm(), 0u, c.xer_ca); break;
        case 13: r[d] = add_carry(r[a], i.simm(), 0u, c.xer_ca), set_cr(c, 0, record(r[d], c.xer_so)); break;
        case 14: r[d] = base(); break;
        case 15: r[d] = (a ? r[a] : 0u) + (i.uimm() << 16); break;
        case 16: {  // bc
            const uint32_t target = (i.w & 2 ? 0u : pc) + (sign16(i.w) & ~3u);
            const bool go_there = taken(c, i);
            if (i.rc()) {
                c.lr = pc + 4;
                if (go_there && target != pc + 4) c.hooks->call(c, target);  // (to the next instruction: only LR changes)
            } else if (go_there) {
                go(target);
            }
            break;
        }
        case 18: {  // b
            const uint32_t target = (i.w & 2 ? 0u : pc) + (static_cast<uint32_t>(static_cast<int32_t>(i.w << 6) >> 6) & ~3u);
            if (i.rc()) {
                c.lr = pc + 4;
                if (target != pc + 4) c.hooks->call(c, target);
            } else {
                go(target);
            }
            break;
        }
        case 19: {
            const auto bits = [&](auto op) {
                const unsigned shift = 31 - d;
                c.cr = (c.cr & ~(1u << shift)) | (op(cr_bit(c, a), cr_bit(c, i.b())) & 1u) << shift;
            };
            switch (i.w >> 1 & 1023) {
            case 0: set_cr(c, i.crfd(), cr_field(c, i.w >> 18 & 7)); break;
            case 16: {  // bclr
                const uint32_t target = c.lr & ~3u;
                const bool go_there = taken(c, i);
                if (i.rc()) {
                    c.lr = pc + 4;
                    if (go_there) c.hooks->call(c, target);
                } else if (go_there) {
                    return;
                }
                break;
            }
            case 528: {  // bcctr
                const bool go_there = taken(c, i);
                const uint32_t target = c.ctr & ~3u;
                if (i.rc()) {
                    c.lr = pc + 4;
                    if (go_there) c.hooks->call(c, target);
                } else if (go_there) {
                    at = (target - first) / 4;  // (a jump table's, or outside: a tail call)
                }
                break;
            }
            case 33: bits([](uint32_t x, uint32_t y) { return ~(x | y); }); break;
            case 129: bits([](uint32_t x, uint32_t y) { return x & ~y; }); break;
            case 150: break;  // isync
            case 193: bits([](uint32_t x, uint32_t y) { return x ^ y; }); break;
            case 225: bits([](uint32_t x, uint32_t y) { return ~(x & y); }); break;
            case 257: bits([](uint32_t x, uint32_t y) { return x & y; }); break;
            case 289: bits([](uint32_t x, uint32_t y) { return ~(x ^ y); }); break;
            case 417: bits([](uint32_t x, uint32_t y) { return x | ~y; }); break;
            case 449: bits([](uint32_t x, uint32_t y) { return x | y; }); break;
            default: trap(c, pc, "an instruction the double version doesn't know");
            }
            break;
        }
        case 20: case 21: case 23: {  // rlwimi, rlwinm, rlwnm
            const uint32_t v = rotl32(r[d], i.w >> 26 == 23 ? r[i.b()] : i.b()), keep = mask(i.c(), i.me());
            r[a] = (v & keep) | (i.w >> 26 == 20 ? r[a] & ~keep : 0u);
            if (i.rc()) set_cr(c, 0, record(r[a], c.xer_so));
            break;
        }
        case 24: r[a] = r[d] | i.uimm(); break;
        case 25: r[a] = r[d] | i.uimm() << 16; break;
        case 26: r[a] = r[d] ^ i.uimm(); break;
        case 27: r[a] = r[d] ^ i.uimm() << 16; break;
        case 28: r[a] = r[d] & i.uimm(), set_cr(c, 0, record(r[a], c.xer_so)); break;
        case 29: r[a] = r[d] & i.uimm() << 16, set_cr(c, 0, record(r[a], c.xer_so)); break;
        case 31: registers(c, m, pc, i); break;
        // Loads and stores. (An address first: the update forms write the base after the access, a load's result before it.)
        case 32: r[d] = read32(m, base()); break;
        case 33: { const uint32_t ea = update(); r[d] = read32(m, ea), r[a] = ea; break; }
        case 34: r[d] = read8(m, base()); break;
        case 35: { const uint32_t ea = update(); r[d] = read8(m, ea), r[a] = ea; break; }
        case 36: write32(m, base(), r[d]); break;
        case 37: { const uint32_t ea = update(); write32(m, ea, r[d]), r[a] = ea; break; }
        case 38: write8(m, base(), r[d]); break;
        case 39: { const uint32_t ea = update(); write8(m, ea, r[d]), r[a] = ea; break; }
        case 40: r[d] = read16(m, base()); break;
        case 41: { const uint32_t ea = update(); r[d] = read16(m, ea), r[a] = ea; break; }
        case 42: r[d] = sign16(read16(m, base())); break;
        case 43: { const uint32_t ea = update(); r[d] = sign16(read16(m, ea)), r[a] = ea; break; }
        case 44: write16(m, base(), r[d]); break;
        case 45: { const uint32_t ea = update(); write16(m, ea, r[d]), r[a] = ea; break; }
        case 46: load_words_slow(c, base(), d); break;   // lmw (its base isn't among the registers loaded: in_slice)
        case 47: store_words_slow(c, base(), d); break;  // stmw
        case 48: c.ps0[d] = c.ps1[d] = fp::load_single(read32(m, base())); break;
        case 49: { const uint32_t ea = update(); c.ps0[d] = c.ps1[d] = fp::load_single(read32(m, ea)), r[a] = ea; break; }
        case 50: c.ps0[d] = fp::from_bits(read64(m, base())); break;
        case 51: { const uint32_t ea = update(); c.ps0[d] = fp::from_bits(read64(m, ea)), r[a] = ea; break; }
        case 52: write32(m, base(), fp::store_single(c.ps0[d])); break;
        case 53: { const uint32_t ea = update(); write32(m, ea, fp::store_single(c.ps0[d])), r[a] = ea; break; }
        case 54: write64(m, base(), fp::bits(c.ps0[d])); break;
        case 55: { const uint32_t ea = update(); write64(m, ea, fp::bits(c.ps0[d])), r[a] = ea; break; }
        case 56: case 57: case 60: case 61: {  // psq_l, psq_lu, psq_st, psq_stu
            const bool store = i.w >> 26 >= 60, updates = i.w >> 26 & 1, w = i.w & 0x8000;
            const unsigned g = i.w >> 12 & 7;
            const uint32_t ea = (updates || a ? r[a] : 0u) + static_cast<uint32_t>(static_cast<int32_t>(i.w << 20) >> 20);
            if (store) psq_store(m, ea, g, c.gqr[g], w, c.ps0[d], c.ps1[d]);
            else psq_load(m, ea, g, c.gqr[g], w, c.ps0[d], c.ps1[d]);
            if (updates) r[a] = ea;
            break;
        }
        case 59: singles(c, pc, i); break;
        case 63: doubles(c, pc, i); break;
        default: trap(c, pc, "an instruction the double version doesn't know");
        }
    }
}

}  // namespace qilin::rt
