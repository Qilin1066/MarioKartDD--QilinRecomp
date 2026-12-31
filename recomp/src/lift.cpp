#include "lift.hpp"
#include "idle.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string_view>

namespace qilin {

using ppc::Insn;
using ppc::Op;

std::string fn_name(uint32_t address) { return std::format("fn_{:08X}", address); }

struct Kept {
    Regs keeps;                      // CallSummary::keeps
    std::vector<Regs> loads;         // per instruction: the caller's registers it loads again
    std::vector<size_t> frame_calls;  // Flow::frame
};
Kept kept_registers(const LiftInput& f, std::span<const Flow> flow, bool keeps_stack);

namespace {

constexpr unsigned kXer = 1, kLr = 8, kCtr = 9, kGqr0 = 912;

// The mask rlwinm and friends build from MB and ME (IBM bit numbering).
uint32_t rot_mask(unsigned mb, unsigned me) {
    const uint32_t from = 0xFFFFFFFFu >> mb;
    const uint32_t to = me == 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
    return mb <= me ? (from & to) : (from | to);
}

std::string hex(uint32_t v) { return std::format("0x{:08X}u", v); }

// `x` rotated left by n and masked, as the plainest expression: a shift where the mask
// leaves out the bits the rotation brought round, no mask where it keeps everything.
std::string rotated(const std::string& x, unsigned n, uint32_t mask) {
    const uint32_t low = n ? (1u << n) - 1 : 0;  // the bits that came round from the top
    std::string v;
    if (n == 0) v = x;
    else if (!(mask & low)) v = std::format("({} << {})", x, n), mask = (mask == ~low) ? 0xFFFFFFFFu : mask;
    else if (!(mask & ~low)) v = std::format("({} >> {})", x, 32 - n), mask = (mask == low) ? 0xFFFFFFFFu : mask;
    else v = std::format("rotl32({}, {}u)", x, n);
    return mask == 0xFFFFFFFFu ? v : std::format("{} & {}", v, hex(mask));
}

// " + 16u" or " - 16u": an offset added to an address, as a reader would write it.
std::string plus(int32_t v) {
    return v < 0 ? std::format(" - {}u", 0u - static_cast<uint32_t>(v)) : std::format(" + {}u", static_cast<uint32_t>(v));
}

}  // namespace

bool in_slice(const Insn& in, std::string* why) {
    auto no = [&](std::string w) {
        if (why) *why = std::move(w);
        return false;
    };
    if (!in.valid()) return no(std::format("an invalid word ({:08X})", in.word));
    const ppc::Spec& s = ppc::spec(in.op);
    if (s.flags & ppc::kPaired) {
        if (in.op == Op::dcbz_l) return no("locked cache (dcbz_l)");
        if ((s.flags & ppc::kRc) && in.rc()) return no(std::format("paired-single record form ({}.)", s.name));
    }
    if (s.flags & ppc::kFloat) {
        switch (in.op) {
        case Op::mffs: case Op::mtfsf: case Op::mtfsfi: case Op::mtfsb0: case Op::mtfsb1: case Op::mcrfs:
            return no(std::format("FPSCR access ({})", s.name));
        default: break;
        }
        if ((s.flags & ppc::kRc) && in.rc()) return no(std::format("floating-point record form ({}.)", s.name));
    }
    if (s.flags & ppc::kPrivileged) return no(std::format("privileged ({})", s.name));
    if ((s.flags & ppc::kOe) && in.oe()) return no(std::format("overflow-enable form ({}o)", s.name));
    if (ppc::lmw_loads_base(in)) return no("lmw with its base among the registers loaded");
    switch (in.op) {
    case Op::lswi: case Op::lswx: case Op::stswi: case Op::stswx: return no("string load/store");
    case Op::sc: return no("system call");
    case Op::mftb: return no("time base");
    case Op::eciwx: case Op::ecowx: return no("external control");
    case Op::mfspr: case Op::mtspr: {
        const unsigned n = in.spr();
        if (n == kXer || n == kLr || n == kCtr || (n >= kGqr0 && n < kGqr0 + 8)) return true;
        return no(std::format("special-purpose register {}", n));
    }
    default: return true;
    }
}

namespace {

// Accesses through the stack pointer, r1 plus a displacement, as the stack's (cpu.hpp, read32_stack
// and the rest): plain memory without the test for the slow range. In an instruction's text, a
// "read32(m, r1 + 8u)" (or "r1 - 16u", or "r1" alone) becomes "read32_stack(m, r1 + 8u)".
// The same for the EABI's small data bases, r2 and r13 (set once at start-up to the middle of
// the small data areas, in MEM1): the game's constants and globals, a tenth of its accesses.
// Were either ever in the slow range, the access would fault on the unbacked mirror, as loudly.
std::string stack_accesses(std::string s) {
    static constexpr std::string_view kNames[] = {"read8", "read16", "read32", "read64", "write8", "write16", "write32", "write64", "readf32", "writef32", "readf64", "writef64"};
    for (const std::string_view base : {std::string_view("(m, r1"), std::string_view("(m, r2"), std::string_view("(m, r13")})
    for (size_t at = s.find(base); at != std::string::npos; at = s.find(base, at + 1)) {
        const size_t after = at + base.size();
        if (after >= s.size()) break;
        bool plain = s[after] == ')' || s[after] == ',';
        if (!plain && (s.compare(after, 3, " + ") == 0 || s.compare(after, 3, " - ") == 0)) {
            size_t k = after + 3;
            while (k < s.size() && s[k] >= '0' && s[k] <= '9') ++k;
            plain = k > after + 3 && k + 1 < s.size() && s[k] == 'u' && (s[k + 1] == ')' || s[k + 1] == ',');
        }
        if (!plain) continue;
        for (std::string_view n : kNames)
            if (at >= n.size() && std::string_view(s).substr(at - n.size(), n.size()) == n &&
                (at == n.size() || !(std::isalnum(static_cast<unsigned char>(s[at - n.size() - 1])) || s[at - n.size() - 1] == '_'))) {
                s.insert(at, "_stack");
                at += 6;
                break;
            }
    }
    // The same where the address is named first: "{ const uint32_t ea = r1 + 272u; write64(m, ea, ...); }"
    // (a prologue's stfd and psq_st of the registers it saves, stwu, lmw and stmw, and their
    // loads in the epilogue). Inside that block, each access through ea is the stack's.
    static constexpr std::string_view kEaNames[] = {"read8", "read16", "read32", "read64", "write8", "write16", "write32", "write64", "readf32", "writef32", "readf64", "writef64",
                                                    "psq_load", "psq_store", "psq_load_s", "psq_store_s", "psq_load_v", "psq_store_v"};
    static constexpr std::string_view kHead = "{ const uint32_t ea = r1";
    for (size_t at = s.find(kHead); at != std::string::npos; at = s.find(kHead, at + 1)) {
        size_t k = at + kHead.size();
        if (s.compare(k, 3, " + ") == 0 || s.compare(k, 3, " - ") == 0) {
            const size_t digits = k + 3;
            k = digits;
            while (k < s.size() && s[k] >= '0' && s[k] <= '9') ++k;
            if (k == digits || k >= s.size() || s[k] != 'u') continue;
            ++k;
        }
        if (k >= s.size() || s[k] != ';') continue;
        size_t end = k, depth = 1;  // the block's closing brace
        while (++end < s.size() && depth) depth += s[end] == '{' ? 1 : s[end] == '}' ? -1 : 0;
        std::string block = s.substr(k, end - k);
        for (size_t p = 0; p < block.size(); ++p) {
            if (block.compare(p, 12, "is_slow_n(ea") == 0 && (p == 0 || !(std::isalnum(static_cast<unsigned char>(block[p - 1])) || block[p - 1] == '_'))) {
                block.replace(p, 9, "is_slow_stack");
                continue;
            }
            for (std::string_view n : kEaNames) {
                if (block.compare(p, n.size(), n) != 0 || (p > 0 && (std::isalnum(static_cast<unsigned char>(block[p - 1])) || block[p - 1] == '_')))
                    continue;
                const size_t q = p + n.size();
                if (block.compare(q, 7, "(m, ea,") == 0 || block.compare(q, 7, "(m, ea)") == 0) {
                    block.insert(q, "_stack");
                } else if (n.starts_with("write") && block.compare(q, 7, "(c, ea,") == 0) {  // stwu and the like
                    block.replace(q, 2, "_stack(m");
                } else {
                    continue;
                }
                p = q;
                break;
            }
        }
        s.replace(k, end - k, block);
    }
    return s;
}

// ---- single mode (cpu.hpp, "single mode"): a function whose floating point
// is all single precision keeps its FPR halves as floats. Halves are bits of
// a mask: ps0 of FPR n is bit n, ps1 bit 32 + n.
constexpr uint64_t F0(unsigned n) { return uint64_t{1} << n; }
constexpr uint64_t P1(unsigned n) { return uint64_t{1} << (32 + n); }
constexpr uint64_t FP(unsigned n) { return F0(n) | P1(n); }

bool uses_fpr(Op op) {
    for (ppc::Opnd o : ppc::spec(op).operands)
        if (o == ppc::Opnd::fD || o == ppc::Opnd::fA || o == ppc::Opnd::fB || o == ppc::Opnd::fC) return true;
    return false;
}

// The halves a single-mode instruction reads and writes. False for a
// floating-point instruction single mode doesn't have (double arithmetic,
// lfd and stfd, the conversions to integers, frsqrte: their values aren't
// single-precision ones).
bool single_effect(const Insn& in, uint64_t& use, uint64_t& def) {
    const unsigned d = in.rd(), a = in.ra(), b = in.rb(), c = in.rc_reg();
    use = def = 0;
    switch (in.op) {
    case Op::fadds: case Op::fsubs: case Op::fdivs: use = F0(a) | F0(b), def = FP(d); return true;
    case Op::fmuls: use = F0(a) | F0(c), def = FP(d); return true;
    case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs: use = F0(a) | F0(b) | F0(c), def = FP(d); return true;
    case Op::frsp: case Op::fres: use = F0(b), def = FP(d); return true;
    case Op::fmr:
        if (d == b) return true;  // (a move to itself reads and writes nothing: the emitter names no float for it)
        use = F0(b), def = F0(d);
        return true;
    case Op::fneg: case Op::fabs: case Op::fnabs: use = F0(b), def = F0(d); return true;  // ps1 stays
    case Op::fsel: use = F0(a) | F0(b) | F0(c), def = F0(d); return true;
    case Op::fcmpu: case Op::fcmpo: case Op::ps_cmpu0: case Op::ps_cmpo0: use = F0(a) | F0(b); return true;
    case Op::ps_cmpu1: case Op::ps_cmpo1: use = P1(a) | P1(b); return true;
    case Op::lfs: case Op::lfsx: case Op::lfsu: case Op::lfsux: def = FP(d); return true;
    case Op::stfs: case Op::stfsx: case Op::stfsu: case Op::stfsux: use = F0(d); return true;
    case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux: def = FP(d); return true;
    case Op::psq_st: case Op::psq_stu: use = in.psq_w() ? F0(d) : FP(d); return true;
    case Op::psq_stx: case Op::psq_stux: use = in.psqx_w() ? F0(d) : FP(d); return true;
    case Op::ps_add: case Op::ps_sub: case Op::ps_div: use = FP(a) | FP(b), def = FP(d); return true;
    case Op::ps_mul: use = FP(a) | FP(c), def = FP(d); return true;
    case Op::ps_muls0: use = FP(a) | F0(c), def = FP(d); return true;
    case Op::ps_muls1: use = FP(a) | P1(c), def = FP(d); return true;
    case Op::ps_madd: case Op::ps_msub: case Op::ps_nmadd: case Op::ps_nmsub: case Op::ps_sel:
        use = FP(a) | FP(b) | FP(c), def = FP(d);
        return true;
    case Op::ps_madds0: use = FP(a) | FP(b) | F0(c), def = FP(d); return true;
    case Op::ps_madds1: use = FP(a) | FP(b) | P1(c), def = FP(d); return true;
    case Op::ps_sum0: use = F0(a) | P1(b) | P1(c), def = FP(d); return true;
    case Op::ps_sum1: use = F0(a) | P1(b) | F0(c), def = FP(d); return true;
    case Op::ps_merge00: use = F0(a) | F0(b), def = FP(d); return true;
    case Op::ps_merge01: use = F0(a) | P1(b), def = FP(d); return true;
    case Op::ps_merge10: use = P1(a) | F0(b), def = FP(d); return true;
    case Op::ps_merge11: use = P1(a) | P1(b), def = FP(d); return true;
    case Op::ps_mr:
        if (d == b) return true;  // (as fmr)
        use = FP(b), def = FP(d);
        return true;
    case Op::ps_neg: case Op::ps_abs: case Op::ps_nabs: case Op::ps_res: case Op::ps_rsqrte:
        use = FP(b), def = FP(d);
        return true;
    default: return false;
    }
}

// Instructions whose result isn't a single-precision value (an estimate, an
// integer's bits, double arithmetic): in single mode their destination is one
// of the function's doubles, both halves, as in double mode.
bool makes_double(Op op) {
    switch (op) {
    case Op::frsqrte: case Op::fctiw: case Op::fctiwz: case Op::fadd: case Op::fsub: case Op::fmul: case Op::fdiv:
    case Op::fmadd: case Op::fmsub: case Op::fnmadd: case Op::fnmsub:
        return true;
    default: return false;
    }
}
// The FPRs an instruction names (bit n: FPR n), and those it reads (all but a non-store's fD).
uint32_t fprs_named(const Insn& in, bool sources_only = false) {
    uint32_t m = 0;
    const bool store = (ppc::spec(in.op).flags & ppc::kStore) != 0;
    for (ppc::Opnd o : ppc::spec(in.op).operands) {
        if (o == ppc::Opnd::fD && (!sources_only || store)) m |= 1u << in.rd();
        if (o == ppc::Opnd::fA) m |= 1u << in.ra();
        if (o == ppc::Opnd::fB) m |= 1u << in.rb();
        if (o == ppc::Opnd::fC) m |= 1u << in.rc_reg();
    }
    return m;
}

// What single mode needs to know of a function: whether it can be lifted so,
// the halves it reads before writing them (they must hold single-precision
// values on entry, or the double version runs instead), and before each
// instruction the halves it has written on every path there and on some path
// (what to write back on the ways out: a half only read keeps its register).
//
// A function may also call, and save and restore FPRs as doubles (stfd, lfd):
// what a compiler's prologue and epilogue do around paired-single code. After
// a call every half is the Cpu's again, and after lfd that register's ps0
// (`kill`); the halves read later as singles are fetched again there, and if
// one doesn't hold a single-precision value the double version takes over
// from that very point (`resume`, a number the double version switches on).
struct SingleInfo {
    bool ok = false;
    uint64_t live_in = 0, flags = 0;   // flags: halves written on some paths only, somewhere
    std::vector<uint64_t> must, may;   // per instruction
    std::vector<uint64_t> def, kill, need;  // per instruction; need: the halves to fetch again after it
    std::vector<unsigned> resume;      // per instruction: where the double version takes over after it (0: nowhere): a call, or fres of a double
    std::vector<bool> call;            // per instruction: a call
    unsigned resumes = 0;
    // Doubles in the Cpu: a value that isn't a single (makes_double's results, what lfd loads,
    // a move of either) stays in the Cpu's register, where double mode would have it, and is
    // read from there as a double; nothing fetches or checks it. `cpu`: per instruction, the
    // halves (ps0 only) that hold such a value on every path there. `mixed`: the instructions
    // that read one, or make one (lifted with the double helpers).
    std::vector<uint64_t> cpu;
    std::vector<bool> mixed;
    std::vector<uint64_t> store_cpu;  // per store: the halves it takes as the register stands (not all ours)
    std::vector<bool> by_float;       // per call or tail call: through the callee's _f (DirectEntry::floats)
    uint64_t args = 0;                // the function's own floats: in the locals from the start, not in the Cpu
    std::vector<uint64_t> flushed;    // per instruction: the halves that can't be subnormal (made_flushed)
    std::vector<uint64_t> stored;     // per instruction: the halves that, if they are ours, the Cpu has as well: stored for a call that kept them
};

bool double_store(Op op) { return op == Op::stfd || op == Op::stfdx || op == Op::stfdu || op == Op::stfdux; }
bool double_load(Op op) { return op == Op::lfd || op == Op::lfdx || op == Op::lfdu || op == Op::lfdux; }

// The halves of `in`'s result that are no subnormal single, given those of its operands: psq_st
// makes a zero of one, which such a half needs no test for. Nor are they a signalling NaN (as_double).
// Arithmetic never leaves either (NI mode, cpu.hpp's fp::single); a move or a merge leaves what its operands hold; a load may leave any bits.
uint64_t made_flushed(const Insn& in, uint64_t flushed) {
    const unsigned d = in.rd(), a = in.ra(), b = in.rb(), c = in.rc_reg();
    const auto from = [&](uint64_t half, uint64_t to) { return (flushed & half) == half ? to : uint64_t{0}; };
    switch (in.op) {
    case Op::fadds: case Op::fsubs: case Op::fmuls: case Op::fdivs: case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs:
    case Op::frsp: case Op::ps_add: case Op::ps_sub: case Op::ps_mul: case Op::ps_div: case Op::ps_muls0: case Op::ps_muls1:
    case Op::ps_madd: case Op::ps_msub: case Op::ps_nmadd: case Op::ps_nmsub: case Op::ps_madds0: case Op::ps_madds1:
    case Op::ps_sum0: case Op::ps_sum1:
        return FP(d);
    case Op::fmr: case Op::fneg: case Op::fabs: case Op::fnabs: return from(F0(b), F0(d));
    case Op::fsel: return from(F0(b) | F0(c), F0(d));
    case Op::ps_mr: case Op::ps_neg: case Op::ps_abs: case Op::ps_nabs: return from(F0(b), F0(d)) | from(P1(b), P1(d));
    case Op::ps_sel: return from(F0(b) | F0(c), F0(d)) | from(P1(b) | P1(c), P1(d));
    case Op::ps_merge00: return from(F0(a), F0(d)) | from(F0(b), P1(d));
    case Op::ps_merge01: return from(F0(a), F0(d)) | from(P1(b), P1(d));
    case Op::ps_merge10: return from(P1(a), F0(d)) | from(F0(b), P1(d));
    case Op::ps_merge11: return from(P1(a), F0(d)) | from(P1(b), P1(d));
    default: return 0;
    }
}

// The bits an lfs, lfd or lwz loads from r2's small data area, where they are the program's constant (LiftInput::constant).
std::optional<uint64_t> loaded_constant(const LiftInput& f, const Insn& in, unsigned size) {
    if (!f.small_data_fixed || !f.constant || in.ra() != 2 || (in.op != Op::lfs && in.op != Op::lfd && in.op != Op::lwz)) return {};
    const uint32_t at = f.r2_value + static_cast<uint32_t>(in.simm());
    const auto high = f.constant(at), low = size == 8 ? f.constant(at + 4) : high;
    if (!high || !low) return {};
    return size == 8 ? uint64_t{*high} << 32 | *low : *high;
}

SingleInfo analyse_single(const LiftInput& f, uint64_t own_floats = 0, std::vector<bool> no_floats = {}) {
    SingleInfo info;
    info.args = own_floats;
    const size_t n = f.insns.size();
    if (n == 0 || f.insns[0].first != f.start) return info;
    if (std::ranges::any_of(f.jtabs, &JumpTable::guessed)) return info;  // (rare: doubles do)
    std::map<uint32_t, size_t> index;
    for (size_t k = 0; k < n; ++k) index[f.insns[k].first] = k;
    std::map<uint32_t, const JumpTable*> tables;
    for (const JumpTable& t : f.jtabs) tables[t.at] = &t;
    std::vector<uint64_t> use(n), def(n), kill(n, 0);
    std::vector<bool> is_fp(n, false), doubled(n, false);  // a floating-point instruction; one that makes a double
    info.call.assign(n, false);
    info.by_float.assign(n, false);
    no_floats.resize(n, false);
    std::vector<std::vector<size_t>> succ(n), pred(n);
    for (size_t k = 0; k < n; ++k) {
        const auto& [a, in] = f.insns[k];
        if (double_store(in.op)) {
            if (f.single_leaf_only) return info;
            // (reads the register as it stands, single or not: no use, no definition)
        } else if (double_load(in.op)) {
            if (f.single_leaf_only) return info;
            kill[k] = F0(in.rd());
        } else if (uses_fpr(in.op) || in.op == Op::ps_cmpu0 || in.op == Op::ps_cmpo0 || in.op == Op::ps_cmpu1 || in.op == Op::ps_cmpo1) {
            is_fp[k] = true;
            if (makes_double(in.op) || in.op == Op::stfiwx) {
                if (f.single_leaf_only) return info;
                use[k] = fprs_named(in, true);  // (ps0 of each source)
                if (in.op != Op::stfiwx) kill[k] = F0(in.rd()), doubled[k] = true;
            } else if (!single_effect(in, use[k], def[k])) {
                return info;
            }
        }
        const bool branch = in.op == Op::b || in.op == Op::bc || in.op == Op::bclr || in.op == Op::bcctr;
        // A call comes back with every register the callee's. (A conditional call would leave
        // them ours on one path only: no single mode then; compilers don't emit one.)
        if (branch && in.lk() && !(in.op == Op::b && f.not_calls.contains(a)) && !(in.op == Op::bc && in.branch_target(a) == a + 4)) {
            if (f.single_leaf_only || (in.op != Op::b && (in.rd() & 0x14) != 0x14)) return info;
            kill[k] = ~uint64_t{0};  // ... or only the halves the callee, with all it calls, may touch
            if (in.op == Op::b && f.callee_regs)
                if (const RegSet* t = f.callee_regs(in.branch_target(a)); t && !t->all) kill[k] = uint64_t{t->fpr1} << 32 | t->fpr0;
            if (f.exit_live) {  // ... or may write, and of those only what something reads after the call
                const CalleeFacts* t = in.op == Op::b && f.callee_facts ? f.callee_facts(in.branch_target(a)) : nullptr;
                kill[k] = f.live_after[k].f & (t ? t->may.f : in.op == Op::b ? ~uint64_t{0} : ~f.pointers_keep.f);
            }
            info.call[k] = true;
        }
        // A function called through its _f: it reads its floats here, and may leave a single in f1.
        if ((in.op == Op::b || in.op == Op::bc) && f.exit_live && f.direct && !no_floats[k] && !f.not_calls.contains(a) && !index.contains(in.branch_target(a)))
            if (const DirectEntry e = f.direct(in.branch_target(a)); e.has_floats()) {
                info.by_float[k] = true;
                use[k] = e.floats;
                if (e.float_result && in.lk()) kill[k] &= ~F0(1), def[k] = F0(1) & f.live_after[k].f;
            }
        bool next = !Cfg::is_terminator(in);
        if ((in.op == Op::b || in.op == Op::bc) && !in.lk()) {
            if (const auto it = index.find(in.branch_target(a)); it != index.end()) succ[k].push_back(it->second);
        }
        if (const auto it = tables.find(a); it != tables.end()) {
            for (uint32_t t : it->second->targets)
                if (const auto ti = index.find(t); ti != index.end()) succ[k].push_back(ti->second);
            next = false;
        }
        if (next && k + 1 < n && f.insns[k + 1].first == a + 4) succ[k].push_back(k + 1);
    }
    for (size_t k = 0; k < n; ++k)
        for (size_t t : succ[k]) pred[t].push_back(k);
    // The doubles in the Cpu, forwards to a fixed point: on every path (cpu) and on some (maybe).
    // lfd and makes_double make one; a move of one (fmr and the sign changes, fsel picking from
    // one) is one; a single result ends one; a call leaves it where it is.
    const auto move_from = [](const Insn& in) -> uint64_t {
        switch (in.op) {
        case Op::fmr: case Op::fneg: case Op::fabs: case Op::fnabs: return F0(in.rb());
        case Op::fsel: return F0(in.rb()) | F0(in.rc_reg());
        default: return 0;
        }
    };
    std::vector<uint64_t> cpu(n, ~uint64_t{0}), maybe(n, 0);
    const auto after = [&](size_t k, uint64_t c) {
        const Insn& in = f.insns[k].second;
        if (double_load(in.op) || doubled[k] || (move_from(in) & c)) return c | F0(in.rd());
        return c & ~def[k];
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = 0; k < n; ++k) {
            uint64_t must = k == 0 || pred[k].empty() ? 0 : ~uint64_t{0}, may = 0;
            for (size_t p : pred[k]) must &= after(p, cpu[p]), may |= after(p, maybe[p]);
            if (must != cpu[k] || may != maybe[k]) cpu[k] = must, maybe[k] = may, changed = true;
        }
    }
    // A call can't give a double in the Cpu as a float: that one goes through the Cpu after all.
    bool refused = false;
    for (size_t k = 0; k < n; ++k)
        if (info.by_float[k] && (use[k] & maybe[k])) no_floats[k] = refused = true;
    if (refused) return analyse_single(f, own_floats, std::move(no_floats));
    // Each instruction reads a half as a float, or (always the same way) a double in the Cpu.
    info.mixed.assign(n, false);
    bool any = false;
    for (size_t k = 0; k < n; ++k) {
        const Insn& in = f.insns[k].second;
        if (!is_fp[k]) continue;
        const uint64_t read = use[k] & cpu[k];
        if ((use[k] | move_from(in)) & maybe[k] & ~cpu[k]) return info;  // a float on some paths, a double on others
        if (read && (ppc::spec(in.op).flags & ppc::kPaired)) return info;  // (paired singles stay with floats)
        if (doubled[k] || in.op == Op::stfiwx || read || (move_from(in) & cpu[k])) {
            info.mixed[k] = true;
            if (move_from(in) & cpu[k]) {
                if (in.op == Op::fsel && (move_from(in) & ~cpu[k])) return info;  // (one choice a float, the other a double)
                def[k] = 0, kill[k] = F0(in.rd()), doubled[k] = true;
            }
            use[k] &= ~read;
        } else {
            any = any || use[k] || def[k];
        }
    }
    if (!any) return info;  // (nothing would be done in floats)
    // Written by the function on every path to an instruction (a "must"
    // analysis: start from everything and narrow), and on some path: forwards
    // to a fixed point. An instruction nothing here leads to (there should be
    // none) assumes the least: nothing surely written, anything possibly.
    uint64_t all_defs = 0;
    for (size_t k = 0; k < n; ++k) all_defs |= def[k];
    info.must.assign(n, ~uint64_t{0});
    info.may.assign(n, 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = 0; k < n; ++k) {
            uint64_t must = k == 0 ? own_floats : pred[k].empty() ? 0 : ~uint64_t{0};
            uint64_t may = k == 0 ? own_floats : pred[k].empty() ? all_defs : 0;
            for (size_t p : pred[k]) must &= (info.must[p] | def[p]) & ~kill[p], may |= (info.may[p] | def[p]) & ~kill[p];
            if (must != info.must[k] || may != info.may[k]) info.must[k] = must, info.may[k] = may, changed = true;
        }
    }
    // A store of a half this run hasn't written (or not on every path) stores the register as it
    // stands, as stfd does: the Cpu's own value, single or not, where it isn't ours. Then nothing
    // need check it on entry or fetch it again after a call: a prologue saving the caller's FPRs,
    // or a value stored again after the calls in between.
    info.store_cpu.assign(n, 0);
    for (size_t k = 0; k < n; ++k)
        if (is_fp[k] && !info.mixed[k] && (ppc::spec(f.insns[k].second.op).flags & ppc::kStore)) {
            info.store_cpu[k] = use[k] & ~info.must[k];
            use[k] &= info.must[k];
        }
    for (size_t k = 0; k < n; ++k) info.flags |= info.may[k] & ~info.must[k];
    // Read before written on some path from the entry: liveness, backwards to a fixed point.
    std::vector<uint64_t> live(n, 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            uint64_t out = 0;
            for (size_t t : succ[k]) out |= live[t];
            const uint64_t in = use[k] | (out & ~def[k] & ~kill[k]);
            if (in != live[k]) live[k] = in, changed = true;
        }
    }
    info.live_in = live[0] & ~own_floats;
    info.need.assign(n, 0);
    info.resume.assign(n, 0);
    for (size_t k = 0; k < n; ++k) {
        if (!kill[k]) continue;
        for (size_t t : succ[k]) info.need[k] |= live[t] & kill[k];
        // A double in the Cpu read later as a float (on a path where it's read as one) would send
        // the double version in every time: no single mode then.
        if (info.need[k] && !info.call[k]) return info;
        if (info.need[k]) info.resume[k] = ++info.resumes;
    }
    // fres of a double in the Cpu: a NaN's estimate is that NaN made quiet, the double's whole
    // payload in both halves, which a float can't hold; the double version takes over after it then.
    for (size_t k = 0; k < n; ++k)
        if (info.mixed[k] && f.insns[k].second.op == Op::fres) info.resume[k] = ++info.resumes;
    // Likewise frsp of a value this function didn't make: the compiler put it there because the
    // value is a double (an argument, or what a call returned).
    for (size_t k = 0; k < n; ++k)
        if (const Insn& in = f.insns[k].second; in.op == Op::frsp && !info.mixed[k] && !(info.must[k] & F0(in.rb()))) return info;
    // The halves with no subnormal in them, on every path: forwards, narrowing.
    std::vector<uint64_t> constant(n, 0);  // (one loaded: zero or a normal number)
    for (size_t k = 0; k < n; ++k)
        if (const Insn& in = f.insns[k].second; in.op == Op::lfs)
            if (const auto v = loaded_constant(f, in, 4); v && ((*v << 1 & 0xFFFFFFFFu) == 0 || ((*v >> 23 & 0xFF) - 1 < 254))) constant[k] = FP(in.rd());
    info.flushed.assign(n, ~uint64_t{0});
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = 0; k < n; ++k) {
            uint64_t in = k == 0 || pred[k].empty() ? 0 : info.flushed[k];
            for (size_t p : pred[k]) in &= (info.flushed[p] & ~def[p] & ~kill[p]) | ((made_flushed(f.insns[p].second, info.flushed[p]) | constant[p]) & def[p]);
            if (in != info.flushed[k]) info.flushed[k] = in, changed = true;
        }
    }
    // What the Cpu has too: forwards, narrowing.
    info.stored.assign(n, 0);
    if (f.exit_live) {
        const auto given = [&](size_t k) -> uint64_t {  // what goes to the Cpu before the call k (Emitter::needed_at)
            if (!info.call[k]) return 0;
            const auto& [a, in] = f.insns[k];
            const CalleeFacts* t = in.op == Op::b && f.callee_facts ? f.callee_facts(in.branch_target(a)) : nullptr;
            const uint64_t read_after = f.live_after[k].f;
            if (!t) return in.op == Op::b ? 0 : f.indirect_uses.f | read_after;
            return (t->uses.f | ((read_after & t->may.f) & ~t->must.f)) & ~(info.by_float[k] ? use[k] : 0);
        };
        info.stored.assign(n, ~uint64_t{0});
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = 0; k < n; ++k) {
                uint64_t in = k == 0 ? ~own_floats : pred[k].empty() ? 0 : info.stored[k];
                for (size_t p : pred[k]) in &= (info.stored[p] | given(p) | kill[p]) & ~def[p];
                in &= info.stored[k];
                if (in != info.stored[k]) info.stored[k] = in, changed = true;
            }
        }
    }
    info.def = std::move(def);
    info.kill = std::move(kill);
    info.cpu = std::move(cpu);
    info.ok = true;
    return info;
}

// (Regs, lift.hpp: also the registers whose local may differ from the Cpu's copy ("dirty"): only
// those need writing back. A local is clean where it was loaded from the Cpu (on entry, after a
// call reads the callee's part back) or written back, until the function writes it: then nothing
// need store it again before a call or a way out.)

// The register a local's name stands for ("r3", "cr0", "f1", "p1", "lr" ...); none for any other name.
Regs register_named(std::string_view id) {
    constexpr std::string_view kSpecials[] = {"lr", "ctr", "so", "ov", "ca"};
    for (unsigned k = 0; k < 5; ++k)
        if (id == kSpecials[k]) return {uint64_t{1} << (40 + k), 0};
    const bool cr = id.starts_with("cr");
    const std::string_view digits = id.substr(cr ? 2 : 1);
    if (digits.empty() || digits.size() > 2) return {};
    unsigned n = 0;
    for (char ch : digits) {
        if (ch < '0' || ch > '9') return {};
        n = n * 10 + static_cast<unsigned>(ch - '0');
    }
    if (cr) return n < 8 ? Regs{uint64_t{1} << (32 + n), 0} : Regs{};
    if (n > 31) return {};
    switch (id[0]) {
    case 'r': return {uint64_t{1} << n, 0};
    case 'f': return {0, uint64_t{1} << n};
    case 'p': return {0, uint64_t{1} << (32 + n)};
    default: return {};
    }
}

// The locals an emitted line assigns (`r3 = ...`, `cr0 = ...`, `f1 = t;`, `ctr -= 1u` is a special's):
// what the text says, so it can't disagree with the code it describes. Out-parameters are noted
// by the emitter (psq_load's halves).
Regs assigned(const std::string& line) {
    Regs d;
    auto ident = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; };
    for (size_t p = line.find('='); p != std::string::npos; p = line.find('=', p + 1)) {
        if (p + 1 < line.size() && line[p + 1] == '=') {  // ==
            ++p;
            continue;
        }
        size_t e = p;  // the end of the target: before " = " or " op= "
        if (e > 0 && std::string_view("+-|&^").contains(line[e - 1])) --e;
        if (e == 0 || line[e - 1] != ' ') continue;  // (so not <=, >=, !=: the space comes before the operator)
        size_t b = --e;  // the identifier: [b, e)
        while (b > 0 && ident(line[b - 1])) --b;
        if (b == e || (b > 0 && (line[b - 1] == '.' || line[b - 1] == ':' || line[b - 1] == '>' || line[b - 1] == ']'))) continue;
        d |= register_named(std::string_view(line).substr(b, e - b));
    }
    if (line.contains("add_carry(") || line.contains("sraw(")) d.g |= uint64_t{1} << 44;  // (CA, an out-parameter)
    return d;
}

// The registers a line of double mode's code reads before it writes them, from the text as well,
// statement by statement: every name that isn't an assignment's target or an out-parameter.
Regs read_first(std::string_view line) {
    Regs read, written;
    const auto ident = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'; };
    for (size_t at = 0; at < line.size();) {
        const size_t end = std::min(line.find(';', at), line.size());
        const std::string_view s = line.substr(at, end - at);
        at = end + 1;
        Regs sets;
        for (size_t k = 0; k < s.size();) {
            if (!ident(s[k])) {
                ++k;
                continue;
            }
            const size_t from = k;
            while (k < s.size() && ident(s[k])) ++k;
            if (from > 0 && (s[from - 1] == '.' || s[from - 1] == '>')) continue;  // (a field: c.r[3])
            const std::string_view id = s.substr(from, k - from);
            // Out-parameters: the carry of add_carry and sraw, the halves of psq_load; and the half a one-element psq_store leaves alone.
            const bool carry = id == "add_carry" || id == "sraw", load = id == "psq_load" || id == "psq_load_stack";
            const bool store = id == "psq_store" || id == "psq_store_stack";
            if (carry || load || store) {
                size_t close = k;
                int depth = 0;
                do {
                    depth += s[close] == '(' ? 1 : s[close] == ')' ? -1 : 0;
                    ++close;
                } while (depth && close < s.size());
                size_t last = s.rfind(',', close - 1);  // the last argument, or the last two
                if (load) last = s.rfind(',', last - 1);
                if (store && !s.substr(k, last - k).contains(", true,")) last = close;
                const Regs in = read_first(s.substr(k, last - k));
                read |= in - written;
                for (size_t p = last; !store && p < close; ++p)
                    if (ident(s[p]) && !ident(s[p - 1])) {
                        size_t q = p;
                        while (ident(s[q])) ++q;
                        sets |= register_named(s.substr(p, q - p));
                    }
                k = close;
                continue;
            }
            const Regs r = register_named(id);
            if (r == Regs{}) continue;
            if (s.substr(k).starts_with(" = ")) sets |= r;  // (an op= reads its target too)
            else read |= r - written;
        }
        written |= sets;
    }
    return read;
}

// Each instruction's successors in the function (calls go on to the next instruction).
std::vector<std::vector<size_t>> successors(const LiftInput& f) {
    const size_t n = f.insns.size();
    std::map<uint32_t, size_t> index;
    for (size_t k = 0; k < n; ++k) index[f.insns[k].first] = k;
    std::map<uint32_t, const JumpTable*> tables;
    for (const JumpTable& t : f.jtabs) tables[t.at] = &t;
    std::vector<std::vector<size_t>> succ(n);
    for (size_t k = 0; k < n; ++k) {
        const auto& [a, in] = f.insns[k];
        bool next = !Cfg::is_terminator(in);
        if ((in.op == Op::b || in.op == Op::bc) && !in.lk())
            if (const auto it = index.find(in.branch_target(a)); it != index.end()) succ[k].push_back(it->second);
        if (const auto it = tables.find(a); it != tables.end()) {
            for (uint32_t t : it->second->targets)
                if (const auto ti = index.find(t); ti != index.end()) succ[k].push_back(ti->second);
            next = false;
        }
        if (next && k + 1 < n && f.insns[k + 1].first == a + 4) succ[k].push_back(k + 1);
    }
    return succ;
}

// ---- doubles from the stack's words (Emitter::find_forwards) ----
// A store through the stack pointer by displacement, without update: its offset from r1 and
// its width (a paired store's, the most it can write). False for any other store.
bool stack_store(const Insn& in, int32_t& offset, unsigned& width) {
    if (in.ra() != 1) return false;
    offset = in.simm();
    switch (in.op) {
    case Op::stb: width = 1; return true;
    case Op::sth: width = 2; return true;
    case Op::stw: case Op::stfs: width = 4; return true;
    case Op::stfd: width = 8; return true;
    case Op::psq_st: offset = in.psq_d(), width = in.psq_w() ? 4 : 8; return true;
    default: return false;
    }
}
// Not a store, branch or call, and leaves memory and r1 alone: what may stand between a stack
// slot's stores and its load. (A load's slow way reads a hardware register: none writes MEM1.)
bool keeps_stack(const Insn& in) {
    const ppc::Spec& s = ppc::spec(in.op);
    if (s.flags & (ppc::kBranch | ppc::kStore | ppc::kPrivileged | ppc::kCache | ppc::kSync)) return false;
    switch (in.op) {
    case Op::sc: case Op::tw: case Op::twi: case Op::mtspr: case Op::lmw: case Op::lswi: case Op::lswx: case Op::lwarx:
    case Op::eciwx: case Op::ecowx:
        return false;
    default: break;
    }
    // The GPR it writes: its first operand where that's rD or rA, and an update form's base.
    if ((s.operands[0] == ppc::Opnd::rD && in.rd() == 1) || (s.operands[0] == ppc::Opnd::rA && in.ra() == 1)) return false;
    return !((s.flags & (ppc::kRaNonZero | ppc::kRaNotZeroOrRd)) && in.ra() == 1);
}

class Emitter {
public:
    // With `single`, the function in single mode (the caller has checked it can be).
    // `resume`: for the double version behind a single-mode one, the points it can take over at.
    // `twin`: this is the double version behind a single-mode function (local to its file).
    // `vectors`: single mode keeps each FPR's halves as one vector (cpu.hpp, ps::V).
    explicit Emitter(const LiftInput& f, const SingleInfo* single = nullptr, const SingleInfo* resume = nullptr, bool twin = false,
                     bool vectors = false)
        : f_(f), single_(single), resume_(resume && resume->resumes ? resume : nullptr), twin_(twin), vec_(single && vectors),
          name_((f.name.empty() ? fn_name(f.start) : f.name) + (twin ? "_d" : "")) {
        for (const auto& [a, in] : f.insns) present_.insert(a);
        for (const JumpTable& t : f.jtabs) tables_[t.at] = &t;
        if (twin || !f.name.empty() || !f.native_entry.empty()) return;
        if (f.exit_live && f.direct) direct_ = f.direct(f.start);
        if (!(single && direct_.has_floats())) direct_ = direct_.without_floats();
        else direct_ = direct_.with_floats();
        if (direct_.args || direct_.floats) callers_own_ = Regs{direct_.args, direct_.floats} - facts_of(f.start)->may;
    }

    Lifted run() {
        Lifted out;
        for (const auto& [a, in] : f_.insns) {
            std::string why;
            if (!in_slice(in, &why)) {
                out.why = why;
                out.why_at = a;
                return out;
            }
        }
        // Labels: every branch target inside the function.
        for (const auto& [a, in] : f_.insns) {
            if ((in.op == Op::b || in.op == Op::bc) && !(in.lk() && f_.not_calls.contains(a))) {
                const uint32_t t = in.branch_target(a);
                if (present_.contains(t) && !in.lk()) labels_.insert(t);
            }
            if (auto it = tables_.find(a); it != tables_.end())
                for (uint32_t t : it->second->targets) labels_.insert(t);
        }
        find_forwards();
        find_conversions();
        name_all(direct_);
        std::string body;
        defs_.assign(f_.insns.size(), Regs{});
        flow_.assign(f_.insns.size(), Flow{});
        kind_.assign(f_.insns.size(), kPlain);
        callee_.assign(f_.insns.size(), 0);
        for (size_t k = 0; k < f_.insns.size(); ++k) {
            const auto& [a, in] = f_.insns[k];
            cur_ = k;
            Piece piece;
            if (labels_.contains(a)) piece.label = std::format("L_{:08X}:\n", a);
            std::string line;
            if (!insn(a, in, line)) {
                out.why = error_;
                out.why_at = a;
                return out;
            }
            if (const auto s = kept_.find(k); s != kept_.end())  // (a stw whose word an lfd takes: the value kept)
                line.insert(line.size() - 1, std::format(" stk{} = {};", s->second, R(in.rd())));
            line = fold_constants(stack_accesses(std::move(line)));
            uses_memory_ = uses_memory_ || line.contains("(m, ");
            defs_[k] |= assigned(line);
            if (!single_) flow_[k].use = read_first(line), flow_[k].def = defs_[k];
            piece.text = line;
            if (single_ && single_->call[k]) piece.after += after_call();
            if (resume_ && resume_->resume[k]) piece.after += std::format("R_{}:\n", resume_->resume[k]);
            const bool last = k + 1 == f_.insns.size();
            const uint32_t next = last ? 0 : f_.insns[k + 1].first;
            if (!Cfg::is_terminator(in) && !(tables_.contains(a)) && (last || next != a + 4)) {
                // Execution continues past this instruction into code that isn't the next one we have.
                if (f_.falls_into == a + 4) {
                    falls_from_.push_back(k);
                    piece.after += std::format("    {} {}\n", sync_out(kOnward, 0, a + 4), onward(a + 4));
                    callees_.insert(a + 4);
                } else {
                    out.why = std::format("execution runs on to {:08X}", a + 4);
                    out.why_at = a;
                    return out;
                }
            }
            pieces_.push_back(std::move(piece));
        }
        const std::string cold = f_.shared_checks ? regions() : std::string();
        if (f_.cold_load && !twin_) tell_trail();
        for (const Piece& p : pieces_) body += p.label + p.text + p.after;
        std::string enter;
        if (resume_) {
            enter = "    switch (resume) {";
            for (unsigned r = 1; r <= resume_->resumes; ++r) enter += std::format(" case {0}: goto R_{0};", r);
            enter += " default: break; }\n";
        }
        body += cold + polls_;  // (the body ends in a return or a jump: nothing falls into the safe points' blocks)
        find_dirty();
        if (direct_.any() || direct_.floats_beside) {
            std::string args;
            for (const auto& [local, field] : direct_.names()) args += ", " + (local == "r1" ? local : field);
            // (The Cpu's r1 comes back as it was, for the callers that have it only there.)
            const bool sp = direct_.args & kSp.g;
            out.code = std::format("{} {{\n{}{}}}\n", direct_entry(name_, direct_), prologue(), body);
            DirectEntry ints = direct_;
            if (direct_.has_floats()) ints = f_.direct(f_.start).without_floats(), out.code += checked_entry(ints);
            out.code += std::format("void {}(Cpu& c) {{ {}{}{}_r(c{}); {}}}\n", name_, sp ? "const uint32_t r1 = c.r[1]; " : "",
                                    ints.result ? "c.r[3] = " : "", name_, args, sp ? "c.r[1] = r1; " : "");
        } else {
            out.code = std::format("{}void {}(Cpu& c{}) {{\n{}{}{}{}}}\n", twin_ ? "QILIN_TWIN static " : "", name_,
                                   resume_ ? ", unsigned resume" : "", twin_ ? "" : f_.native_entry,
                                   prologue(), enter, body);
        }
        out.ok = true;
        return out;
    }

private:
    // The loads and stores that find their memory cold tell the trail their address (LiftInput::cold_load).
    void tell_trail() {
        for (size_t k = 0; k < f_.insns.size(); ++k) {
            const auto& [a, in] = f_.insns[k];
            const ppc::Spec& s = ppc::spec(in.op);
            if (!(s.flags & (ppc::kLoad | ppc::kStore)) || !f_.cold_load(a)) continue;
            const bool indexed = s.operands[1] == ppc::Opnd::rB || s.operands[2] == ppc::Opnd::rB;
            if (in.ra() == 0 || in.ra() == 1) continue;
            pieces_[k].text.insert(0, std::format("    g_trail.visit(m, r{}{});\n", in.ra(), indexed ? std::format(" + r{}", in.rb()) : plus((s.flags & ppc::kPaired) ? in.psq_d() : in.simm()))), uses_memory_ = true;
        }
    }
    // One instruction's text, with what stands before and after it.
    struct Piece {
        std::string label, text, after;
    };
    // An access through a register plus a displacement in an instruction's text: the register, where
    // the address stands in the text, and the displacement.
    struct Access {
        unsigned base = 0;
        size_t from = 0, to = 0;
        int32_t disp = 0;
        bool named = false;  // "{ const uint32_t ea = r4 + 8u; ... (m, ea ...": the declaration (from..to), else the argument
    };
    static bool word_char(char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; }
    static std::optional<Access> access_of(const std::string& s) {
        Access x;
        static constexpr std::string_view kHead = "{ const uint32_t ea = r";
        size_t at = s.find(kHead);
        if (at != std::string::npos) {
            x.named = true, x.from = at + 2, at += kHead.size() - 1;
        } else {
            at = s.find("(m, r");
            if (at == std::string::npos) return std::nullopt;
            at += 4, x.from = at;
        }
        size_t k = at + 1;
        const size_t digits = k;
        while (k < s.size() && s[k] >= '0' && s[k] <= '9') x.base = x.base * 10 + static_cast<unsigned>(s[k++] - '0');
        if (k == digits || x.base > 31) return std::nullopt;
        if (s.compare(k, 3, " + ") == 0 || s.compare(k, 3, " - ") == 0) {
            const bool minus = s[k + 1] == '-';
            uint32_t v = 0;
            size_t q = k + 3;
            const size_t first = q;
            while (q < s.size() && s[q] >= '0' && s[q] <= '9') v = v * 10 + static_cast<uint32_t>(s[q++] - '0');
            if (q == first || q >= s.size() || s[q] != 'u') return std::nullopt;
            k = q + 1;
            x.disp = static_cast<int32_t>(minus ? 0u - v : v);
        }
        if (k >= s.size() || (x.named ? s[k] != ';' : s[k] != ')' && s[k] != ',')) return std::nullopt;
        x.to = k;
        return x;
    }
    static constexpr std::string_view kPlainNames[] = {"read8", "read16", "read32", "read64", "write8", "write16", "write32", "write64", "readf32", "writef32", "readf64", "writef64"};
    static constexpr std::string_view kPairNames[] = {"psq_load", "psq_store", "psq_load_s", "psq_store_s", "psq_load_v", "psq_store_v"};
    // Calls `edit(position after the name, the name)` at each access function the text calls through the address.
    template <typename Edit>
    static void each_access(std::string& s, const Access& x, Edit edit) {
        const std::string_view arg = x.named ? std::string_view("(m, ea") : std::string_view("(m, r");
        for (size_t p = s.find(arg); p != std::string::npos; p = s.find(arg, p + 1)) {
            size_t b = p;
            while (b > 0 && word_char(s[b - 1])) --b;
            const std::string name = s.substr(b, p - b);
            if (x.named && word_char(s[p + arg.size()])) continue;
            if (std::ranges::find(kPlainNames, name) != std::end(kPlainNames) || std::ranges::find(kPairNames, name) != std::end(kPairNames)) edit(s, p, name);
        }
    }
    // The address as a register and a displacement (cpu.hpp, At), and with `known` the accesses
    // without a test. False if the text has no access function that takes it.
    static bool rewrite(std::string& s, const Access& x, bool known) {
        bool any = false;
        each_access(s, x, [&](std::string&, size_t, const std::string&) { any = true; });
        const bool stack = s.contains("_stack(");
        if (!any && !stack) return false;
        s.replace(x.from, x.to - x.from, x.named ? std::format("const At ea{{r{}, {}}}", x.base, x.disp) : std::format("at(r{}, {})", x.base, x.disp));
        if (known) {
            const std::string arg = x.named ? "(m, ea" : "(m, at(";
            for (size_t p = s.find(arg); p != std::string::npos; p = s.find(arg, p + 1)) {
                size_t b = p;
                while (b > 0 && word_char(s[b - 1])) --b;
                const std::string name = s.substr(b, p - b);
                if (std::ranges::find(kPlainNames, name) != std::end(kPlainNames) || std::ranges::find(kPairNames, name) != std::end(kPairNames))
                    s.insert(p, "_stack"), p += 6;
            }
        }
        return true;
    }
    // What a register is known to hold before an instruction, whatever path led there.
    struct Known {
        enum Kind : uint8_t { kAny, kConst, kStack } kind = kAny;  // kStack: r1 plus something small
        uint32_t value = 0;
        bool operator==(const Known&) const = default;
    };
    using Knowns = std::array<Known, 32>;
    static bool plain_address(uint32_t a) { return a - 0x80000000u < 0x01800000u || a - 0xE0000000u < 0x4000u; }
    Known known_of(const Knowns& v, unsigned n) const {
        if (n == 1) return {Known::kStack, 0};
        if (f_.small_data_fixed && (n == 2 || n == 13)) return {Known::kConst, n == 2 ? f_.r2_value : f_.r13_value};
        if (n == 2 || n == 13) return {Known::kStack, 0};  // (the small data bases: stack_accesses' terms)
        return v[n];
    }
    void step(Knowns& v, size_t k) const {
        const Insn& in = f_.insns[k].second;
        Known made;
        unsigned to = 32;
        if (in.op == Op::addi || in.op == Op::addis) {
            const uint32_t n = in.op == Op::addi ? static_cast<uint32_t>(in.simm()) : static_cast<uint32_t>(in.simm()) << 16;
            to = in.rd();
            if (in.ra() == 0) made = {Known::kConst, n};
            else if (made = known_of(v, in.ra()); made.kind == Known::kConst) made.value += n;
            else if (in.op == Op::addis) made = {};
        } else if (in.op == Op::ori) {
            to = in.ra();
            if (made = known_of(v, in.rd()); made.kind == Known::kConst) made.value |= in.uimm();
            else if (in.uimm() != 0) made = {};
        } else if (in.op == Op::or_ && in.rd() == in.rb()) {
            to = in.ra(), made = known_of(v, in.rd());
        } else if (in.op == Op::stwu || in.op == Op::stbu || in.op == Op::sthu || in.op == Op::stfsu || in.op == Op::stfdu) {
            to = in.ra();
            if (made = known_of(v, in.ra()); made.kind == Known::kConst) made.value += static_cast<uint32_t>(in.simm());
        }
        uint32_t gone = static_cast<uint32_t>(defs_[k].g);
        if (kind_[k] == kReadAll || kind_[k] == kSteady || (kind_[k] == kPlain && pieces_[k].text.contains('@'))) gone = ~0u;
        if (kind_[k] == kCall) {
            const RegSet* t = regs_of(callee_[k]);
            gone |= t ? t->gpr : ~0u;
        }
        for (unsigned n = 0; n < 32; ++n)
            if (gone >> n & 1) v[n] = {};
        if (to < 32) v[to] = made;
    }
    std::vector<Knowns> find_known() const {
        const size_t n = f_.insns.size();
        const auto succ = successors(f_);
        std::vector<Knowns> in(n);
        std::vector<bool> reached(n, false);
        std::vector<size_t> work{0};
        if (n == 0) return in;
        reached[0] = true;
        if (resume_)  // (the double version is entered in the middle too)
            for (size_t k = 0; k + 1 < n; ++k)
                if (resume_->resume[k] && !reached[k + 1]) reached[k + 1] = true, work.push_back(k + 1);
        while (!work.empty()) {
            const size_t k = work.back();
            work.pop_back();
            Knowns v = in[k];
            step(v, k);
            for (size_t t : succ[k]) {
                if (!reached[t]) {
                    reached[t] = true, in[t] = v, work.push_back(t);
                    continue;
                }
                bool changed = false;
                for (unsigned r = 0; r < 32; ++r)
                    if (in[t][r].kind != Known::kAny && !(in[t][r] == v[r])) in[t][r] = {}, changed = true;
                if (changed) work.push_back(t);
            }
        }
        for (size_t k = 0; k < n; ++k)
            if (!reached[k]) in[k] = {};
        return in;
    }
    // Loads and stores test whether their address is in the slow range (cpu.hpp, is_slow). Here:
    // none where the address is the stack's or a known one; and in a block with several accesses
    // through one register, one test for all of them. Where that says slow, the block goes on in a
    // copy after the function's end, whose accesses each look at their own address, and comes back
    // after the last. Two such runs that overlap are one region with one copy, entered at any of
    // its tests. Returns the copies.
    std::string regions() {
        const size_t n = pieces_.size();
        const std::vector<Knowns> known = find_known();
        const auto breaks = [&](size_t k) {  // nothing is shared across it
            const std::string& t = pieces_[k].text;
            return kind_[k] != kPlain || !pieces_[k].after.empty() || t.contains('@') || t.contains("goto ") || t.contains("return") ||
                   t.contains("hooks") || t.contains("stwcx");
        };
        std::vector<std::string> copy(n);           // each instruction for the slow copy
        std::vector<std::optional<Access>> at(n);
        std::vector<std::vector<size_t>> runs;       // the accesses that share one test, by instruction
        // The arithmetic a run spans is in its copy too, and floating point is long: a run takes in a little.
        std::vector<unsigned> work(n + 1, 0);
        for (size_t k = 0; k < n; ++k) {
            const auto& spec = ppc::spec(f_.insns[k].second.op);
            work[k + 1] = work[k] + ((spec.flags & (ppc::kFloat | ppc::kPaired)) && !(spec.flags & (ppc::kLoad | ppc::kStore)) ? 1 : 0);
        }
        constexpr unsigned kWork = 4;
        std::array<size_t, 32> run_of;               // register: its run (none: npos), whose test holds for it
        constexpr size_t npos = static_cast<size_t>(-1);
        run_of.fill(npos);
        for (size_t k = 0; k < n; ++k) {
            Piece& p = pieces_[k];
            if (!p.label.empty()) run_of.fill(npos);
            if (breaks(k)) {
                if (const auto x = access_of(p.text); x && x->base == 1) rewrite(p.text, *x, true);
                run_of.fill(npos);
                continue;
            }
            copy[k] = p.text;
            const Insn& in = f_.insns[k].second;
            if (const auto x = access_of(p.text)) {
                const Known v = known_of(known[k], x->base);
                const uint32_t a = v.value + static_cast<uint32_t>(x->disp);
                if (v.kind == Known::kStack || (v.kind == Known::kConst && plain_address(a) && plain_address(a + 7))) {
                    rewrite(p.text, *x, true);
                    copy[k] = p.text;
                } else if (v.kind == Known::kConst && (a & ~31u) == 0xCC008000u && (x->named ? pipe_pair(p.text, a) : pipe_store(p.text, *x))) {
                    copy[k] = p.text;
                } else if (v.kind != Known::kConst && !p.text.contains("is_slow_n")) {
                    at[k] = x;
                    size_t& run = run_of[x->base];
                    if (run != npos && k - runs[run].back() <= 16 && work[k] - work[runs[run].front()] <= kWork) runs[run].push_back(k);
                    else run = runs.size(), runs.push_back({k});
                }
            }
            // The registers written: a register plus a small number is as good as the register.
            const uint32_t gone = static_cast<uint32_t>(defs_[k].g);
            size_t carried = npos;
            unsigned to = 32;
            if (in.op == Op::addi && in.ra() != 0) to = in.rd(), carried = run_of[in.ra()];
            else if (in.op == Op::or_ && in.rd() == in.rb()) to = in.ra(), carried = run_of[in.rd()];
            else if (at[k] && at[k]->named && (gone >> at[k]->base & 1) && p.text.contains(std::format(" r{} = ea;", at[k]->base)))
                to = at[k]->base, carried = run_of[to];
            for (unsigned g = 0; g < 32; ++g)
                if (gone >> g & 1) run_of[g] = npos;
            if (to < 32) run_of[to] = carried;
        }
        // Alone, an access keeps its own test; together, the first makes it for all.
        std::vector<size_t> last(n, npos);  // where a region starting (or under way) at k must reach
        std::vector<unsigned> tested(n, 32);
        for (const std::vector<size_t>& run : runs) {
            if (run.size() < 2) {
                rewrite(pieces_[run[0]].text, *at[run[0]], false);
                continue;
            }
            tested[run[0]] = at[run[0]]->base;
            last[run[0]] = run.back();
            for (size_t k : run) rewrite(pieces_[k].text, *at[k], true);
        }
        std::string cold;
        for (size_t k = 0; k < n; ++k) {
            if (last[k] == npos) continue;
            size_t end = last[k];
            const size_t first = k;
            for (size_t j = first; j <= end; ++j)
                if (last[j] != npos) end = std::max(end, last[j]);
            for (size_t j = first; j <= end; ++j) {
                const uint32_t a = f_.insns[j].first;
                if (tested[j] < 32) {
                    cold += std::format("S_{:08X}:\n", a);
                    pieces_[j].text.insert(0, std::format("    if (is_slow(r{})) [[unlikely]] goto S_{:08X};\n", tested[j], a));
                }
                if (at[j]) each_access(copy[j], *at[j], [](std::string& s, size_t q, const std::string& name) {
                    if (!name.starts_with("psq")) s.replace(q, 2, "_any(c");
                });
                cold += copy[j];
            }
            cold += std::format("    goto N_{:08X};\n", f_.insns[end].first);
            pieces_[end].after = std::format("N_{:08X}:\n", f_.insns[end].first);
            k = end;
        }
        if (pipe_runs()) {  // (a copy's own accesses may have moved the pipe on)
            constexpr std::string_view kBack = "    goto N_", kNow = "    pipe = nullptr; goto N_";
            for (size_t p = 0; (p = cold.find(kBack, p)) != std::string::npos; p += kNow.size()) cold.replace(p, kBack.size(), kNow);
        }
        return cold;
    }
    // Stores to the pipe that follow each other in a block, with nothing between them that could look at it or
    // move it on: only arithmetic, and accesses known to be plain memory. The room is asked for once (cpu.hpp's
    // pipe_room). True if there are any.
    bool pipe_runs() {
        constexpr unsigned kMost = 128;
        static constexpr std::pair<std::string_view, unsigned> kStores[] = {
            {"write8_pipe(c, ", 1}, {"write16_pipe(c, ", 2}, {"write32_pipe(c, ", 4}, {"writef32_pipe(c, ", 4}, {"write_pair_pipe(c, ", 8}};
        const auto apart = [](std::string_view t) {  // a piece that ends a run
            if (t.starts_with("    if (is_slow(r"))  // (into the slow copy, which comes back without the room)
                if (const size_t line = t.find('\n'); t.substr(0, line).contains(" goto S_")) t.remove_prefix(line + 1);
            for (const std::string_view w : {"@", "goto ", "return", "hooks", "stwcx", "_slow", "(c,", "(c)", " c.", "(c."})
                if (t.contains(w)) return true;
            for (size_t p = 0; (p = t.find("(m, ", p)) != std::string_view::npos; p += 4)
                if (!t.substr(0, p).ends_with("_stack") && !t.substr(p + 4).starts_with("0x")) return true;
            return false;
        };
        std::vector<size_t> run;
        unsigned bytes = 0, stores = 0;
        bool any = false;
        const auto end_run = [&] {
            if (stores > 1) {
                any = uses_pipe_ = true;
                for (size_t k : run) {
                    std::string& t = pieces_[k].text;
                    for (const auto& [name, size] : kStores)
                        for (size_t p = 0; (p = t.find(name, p)) != std::string::npos; p += name.size())
                            t.insert(p + name.size(), "pipe, ").replace(p, 5, "next");
                }
                std::string& first = pieces_[run[0]].text;
                const size_t p = first.find("next");
                first.insert(first.find_last_of(" ", p) + 1, std::format("pipe = pipe_room({}); ", bytes));
            }
            run.clear(), bytes = stores = 0;
        };
        for (size_t k = 0; k < pieces_.size(); ++k) {
            const Piece& piece = pieces_[k];
            if (!piece.label.empty()) end_run();
            unsigned count = 0, size = 0;
            for (const auto& [name, each] : kStores)
                for (size_t p = piece.text.find(name); p != std::string::npos; p = piece.text.find(name, p + 1)) ++count, size += each;
            if (count) {
                if (bytes + size > kMost) end_run();
                run.push_back(k), stores += count, bytes += size;
            } else if (kind_[k] != kPlain || apart(piece.text)) {
                end_run();
            }
            if (!piece.after.empty() && !piece.after.starts_with("N_")) end_run();
        }
        end_run();
        return any;
    }
    // "{ const uint32_t ea = r4 + 0u; psq_store_v(m, ea, 0, 0u, false, q5); }", floats (GQR0 is zero) to the pipe, or
    // "{ const uint32_t ea = r4 - 32768u; write32(m, ea, r0); r4 = ea; }".
    static bool pipe_pair(std::string& s, uint32_t a) {
        const size_t from = s.find("{ const uint32_t ea = "), end = s.rfind(" }");
        for (const std::string_view name : {std::string_view("write8"), std::string_view("write16"), std::string_view("write32"), std::string_view("writef32")}) {
            const std::string call = std::format("; {}(m, ea, ", name);
            const size_t p = s.find(call);
            if (p == std::string::npos) continue;
            s.replace(p, call.size(), std::format("; {}_pipe(c, ", name));
            return true;
        }
        if (from == std::string::npos || end == std::string::npos || s.contains(" = ea;") || (a & 31u) > 24) return false;
        const auto arguments = [&](std::string_view head) -> std::vector<std::string> {
            const size_t p = s.find(head);
            std::vector<std::string> all;
            if (p == std::string::npos) return all;
            const size_t close = s.find(");", p);
            for (size_t q = p + head.size(); q < close;) {
                const size_t comma = std::min(s.find(", ", q), close);
                all.push_back(s.substr(q, comma - q)), q = comma + 2;
            }
            return all;
        };
        std::string made;
        if (const auto v = arguments("; psq_store_v(m, ea, 0, 0u, "); v.size() == 2 || v.size() == 3) {  // one element or two, the vector, flushed
            const bool flushed = v.size() == 3;
            if (v[0] == "false") made = flushed ? std::format("write_pair_pipe(c, {});", v[1]) : std::format("write_pair_pipe(c, ps::flush_subnormal({}));", v[1]);
            else made = flushed ? std::format("writef32_pipe(c, ps::lo({}));", v[1]) : std::format("write32_pipe(c, psq_bits_s(ps::lo({})));", v[1]);
        } else if (const auto f = arguments("; psq_store_s(m, ea, 0, 0u, "); f.size() == 3 || f.size() == 4) {
            const auto one = [flushed = f.size() == 4](const std::string& x) { return flushed ? std::format("writef32_pipe(c, {});", x) : std::format("write32_pipe(c, psq_bits_s({}));", x); };
            made = f[0] == "false" ? one(f[1]) + " " + one(f[2]) : one(f[1]);
        } else {
            return false;
        }
        s.replace(from, end + 2 - from, made);
        return true;
    }
    // "write32(m, r5 - 32768u, r0);" where the address is the write-gather pipe's.
    static bool pipe_store(std::string& s, const Access& x) {
        for (const std::string_view name : {std::string_view("write8"), std::string_view("write16"), std::string_view("write32"), std::string_view("writef32")}) {
            const std::string call = std::string(name) + "(m, ";
            const size_t p = s.find(call);
            if (p == std::string::npos || p + call.size() != x.from || (p > 0 && word_char(s[p - 1]))) continue;
            s.replace(p, x.to + 2 - p, std::string(name) + "_pipe(c, ");  // (to the comma and the space)
            return true;
        }
        return false;
    }
    // Register uses, recorded as the body is emitted.
    std::string R(unsigned n) {
        if (f_.small_data_fixed && (n == 2 || n == 13)) return hex(n == 2 ? f_.r2_value : f_.r13_value);  // (LiftInput::small_data_fixed)
        gprs_.insert(n);
        return std::format("r{}", n);
    }
    std::string RA0(unsigned n) { return n == 0 ? "0u" : R(n); }
    std::string F(unsigned n) {  // an FPR's ps0 (in vector mode, a value: writes go through Q)
        fprs_.insert(n);
        return vec_ ? std::format("ps::lo(q{})", n) : std::format("f{}", n);
    }
    std::string P(unsigned n) {  // an FPR's ps1
        ps1s_.insert(n);
        return vec_ ? std::format("ps::hi(q{})", n) : std::format("p{}", n);
    }
    std::string Q(unsigned n) {  // vector mode: an FPR's two halves
        fprs_.insert(n), ps1s_.insert(n);
        return std::format("q{}", n);
    }
    std::string CR(unsigned n) {
        crs_.insert(n);
        return std::format("cr{}", n);
    }
    std::string SO() { return f_.xer_sticky_zero ? "0u" : use("so"); }  // (LiftInput::xer_sticky_zero)
    std::string OV() { return f_.xer_sticky_zero ? "0u" : use("ov"); }
    std::string CA() { return use("ca"); }
    std::string LR() { return use("lr"); }
    std::string CTR() { return use("ctr"); }
    // A GQR the psq instructions use, kept in a local: read on entry and after a call that may
    // write it (RegSet::kWritesGqr), written through to the Cpu and the local by mtspr. A GQR
    // only written (the SDK's setters) has no local.
    std::string GQR(unsigned n) {
        if (n == 0 && f_.gqr0_zero) return "0u";  // (LiftInput::gqr0_zero)
        gqrs_.insert(n);
        return std::format("gqr{}", n);
    }
    std::string use(const char* n) {
        specials_.insert(n);
        return n;
    }

    std::string prologue() {
        std::string p;
        for (unsigned n : gprs_)
            if (!(direct_.args >> n & 1)) p += std::format("    uint32_t r{0} = c.r[{0}];\n", n);
        if (f_.check_stack) p += "    const uint32_t entry_r1 = r1;\n";
        for (unsigned n = 14; n < 32; ++n) {
            if (tested_.g >> n & 1) p += std::format("    const uint32_t entry_r{0} = r{0};\n", n);
            if (tested_.f >> n & 1) p += std::format("    const double entry_f{0} = c.ps0[{0}];\n", n);
        }
        for (unsigned n : crs_) p += std::format("    uint32_t cr{0} = (c.cr >> {1}) & 15u;\n", n, 28 - 4 * n);
        if (single_) {
            // Floats, written back only where written (the ways out say which); the halves read
            // first come from the registers, which must hold single-precision values for that.
            // In vector mode one vector for both halves.
            if (vec_) {
                std::set<unsigned> all = fprs_;
                all.insert(ps1s_.begin(), ps1s_.end());
                for (unsigned n : all)
                    p += direct_.floats >> n & 1 ? std::format("    ps::V q{0} = ps::make(f{0}, 0.0f);\n", n) : std::format("    ps::V q{0} = ps::zero();\n", n);
            } else {
                for (unsigned n : fprs_)
                    if (!(direct_.floats >> n & 1)) p += std::format("    float f{0} = 0.0f;\n", n);
                for (unsigned n : ps1s_) p += std::format("    float p{0} = 0.0f;\n", n);
            }
            // The halves written on some paths only: which of them this run has written, one bit
            // each (ps0 of FPR n is bit n, ps1 bit 32 + n). The floats it was given count as written: the
            // Cpu hasn't got them.
            if (single_->flags) p += (single_->args & single_->flags) ? std::format("    uint64_t written = 0x{:X}ull;\n", single_->args & single_->flags) : "    uint64_t written = 0;\n";
            if (single_->live_in) {
                std::string args;  // (the double version takes them from the Cpu)
                for (const auto& [local, field] : direct_.names()) args += std::format("{} = {}; ", field, local);
                p += "    " + fetch_or(single_->live_in, args + twin(0) + "; @RC@", true) + "\n";
            }
        } else {
            for (unsigned n : fprs_) p += std::format("    double f{0} = c.ps0[{0}];\n", n);
            for (unsigned n : ps1s_) p += std::format("    double p{0} = c.ps1[{0}];\n", n);
        }
        if (uses_pipe_) p += "    uint8_t* pipe = nullptr;\n";  // (cpu.hpp, pipe_room)
        if (uses_memory_) p += "    const Mem m{c.mem, c}; QILIN_SEPARATE(c, m.base);\n";  // (cpu.hpp, Mem)
        for (unsigned n = 0; n < kept_count_; ++n) p += std::format("    uint32_t stk{} = 0;\n", n);
        for (unsigned n : gqrs_) p += std::format("    uint32_t gqr{0} = c.gqr[{0}];\n", n);
        if (specials_.contains("lr") && !(direct_.args & DirectEntry::kLr)) p += "    uint32_t lr = c.lr;\n";
        if (specials_.contains("ctr")) p += "    uint32_t ctr = c.ctr;\n";
        if (specials_.contains("so")) p += "    uint32_t so = c.xer_so;\n";
        if (specials_.contains("ov")) p += "    uint32_t ov = c.xer_ov;\n";
        if (specials_.contains("ca")) p += "    uint32_t ca = c.xer_ca;\n";
        return p;
    }
    // What an instruction does to the Cpu's copy of the registers (find_dirty): nothing; a call
    // that reads back the callee's part (callee_); one that reads back everything; one that either does
    // that or changes r3's local and nothing else (indirect_call).
    enum Kind : uint8_t { kPlain, kCall, kReadAll, kSteady };
    // The dirty registers before each instruction, forwards to a fixed point over the function's
    // paths (a union: dirty on some path is dirty). Nothing is dirty on entry; an instruction
    // nothing leads to (there should be none) assumes everything is.
    void find_dirty() {
        const size_t n = f_.insns.size();
        const auto succ = successors(f_);
        std::vector<bool> reached(n, false);
        if (n) reached[0] = true;
        for (size_t k = 0; k < n; ++k)
            for (size_t t : succ[k]) reached[t] = true;
        din_.assign(n, Regs{});
        for (size_t k = 0; k < n; ++k)
            if (!reached[k]) din_[k] = Regs{~uint64_t{0}, ~uint64_t{0}};
        if (n) din_[0].g |= direct_.args;  // (the Cpu hasn't got them)
        // The caller's registers loaded again before a return: the Cpu has them still, unless this
        // function has stored its own there on the way, or something it called may have (`over`).
        std::vector<Regs> restored;
        if (const CalleeFacts* own = facts_of(f_.start); own && (own->may & kSp) == Regs{}) {
            std::vector<Flow> flow = flow_;
            Regs written;
            for (size_t k = 0; k < n; ++k) flow[k].def = defs_[k], written |= defs_[k];
            Kept k = kept_registers(f_, flow, true);
            const Regs kept = k.keeps;
            restored = std::move(k.loads);
            tested_ = f_.keep_checked;
            if (f_.check_kept) tested_ = Regs{kept.g & written.g, single_ ? 0 : kept.f & written.f};
        }
        std::vector<Regs> over(n);
        for (size_t k = 0; k < n; ++k)
            if (!reached[k]) over[k] = Regs{~uint64_t{0}, ~uint64_t{0}};
        const auto over_after = [&](size_t k) {
            if (kind_[k] == kPlain && !pieces_[k].text.contains("@ALL@")) return over[k];
            const CalleeFacts* const callee = kind_[k] == kCall ? facts_of(callee_[k]) : nullptr;
            const Regs theirs = callee ? callee->may : Regs::all() - (callee_[k] ? Regs{} : f_.pointers_keep);  // (through a register: anything it can reach)
            if (callee && !f_.poison) return over[k] | theirs | (din_[k] & out_mask(kCallee, callee_[k], k));
            return over[k] | theirs | din_[k];
        };
        auto after = [&](size_t k) {
            Regs d = din_[k];
            d |= defs_[k];
            if (!restored.empty()) d = d - (restored[k] - over[k]);
            if (kind_[k] == kReadAll) return Regs{};
            if (kind_[k] == kSteady) return d | kR3;
            if (kind_[k] == kCall && facts_of(callee_[k])) {
                // Clean: what went back, and what is read again. What nothing reads after the call is
                // neither, and matters no more.
                return ((d - out_mask(kCallee, callee_[k], k) - in_mask(callee_[k], k)) & f_.live_after[k]) | result_of(callee_[k], k) | stale_after(callee_[k], k);
            }
            if (flow_[k].way == Flow::kCall) d |= result_of(flow_[k].callee, k) | stale_after(flow_[k].callee, k);  // (a call on a condition)
            if (kind_[k] == kCall) {
                if (const RegSet* t = regs_of(callee_[k])) {
                    d.g &= ~(uint64_t{t->gpr} | uint64_t{t->other & 0x1FFFu} << 32);  // (CR fields, then LR, CTR, SO, OV, CA)
                    d.f &= ~(uint64_t{t->fpr0} | uint64_t{t->fpr1} << 32);
                } else {
                    d = Regs{};
                }
            }
            return d;
        };
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = 0; k < n; ++k) {
                const Regs d = after(k), o = over_after(k);
                for (size_t t : succ[k]) {
                    if (const Regs w = over[t] | o; !(w == over[t])) over[t] = w, changed = true;
                    Regs u = din_[t];
                    u |= d;
                    if (!(u == din_[t])) din_[t] = u, changed = true;
                }
            }
        }
    }

    // Written back before anything outside the function can see the state
    // (calls, returns, traps); read again after a call. The text is a
    // placeholder until the function's uses are known.
    // `callee`: before a call to it, only what it (and all it calls) may touch goes back.
    const RegSet* regs_of(uint32_t callee) const {
        const RegSet* t = callee && f_.callee_regs ? f_.callee_regs(callee) : nullptr;
        return t && !t->all ? t : nullptr;
    }
    // Where the registers go back for, which decides which of them need to (out_mask).
    enum Reason : char {
        kEverything = 'E',  // a trap, a poll loop's hook, the double version taking over: all that are dirty
        kCaller = 'R',      // a return
        kOnward = 'T',      // a branch out of the function: a tail call to `callee` (0: through a register)
        kCallee = 'C',      // a call to `callee` (0: through a register)
    };
    const CalleeFacts* facts_of(uint32_t callee) const { return f_.exit_live && callee && f_.callee_facts ? f_.callee_facts(callee) : nullptr; }
    // The registers something can read before they are written again, where instruction k goes out.
    Regs out_mask(Reason why, uint32_t callee, size_t k) const {
        // (The stack pointer always: an interrupt's handler puts its frame below the Cpu's.)
        Regs args;
        const DirectEntry to = why == kCallee || why == kOnward ? direct_of(callee, k) : DirectEntry{};
        args = {to.args, to.floats};
        // (An argument the callee can't write is still this function's to leave where it ends.)
        if (why == kOnward && !(args == Regs{}))
            args = args - ((left_at_exit() - results(direct_)) - facts_of(callee)->may);
        // (r1 always, but where the callee gets it otherwise or has no use for it, and where it is the caller's.)
        const bool own = !(callers_own_.g & kSp.g), given = (args.g & kSp.g) || to.quiet;
        const bool sp = why == kCallee ? !given : why == kOnward ? own || !given : why == kCaller ? own : true;
        return (needed_at(why, callee, k) - args) | (sp ? kSp : Regs{});
    }
    static constexpr Regs kSp{uint64_t{1} << 1, 0}, kR3{uint64_t{1} << 3, 0};
    // What a direct call leaves stale in the Cpu that was good before: r1, the callee's own.
    Regs stale_after(uint32_t callee, size_t k) const { return Regs{direct_of(callee, k).args, 0} & kSp; }
    // How instruction k calls a function directly, and what the call leaves in a local (r3, or f1).
    DirectEntry direct_of(uint32_t callee, size_t k) const {
        if (!f_.exit_live || !callee || !f_.direct) return {};
        const DirectEntry e = f_.direct(callee);
        if (!e.has_floats()) return e;
        return single_ && single_->by_float[k] ? e.with_floats() : e.without_floats();
    }
    static Regs results(const DirectEntry& e) { return {e.result ? uint64_t{1} << 3 : 0, e.float_result ? uint64_t{1} << 1 : 0}; }
    Regs result_of(uint32_t callee, size_t k) const { return results(direct_of(callee, k)) & (f_.exit_live ? f_.live_after[k] : Regs{}); }
    // What is live at this function's return, less what its caller sees to: the arguments it can't write.
    Regs left_at_exit() const { return *f_.exit_live - callers_own_; }
    Regs needed_at(Reason why, uint32_t callee, size_t k) const {
        if (!f_.exit_live || why == kEverything) return Regs::all();
        if (why == kCaller) return left_at_exit() - results(direct_);
        const CalleeFacts* t = facts_of(callee);
        const Regs after = why == kOnward ? left_at_exit() : f_.live_after[k];
        if (!t) return f_.indirect_uses | after;
        // (After a call, what the callee can't write stays in its local; what it surely writes is new.)
        return t->uses | ((why == kOnward ? after : after & t->may) - t->must);
    }
    // The registers to read again after a call: what the callee may have written and something still reads.
    Regs in_mask(uint32_t callee, size_t k) const {
        if (!f_.exit_live) return Regs::all();
        const CalleeFacts* t = facts_of(callee);
        if (!t && !callee) return f_.live_after[k] - f_.pointers_keep;
        return t ? (t->may & f_.live_after[k]) - result_of(callee, k) : f_.live_after[k];
    }
    std::string sync_out(Reason why = kEverything, uint64_t except = 0, uint32_t callee = 0) {
        const std::string head = std::format("@OUT{}{:08X}#{}@", static_cast<char>(why), callee, cur_);
        if (!single_) return head;
        const uint64_t needed = out_mask(why, callee, cur_).f;
        // Single mode: the halves written on every path here go back as doubles, those written on
        // some paths if this run wrote them, the rest are the registers' own still.
        std::string s = head + " ";
        if (const RegSet* t = why == kCallee ? regs_of(callee) : nullptr) except |= ~(uint64_t{t->fpr1} << 32 | t->fpr0);
        for (unsigned h = 0; h < 64; ++h) {
            const uint64_t bit = uint64_t{1} << h;
            if (!(single_->may[cur_] & bit) || (except & bit) || (single_->stored[cur_] & bit)) continue;
            if (!(needed & bit)) {
                if (f_.poison && !(callers_own_.f & bit)) {
                    // (Where this run hasn't written it, the Cpu's is the value itself, not a stale one.)
                    if (!(single_->must[cur_] & bit)) flags_read_ |= bit, s += std::format("if (written & 0x{:X}ull) ", bit);
                    s += std::format("c.ps{}[{}] = fp::from_bits(0x7FF4BAD0BAD0BAD0ull); ", h < 32 ? 0 : 1, h & 31);
                }
                continue;
            }
            (h < 32 ? fprs_ : ps1s_).insert(h & 31);
            // Both halves of a vector at once: one conversion, one look for a NaN.
            const uint64_t both = bit | bit << 32;
            if (vec_ && h < 32 && (single_->must[cur_] & both) == both && (needed & both) == both && !(except & both)) {
                ps1s_.insert(h);
                s += std::format("ps::put{1}(q{0}, c.ps0[{0}], c.ps1[{0}]); ", h, (single_->flushed[cur_] & both) == both ? "_made" : "");
                except |= both;
                continue;
            }
            const std::string store = std::format("c.ps{}[{}] = {}; ", h < 32 ? 0 : 1, h & 31, as_double(h));
            if (!(single_->must[cur_] & bit)) flags_read_ |= bit;
            s += (single_->must[cur_] & bit) ? store : std::format("if (written & 0x{:X}ull) {}", bit, store);
        }
        return s;
    }
    // A half of ours as the Cpu's double. What arithmetic made is no signalling NaN, the one kind of
    // float whose conversion has to be the manual's (`flushed`: neither that nor subnormal).
    std::string as_double(unsigned h) {
        (h < 32 ? fprs_ : ps1s_).insert(h & 31);
        return std::format("fp::to_d{}({})", (single_->flushed[cur_] >> h & 1) ? "_made" : "", half(h));
    }
    std::string half(unsigned h) const {
        if (vec_) return std::format("ps::{}(q{})", h < 32 ? "lo" : "hi", h & 31);
        return std::format("{}{}", h < 32 ? 'f' : 'p', h & 31);
    }
    // A half fetched from the Cpu's register, true if it holds a single-precision value.
    // By the host's conversion ("same", which says no to a NaN) or by its bits.
    std::string fetch_half(unsigned h, const char* by) const {
        if (vec_) return std::format("ps::{}_{}(c.ps{}[{}], q{})", by, h < 32 ? "lo" : "hi", h < 32 ? 0 : 1, h & 31, h & 31);
        return std::format("fp::to_f_{}(c.ps{}[{}], {})", by, h < 32 ? 0 : 1, h & 31, half(h));
    }
    // Single mode: after writing these halves, their "written" flags (those that have one).
    std::string wrote(uint64_t halves, bool written = true) const {
        const uint64_t m = halves & single_->flags;
        if (!m) return {};
        if (written) return std::format(" written |= 0x{:X}ull;", m);
        return m == single_->flags ? std::string(" written = 0;") : std::format(" written &= ~0x{:X}ull;", m);
    }
    // The double version, entered at the start (0) or taking over at a resume point.
    std::string twin(unsigned resume) const {
        return single_->resumes ? std::format("{}_d(c, {})", name_, resume) : std::format("{}_d(c)", name_);
    }
    // These halves fetched, or `otherwise`. One test for all of them; only where it fails is each
    // looked at by its bits (a NaN may be a single as well).
    std::string fetch_or(uint64_t halves, const std::string& otherwise, bool start = false) const {
        std::string same, bits;
        for (unsigned h = 0; h < 64; ++h)
            if (halves & (uint64_t{1} << h)) {
                same += std::format("{}int({})", same.empty() ? "" : " & ", fetch_half(h, start && vec_ && h < 32 ? "first" : "same"));
                bits += std::format("{}int({})", bits.empty() ? "" : " & ", fetch_half(h, "bits"));
            }
        return std::format("if (!({})) [[unlikely]] {{ if (!({})) {{ {} }} }}", same, bits, otherwise);
    }
    // Single mode: these halves, now the Cpu's, as floats again; the double version takes over
    // from here if one isn't a single-precision value. `out`: what to write back first.
    std::string fetch(uint64_t halves, const std::string& out) {
        if (!halves) return {};
        for (unsigned h = 0; h < 64; ++h)
            if (halves & (uint64_t{1} << h)) (h < 32 ? fprs_ : ps1s_).insert(h & 31);
        return " " + fetch_or(halves, out + twin(single_->resume[cur_]) + "; @RC@");
    }
    // Single mode, after a call's line: the halves the callee may have touched are the Cpu's (the
    // call wrote ours back). If the double version must take over, everything else goes back first:
    // the call only wrote the callee's part.
    std::string after_call() {
        const uint64_t kill = single_->kill[cur_], need = single_->need[cur_];
        const std::string result = result_of(flow_[cur_].callee, cur_).g == 0 ? "" : "c.r[3] = r3; ", stack = stale_after(flow_[cur_].callee, cur_) == Regs{} ? "" : "c.r[1] = r1; ";
        const std::string s = wrote(kill, false) + (need ? fetch(need, sync_out(kEverything, kill) + result + stack) : std::string());
        return s.empty() ? s : "   " + s + "\n";
    }
    std::string sync_in(uint32_t callee = 0) const { return std::format("@IN{:08X}#{}@", callee, cur_); }
    std::string sync_all_in() const { return "@ALL@"; }  // (after a poll loop's hook)

    // The int-to-float idiom: a compiler converts an integer by storing it and 0x43300000 as the
    // two words of a stack slot, loading the slot with lfd and subtracting the magic constant.
    // Loaded straight back, the double waits for the stores to reach memory (a host can't
    // forward a narrower store, let alone two, into a wider load). Where stw through r1 stored a
    // word of the slot in the straight run before the lfd (no label, resume point, branch or
    // call after it, r1 unchanged, no other store that can reach the word), the lfd takes that
    // word from the value stored, kept in a local at the stw (the register may change after
    // it); the stores still happen. A word not stored so (often the high one, stored once
    // before a loop) is read from memory as a word of its own, there and then.
    static constexpr size_t kForwardWindow = 32;  // instructions looked back from the lfd
    void find_forwards() {
        for (size_t k = 0; k < f_.insns.size(); ++k) {
            const Insn& load = f_.insns[k].second;
            if (load.op != Op::lfd || load.ra() != 1) continue;
            const int32_t slot = load.simm();
            size_t word[2] = {k, k};  // the stw of the high word (slot) and of the low one (slot + 4); k: none yet
            for (size_t j = k; j-- > 0 && k - j <= kForwardWindow;) {
                const auto& [a, in] = f_.insns[j];
                if (f_.insns[j + 1].first != a + 4 || labels_.contains(a + 4) || (resume_ && resume_->resume[j])) break;
                if (!(ppc::spec(in.op).flags & ppc::kStore)) {
                    if (!keeps_stack(in)) break;
                    continue;
                }
                int32_t at;
                unsigned width;
                if (!stack_store(in, at, width)) break;
                bool clash = false;
                for (unsigned w = 0; w < 2; ++w) {
                    const int32_t from = slot + 4 * static_cast<int32_t>(w);
                    if (word[w] != k || at + static_cast<int32_t>(width) <= from || at >= from + 4) continue;  // settled, or missed
                    if (in.op == Op::stw && at == from) word[w] = j;
                    else clash = true;
                }
                if (clash || (word[0] != k && word[1] != k)) break;
            }
            if (word[0] == k && word[1] == k) continue;
            int kept[2];
            for (unsigned w = 0; w < 2; ++w) {
                if (word[w] != k && !kept_.contains(word[w])) kept_[word[w]] = kept_count_++;
                kept[w] = word[w] == k ? -1 : static_cast<int>(kept_.at(word[w]));
            }
            forwards_[k] = {kept[0], kept[1]};
        }
    }
    // The value an instruction loads from r2's small data area, where it is the program's constant (LiftInput::constant).
    std::optional<uint64_t> small_constant(const Insn& in, unsigned size) const { return loaded_constant(f_, in, size); }
    // Loads of such constants in an instruction's text as the values themselves: the compiler can then keep
    // one in a register over stores and calls, and compute with it.
    std::string fold_constants(std::string s) const {
        if (!f_.small_data_fixed || !f_.constant) return s;
        const std::string base = "(m, " + hex(f_.r2_value);
        for (size_t p = 0; (p = s.find(base, p)) != std::string::npos; p += base.size()) {
            size_t q = p + base.size();
            uint32_t at = f_.r2_value;
            if (s.compare(q, 3, " + ") == 0 || s.compare(q, 3, " - ") == 0) {
                uint32_t n = 0;
                const bool minus = s[q + 1] == '-';
                for (q += 3; s[q] >= '0' && s[q] <= '9'; ++q) n = n * 10 + static_cast<uint32_t>(s[q] - '0');
                at += minus ? 0u - n : n;
                if (s[q++] != 'u') continue;
            }
            if (s[q] != ')') continue;
            for (const std::string_view name : {std::string_view("readf32"), std::string_view("readf64"), std::string_view("read32")}) {
                if (p < name.size() || s.compare(p - name.size(), name.size(), name) != 0 || (p > name.size() && word_char(s[p - name.size() - 1]))) continue;
                const auto high = f_.constant(at), low = name == "readf64" ? f_.constant(at + 4) : high;
                if (!high || !low) break;
                const size_t from = p - name.size();
                s.replace(from, q + 1 - from, name == "read32" ? hex(*high) : name == "readf32" ? std::format("fp::ffrom({})", hex(*high))
                                            : std::format("fp::from_bits(0x{:X}ull)", uint64_t{*high} << 32 | *low));
                p = from;
                break;
            }
        }
        return s;
    }

    // An integer converted to floating point, as compilers do it: the subtraction of 2^52 (+ 2^31 for a signed one,
    // whose sign bit was turned first) from the double made of 0x43300000 and the integer (find_forwards) is
    // the integer's value, exact, then rounded if the result is a single: one instruction of the host's. The
    // high word is tested where the program runs; the constant subtracted has to be known here, on every path.
    // The double itself is made only if something else reads it.
    void find_conversions() {
        if (!f_.constant || forwards_.empty()) return;
        std::vector<std::vector<size_t>> pred, succ;
        const size_t n = f_.insns.size();
        const auto writes = [&](size_t k, unsigned fpr) {
            const Insn& in = f_.insns[k].second;
            const ppc::Spec& s = ppc::spec(in.op);
            return !(s.flags & ppc::kStore) && s.operands[0] == ppc::Opnd::fD && in.rd() == fpr;
        };
        const auto reads = [&](size_t k, unsigned fpr) {
            const Insn& in = f_.insns[k].second;
            const ppc::Spec& s = ppc::spec(in.op);
            for (const ppc::Opnd o : s.operands)
                if ((o == ppc::Opnd::fA && in.ra() == fpr) || (o == ppc::Opnd::fB && in.rb() == fpr) || (o == ppc::Opnd::fC && in.rc_reg() == fpr) ||
                    (o == ppc::Opnd::fD && (s.flags & ppc::kStore) && in.rd() == fpr)) return true;
            return false;
        };
        const auto is_branch = [&](size_t k) { return (ppc::spec(f_.insns[k].second.op).flags & ppc::kBranch) != 0; };
        for (size_t k = 0; k < n; ++k) {
            const Insn& in = f_.insns[k].second;
            if ((in.op != Op::fsub && in.op != Op::fsubs) || in.rc() || in.ra() == in.rb()) continue;
            size_t load = n;  // the lfd of frA, in the straight run before
            bool others = false;
            for (size_t j = k; j-- > 0 && k - j <= kForwardWindow;) {
                if (f_.insns[j + 1].first != f_.insns[j].first + 4 || labels_.contains(f_.insns[j + 1].first) || is_branch(j) || (resume_ && resume_->resume[j]) || (single_ && single_->resume[j])) break;
                if (writes(j, in.ra())) {
                    if (forwards_.contains(j)) load = j;
                    break;
                }
                others = others || reads(j, in.ra());
            }
            if (load == n) continue;
            // What frB holds: one constant, whichever way control came.
            if (pred.empty()) {
                pred.resize(n);
                succ = successors(f_);
                for (size_t j = 0; j < n; ++j)
                    for (size_t t : succ[j]) pred[t].push_back(j);
            }
            std::optional<uint64_t> value;
            bool known = k != 0;
            std::vector<bool> seen(n, false);
            std::vector<size_t> work(pred[k]);
            while (known && !work.empty()) {
                const size_t j = work.back();
                work.pop_back();
                if (seen[j]) continue;
                seen[j] = true;
                const Insn& d = f_.insns[j].second;
                if (writes(j, in.rb())) {
                    const auto c = d.op == Op::lfd ? small_constant(d, 8) : std::nullopt;
                    known = c && (!value || *value == *c), value = c;
                    continue;
                }
                if (is_branch(j) && d.lk() && !f_.not_calls.contains(f_.insns[j].first)) {
                    const CalleeFacts* t = d.op == Op::b ? facts_of(d.branch_target(f_.insns[j].first)) : nullptr;
                    const uint64_t may = t ? t->may.f : f_.exit_live && d.op != Op::b && d.op != Op::bc ? ~f_.pointers_keep.f : ~uint64_t{0};
                    if (may >> in.rb() & 1) known = false;
                }
                if (j == 0) known = false;  // (whatever the caller had there)
                work.insert(work.end(), pred[j].begin(), pred[j].end());
            }
            if (!known || !value || (*value != 0x4330000080000000ull && *value != 0x4330000000000000ull)) continue;
            // The words, as they are at the lfd: a slot's word read there needs a local of its own.
            auto [high, low] = forwards_.at(load);
            std::string text;
            const int32_t slot = f_.insns[load].second.simm();
            for (const auto& [word, at] : {std::pair<int*, int32_t>{&high, slot}, {&low, slot + 4}})
                if (*word < 0) {
                    *word = static_cast<int>(kept_count_++);
                    text += std::format("{}stk{} = read32(m, {}{});", text.empty() ? "" : " ", *word, R(1), plus(at));
                }
            const bool dead = f_.exit_live && (in.rd() == in.ra() || !(f_.live_after[k].f >> in.ra() & 1));
            if (others || !dead) {  // (still a double for someone else)
                forwards_[load] = {high, low};
                if (!text.empty()) before_[load] = text;
            } else if (!converted_.contains(load)) {
                converted_[load] = text;
            }
            conversions_[k] = std::format("(stk{}, stk{}, 0x{:X}ull)", high, low, *value);
        }
        // The lfd of such a constant, where every way on from it comes to conversions only until the register is written.
        for (size_t k = 0; k < n && !conversions_.empty(); ++k) {
            const Insn& load = f_.insns[k].second;
            if (load.op != Op::lfd || load.ra() != 2 || !small_constant(load, 8) || !f_.exit_live) continue;
            const unsigned r = load.rd();
            std::vector<bool> seen(n, false);
            std::vector<size_t> work(succ[k]);
            bool wanted = succ[k].empty();
            while (!wanted && !work.empty()) {
                const size_t j = work.back();
                work.pop_back();
                if (seen[j]) continue;
                seen[j] = true;
                const Insn& in = f_.insns[j].second;
                if (reads(j, r) && !(conversions_.contains(j) && in.rb() == r)) wanted = true;
                if (writes(j, r)) continue;
                // (Live here, so a call, a way out or a point the double version goes on at may want the register itself.)
                wanted = wanted || succ[j].empty() || (is_branch(j) && (in.lk() || in.op == Op::bcctr || in.op == Op::bclr)) || (single_ && single_->resume[j]) || (resume_ && resume_->resume[j]);
                if (f_.live_after[j].f >> r & 1) work.insert(work.end(), succ[j].begin(), succ[j].end());
            }
            if (!wanted) converted_[k] = "";
        }
    }
    std::string conversion(std::string_view to) const {
        const auto it = conversions_.find(cur_);
        return it == conversions_.end() ? std::string() : std::format("fp::convert_{}{}", to, it->second);
    }
    // The lfd being emitted as its double from its words (kept, or read), or empty.
    std::string forwarded() {
        const auto it = forwards_.find(cur_);
        if (it == forwards_.end()) return {};
        const int32_t slot = f_.insns[cur_].second.simm();
        if (const auto first = before_.find(cur_); first != before_.end()) {
            // (Both words in locals of their own: read in the same expression, high word first.)
            return std::format("([&] {{ {} return (uint64_t{{stk{}}} << 32) | stk{}; }}())", first->second, it->second.first, it->second.second);
        }
        auto word = [&](int kept, int32_t at) { return kept >= 0 ? std::format("stk{}", kept) : std::format("read32(m, {}{})", R(1), plus(at)); };
        return std::format("(uint64_t{{{}}} << 32) | {}", word(it->second.first, slot), word(it->second.second, slot + 4));
    }

public:
    // Single mode: the "written" flags some way out reads (the others needn't exist).
    uint64_t flags_read() const { return flags_read_; }

    // The function's own registers (after run()), and whom it calls.
    CallSummary summary() const {
        CallSummary s;
        for (unsigned n : gprs_) s.own.gpr |= 1u << n;
        for (unsigned n : fprs_) s.own.fpr0 |= 1u << n;
        for (unsigned n : ps1s_) s.own.fpr1 |= 1u << n;
        for (unsigned n : crs_) s.own.other |= 1u << n;
        unsigned bit = 8;
        for (const char* name : {"lr", "ctr", "so", "ov", "ca"}) s.own.other |= specials_.contains(name) ? 1u << bit : 0u, ++bit;
        if (writes_gqr_) s.own.other |= RegSet::kWritesGqr;
        for (const Regs& d : defs_) s.assigned |= static_cast<uint32_t>(d.g);
        for (const Regs& d : defs_) s.writes |= d;
        s.callees = callees_;
        s.flow = flow_;
        for (const std::vector<size_t>& to : successors(f_)) {
            s.next.emplace_back();
            for (size_t t : to) s.next.back().push_back(static_cast<uint32_t>(t));
        }
        for (size_t k : falls_from_) {  // running into the next function: a step of its own after the last instruction
            s.next[k].push_back(static_cast<uint32_t>(s.flow.size()));
            Flow onward;
            onward.way = Flow::kTail, onward.callee = f_.insns[k].first + 4;
            s.flow.push_back(onward), s.next.emplace_back();
        }
        return s;
    }

    // The text that writes the registers back, and the text that reads them again: all of the
    // function's, or (around a call) those in `only`. The stack pointer goes back either way:
    // an interrupt's handler, at a safe point inside the callee, puts its frame below it.
    // `dirty`: write back only these (the rest hold what the Cpu has already, or nothing reads
    // them), `read`: read only these again; null: all.
    std::pair<std::string, std::string> sync_texts(const RegSet* only, const Regs* dirty = nullptr, const Regs* read = nullptr) const {
        std::string out_s, in_s;
        auto changed = [&](uint64_t bits, uint64_t bit) { return !dirty || (bits & bit); };
        auto wanted = [&](const Regs& bit) { return !read || !((*read & bit) == Regs{}); };
        for (unsigned n : gprs_) {
            const bool in = !only || (only->gpr & (1u << n));
            if ((in || n == 1) && changed(dirty ? dirty->g : 0, uint64_t{1} << n)) out_s += std::format("c.r[{0}] = r{0}; ", n);
            if (in && wanted({uint64_t{1} << n, 0})) in_s += std::format("r{0} = c.r[{0}]; ", n);
        }
        for (unsigned n : fprs_) {
            if (single_) break;  // (single mode writes its halves back at each way out: sync_out)
            if (only && !(only->fpr0 & (1u << n))) continue;
            if (changed(dirty ? dirty->f : 0, uint64_t{1} << n)) out_s += std::format("c.ps0[{0}] = f{0}; ", n);
            if (wanted({0, uint64_t{1} << n})) in_s += std::format("f{0} = c.ps0[{0}]; ", n);
        }
        for (unsigned n : ps1s_) {
            if (single_) break;
            if (only && !(only->fpr1 & (1u << n))) continue;
            if (changed(dirty ? dirty->f : 0, uint64_t{1} << (32 + n))) out_s += std::format("c.ps1[{0}] = p{0}; ", n);
            if (wanted({0, uint64_t{1} << (32 + n)})) in_s += std::format("p{0} = c.ps1[{0}]; ", n);
        }
        uint32_t keep = 0xFFFFFFFFu;
        std::string merged;
        for (unsigned n : crs_) {
            if (only && !(only->other & (1u << n))) continue;
            if (wanted({uint64_t{1} << (32 + n), 0})) in_s += std::format("cr{0} = (c.cr >> {1}) & 15u; ", n, 28 - 4 * n);
            if (!changed(dirty ? dirty->g : 0, uint64_t{1} << (32 + n))) continue;
            keep &= ~(15u << (28 - 4 * n));
            merged += std::format(" | (cr{} << {})", n, 28 - 4 * n);
        }
        if (!merged.empty()) out_s += std::format("c.cr = (c.cr & {}){}; ", hex(keep), merged);
        if (!only || (only->other & RegSet::kWritesGqr))
            for (unsigned n : gqrs_) in_s += std::format("gqr{0} = c.gqr[{0}]; ", n);
        unsigned bit = 8;
        for (const char* s : {"lr", "ctr", "so", "ov", "ca"}) {
            const bool in = specials_.contains(s) && (!only || (only->other & (1u << bit)));
            const char* field = bit < 10 ? "" : "xer_";
            if (in) {
                if (changed(dirty ? dirty->g : 0, uint64_t{1} << (32 + bit))) out_s += std::format("c.{1}{0} = {0}; ", s, field);
                if (wanted({uint64_t{1} << (32 + bit), 0})) in_s += std::format("{0} = c.{1}{0}; ", s, field);
            }
            ++bit;
        }
        return {out_s, in_s};
    }

    // The placeholders: @OUT<reason><callee>#k@ (write back before instruction k's way out or
    // call, as k may leave them), @IN<callee>#k@ (read back after the call k), @ALL@ (read
    // everything back), @SP@ (the stack pointer).
    std::string expand(const std::string& code) const {
        std::string r;
        r.reserve(code.size() * 2);
        const std::string sp = gprs_.contains(1) ? "c.r[1] = r1; " : "";
        const auto hex_at = [](std::string_view ph, size_t from) { return static_cast<uint32_t>(std::stoul(std::string(ph.substr(from, 8)), nullptr, 16)); };
        const auto insn_of = [](std::string_view ph) { return static_cast<size_t>(std::stoul(std::string(ph.substr(ph.find('#') + 1)))); };
        for (size_t at = 0;;) {
            const size_t p = code.find('@', at);
            if (p == std::string::npos) {
                r.append(code, at, std::string::npos);
                break;
            }
            const size_t q = code.find('@', p + 1);
            r.append(code, at, p - at);
            const std::string_view ph = std::string_view(code).substr(p + 1, q - p - 1);
            at = q + 1;
            if (ph == "SP") {
                r += sp;
            } else if (ph == "RT") {
                if (f_.check_stack) r += std::format("if (r1 != entry_r1) [[unlikely]] c.hooks->trap(c, {}, \"returns with another stack pointer than it was called with\"); ", hex(f_.start));
                for (unsigned n = 14; n < 32; ++n)
                    for (const bool fpr : {false, true})
                        if ((fpr ? tested_.f : tested_.g) >> n & 1)
                            r += std::format("if ({}) [[unlikely]] c.hooks->trap(c, {}, \"returns with another {}{} than it was called with\"); ",
                                             fpr ? std::format("fp::bits(f{0}) != fp::bits(entry_f{0})", n) : std::format("r{0} != entry_r{0}", n), hex(f_.start), fpr ? 'f' : 'r', n);
                r += direct_.result ? "return r3;" : direct_.float_result ? "return " + half(1) + ";" : "return;";
            } else if (ph == "RC") {  // (after code that leaves r3 in the Cpu)
                r += direct_.result ? "return c.r[3];" : "return;";
            } else if (ph.starts_with("FN") || ph.starts_with("TL")) {
                r += call_text(hex_at(ph, 2), insn_of(ph), ph[0] == 'T');
            } else if (ph.starts_with("GQ")) {
                const size_t eq = ph.find('=');
                const unsigned n = static_cast<unsigned>(std::stoul(std::string(ph.substr(2, eq - 2))));
                if (gqrs_.contains(n)) r += std::format(" gqr{} = {};", n, ph.substr(eq + 1));
            } else if (ph == "ALL") {
                r += sync_texts(nullptr).second;
            } else if (ph.starts_with("IN")) {
                const uint32_t callee = hex_at(ph, 2);
                const Regs read = in_mask(callee, insn_of(ph));
                r += sync_texts(callee ? regs_of(callee) : nullptr, nullptr, &read).second;
            } else {  // OUT
                const Reason why = static_cast<Reason>(ph[3]);
                const uint32_t callee = hex_at(ph, 4);
                const size_t k = insn_of(ph);
                const Regs all_dirty = din_[k] | defs_[k], dirty = all_dirty & out_mask(why, callee, k);
                r += sync_texts(why == kCallee && callee ? regs_of(callee) : nullptr, &dirty).first;
                if (f_.poison) r += garbage(all_dirty - dirty - callers_own_, why == kCallee && callee ? regs_of(callee) : nullptr);
            }
        }
        // A function that touches no state (a lone blr) leaves its parameter unnamed.
        static constexpr std::string_view kParam = "(Cpu& c) {\n";
        if (const size_t p = r.find(kParam); p != std::string::npos) {
            const std::string_view rest = std::string_view(r).substr(p + kParam.size());
            if (!rest.contains("c.") && !rest.contains("(c")) r.replace(p, kParam.size(), "(Cpu&) {\n");
        }
        if (direct_.any() || direct_.floats_beside) only_used(r);
        return r;
    }
    static bool names(std::string_view s, std::string_view word) {
        for (size_t p = 0; (p = s.find(word, p)) != std::string_view::npos; p += word.size())
            if ((p == 0 || !word_char(s[p - 1])) && (p + word.size() == s.size() || !word_char(s[p + word.size()]))) return true;
        return false;
    }
    // The direct entries' definitions without the locals nothing names, and with the arguments nothing
    // names marked so (the generated code is compiled with our warnings in the game difftest).
    static void only_used(std::string& code) {
        static constexpr std::string_view kHead = "(::qilin::rt::Cpu& c";
        for (size_t p = 0; (p = code.find(kHead, p)) != std::string::npos; p += kHead.size()) {
            const size_t open = code.find(") {\n", p);
            if (open == std::string::npos) return;
            const size_t body = open + 4;
            size_t end = code.find("\n}\n", body - 1);
            for (size_t line = body; line < end && code.compare(line, 4, "    ") == 0;) {
                const size_t next = code.find('\n', line) + 1;
                const std::string_view text(code.data() + line, next - line);
                std::string_view name;
                if (text.starts_with("    uint32_t r") && text.contains(" = c.r[")) name = text.substr(13, text.find(' ', 13) - 13);
                else if (text.starts_with("    const Mem m{")) name = "m";
                if (!name.empty() && !names(std::string_view(code).substr(next, end - next), name)) {
                    end -= next - line;
                    code.erase(line, next - line);
                } else {
                    line = next;
                }
            }
            std::string unused;
            for (size_t a = p + kHead.size() - 1; a < open;) {  // "c, uint32_t r1, float f1"
                const size_t stop = std::min(code.find(',', a), open), from = code.rfind(' ', stop) + 1;
                const std::string name = code.substr(std::max(from, a), stop - std::max(from, a));
                if (!names(std::string_view(code).substr(body, end - body), name)) unused += std::format(" static_cast<void>({});", name);
                a = stop + 1;
            }
            if (!unused.empty()) code.insert(body, "   " + unused + "\n");
        }
    }

private:
    // The call of a function by its address: instruction k's, or (`last`) the one this function ends in.
    std::string call_text(uint32_t callee, size_t k, bool last) const {
        const DirectEntry e = direct_of(callee, k);
        std::string call = fn_name(callee) + (e.has_floats() ? "_f" : e.any() || e.floats_beside ? "_r" : "") + (e.leaf ? "i(c" : "(c");
        for (const auto& [local, field] : e.names()) call += ", " + local;
        for (unsigned n = 1; n <= 8; ++n)
            if (e.floats >> n & 1) call += ", " + half(n);
        call += ")";
        const std::string stack = (e.args & kSp.g) && !(callers_own_.g & kSp.g) ? " c.r[1] = r1;" : "";
        if (!last) {
            const Regs r = result_of(callee, k);
            if (r.f) return vec_ ? "q1 = ps::set_lo(q1, " + call + ");" + wrote(F0(1)) : "f1 = " + call + ";" + wrote(F0(1));
            return r.g ? "r3 = " + call + ";" : call + ";";
        }
        if (direct_.float_result) {  // (find_floats: only where the callee returns it too)
            if (stack.empty()) return "return " + call + ";";
            return "{ const float t = " + call + ";" + stack + " return t; }";
        }
        if (e.float_result) call = "c.ps0[1] = fp::to_d(" + call + ")";
        if (direct_.result) {
            if (e.result && stack.empty()) return "return " + call + ";";
            if (e.result) return "r3 = " + call + ";" + stack + " return r3;";
            // (One that takes r3 and doesn't return it can't write it: this function's still.)
            const bool ours = (e.args >> 3 & 1) && !(facts_of(callee)->may.g >> 3 & 1);
            return call + ";" + stack + (ours ? " return r3;" : " return c.r[3];");
        }
        if (e.result && ((*f_.exit_live).g >> 3 & 1)) return "c.r[3] = " + call + ";" + stack + " return;";
        return call + ";" + stack + " return;";
    }
    // fn_<address>_r where there is an _f: the floats from the Cpu, or the double version if one isn't a single.
    std::string checked_entry(const DirectEntry& ints) const {
        std::string s = direct_entry(name_, ints) + " {\n", same, bits, args, back;
        for (const auto& [local, field] : ints.names()) args += ", " + local, back += std::format("{} = {}; ", field, local);
        for (unsigned n = 1; n <= 8; ++n)
            if (direct_.floats >> n & 1) {
                s += std::format("    float f{} = 0.0f;\n", n), args += std::format(", f{}", n);
                same += std::format("{}int(fp::to_f_same(c.ps0[{}], f{}))", same.empty() ? "" : " & ", n, n);
                bits += std::format("{}int(fp::to_f_bits(c.ps0[{}], f{}))", bits.empty() ? "" : " & ", n, n);
            }
        if (!same.empty()) s += std::format("    if (!({})) [[unlikely]] {{ if (!({})) {{ {}{}_d(c); return{}; }} }}\n", same, bits, back, name_, ints.result ? " c.r[3]" : "");
        const std::string call = std::format("{}_f(c{})", name_, args);
        if (direct_.float_result) return s + std::format("    c.ps0[1] = fp::to_d({});\n    return{};\n}}\n", call, ints.result ? " c.r[3]" : "");
        return s + std::format("    {}{};\n}}\n", ints.result ? "return " : "", call);
    }
    // ... as it stands in a line until then, its arguments named.
    // A call through a register, with the registers written back before it and read again after it. Where it
    // nearly always goes to one function, that one is called by name; and if it is small, with its arguments
    // in hand, there is nothing to write back or read again (kSteady).
    std::string indirect_call(const std::string& to, uint32_t pc, bool always) {
        const uint32_t steady = f_.exit_live && f_.steady_call ? f_.steady_call(pc) : 0;
        const CalleeFacts* const facts = facts_of(steady);
        if (always) kind_[cur_] = kReadAll;
        if (!facts) return std::format("{} c.hooks->call(c, {}); {}", sync_out(kCallee), to, sync_in());
        const DirectEntry e = f_.direct(steady);
        const Regs changed = facts->may & f_.live_after[cur_];
        // (Its arguments all in hand, r3 all that is read of what it changes, and none of this function's floats read after it.)
        const bool in_hand = e.quiet && e.any() && !e.has_floats() && facts->uses - Regs{e.args, 0} == Regs{} && changed - kR3 == Regs{} &&
                             (e.result || changed == Regs{}) && !(single_ && (single_->need[cur_] || (single_->may[cur_] & f_.live_after[cur_].f)));
        if (!always || !in_hand)
            return std::format("{} if (({}) == {}) [[likely]] {{ {}(c); }} else {{ c.hooks->call(c, {}); }} {}", sync_out(kCallee), to, hex(steady),
                               fn_name(steady), to, sync_in());
        kind_[cur_] = kSteady;
        name_all(e);
        std::string call = fn_name(steady) + (e.leaf ? "_ri(c" : "_r(c");
        for (const auto& [local, field] : e.names()) call += ", " + local;
        return std::format("if (({}) == {}) [[likely]] {{ {}{}); }} else {{ {} c.hooks->call(c, {}); {} }}", to, hex(steady),
                           changed == Regs{} ? "" : "r3 = ", call, sync_out(kCallee), to, sync_in());
    }
    std::string onward(uint32_t callee) { return name_args(callee), std::format("@TL{:08X}#{}@", callee, cur_); }
    void name_args(uint32_t callee) {
        name_all(direct_of(callee, cur_));
    }
    void name_all(const DirectEntry& e) {
        for (unsigned n = 0; n < 32; ++n)
            if (e.args >> n & 1) R(n);
        if (e.args & DirectEntry::kLr) LR();
        if (e.result) R(3);
        for (unsigned n = 1; n <= 8; ++n)
            if ((e.floats >> n & 1) || (n == 1 && e.float_result)) fprs_.insert(n);
    }
    // A test's build (LiftInput::poison): the registers a way out leaves stale, as garbage, so that
    // one something does read gives a wrong result and not, by luck, a right one.
    std::string garbage(const Regs& stale, const RegSet* only) const {
        std::string s;
        for (unsigned n : gprs_)
            if (n != 1 && (stale.g >> n & 1) && (!only || (only->gpr >> n & 1))) s += std::format("c.r[{}] = 0xBAD0BAD{:X}u; ", n, n & 15);
        for (unsigned n : crs_)
            if ((stale.g >> (32 + n) & 1) && (!only || (only->other >> n & 1))) s += std::format("c.cr ^= {}; ", hex(5u << (28 - 4 * n)));
        if (!single_) {
            for (unsigned n : fprs_)
                if ((stale.f >> n & 1) && (!only || (only->fpr0 >> n & 1))) s += std::format("c.ps0[{}] = fp::from_bits(0x7FF4BAD0BAD0BAD0ull); ", n);
            for (unsigned n : ps1s_)
                if ((stale.f >> (32 + n) & 1) && (!only || (only->fpr1 >> n & 1))) s += std::format("c.ps1[{}] = fp::from_bits(0x7FF4BAD0BAD0BAD0ull); ", n);
        }
        if ((stale.g >> 41 & 1) && specials_.contains("ctr") && (!only || (only->other >> 9 & 1))) s += "c.ctr = 0xBAD0BAD0u; ";
        if ((stale.g >> 44 & 1) && specials_.contains("ca") && (!only || (only->other >> 12 & 1))) s += "c.xer_ca ^= 1u; ";
        return s;
    }
    // The condition of a bc/bclr/bcctr, after decrementing CTR if BO says so.
    std::string condition(const Insn& in, std::string& pre) {
        const unsigned bo = in.rd(), bi = in.ra();
        std::vector<std::string> parts;
        if (!(bo & 4)) {
            pre += std::format("{0} -= 1u; ", CTR());
            parts.push_back((bo & 2) ? "ctr == 0u" : "ctr != 0u");
        }
        if (!(bo & 0x10)) {
            const unsigned m = 8u >> (bi & 3);
            const std::string field = CR(bi >> 2);
            parts.push_back((bo & 8) ? std::format("({} & {}u)", field, m) : std::format("!({} & {}u)", field, m));
        }
        if (parts.empty()) return "true";
        std::string c = parts[0];
        for (size_t k = 1; k < parts.size(); ++k) c += " && " + parts[k];
        return c;
    }

    // A transfer to `target` that leaves the function: a tail call.
    bool tail_to(uint32_t target, std::string& out) {
        if (!f_.is_function || !f_.is_function(target)) {
            error_ = std::format("branch to {:08X}, which is neither in the function nor a function", target);
            return false;
        }
        callees_.insert(target);
        flow_[cur_].way = Flow::kTail, flow_[cur_].callee = target;
        out = std::format("{} {}", sync_out(kOnward, 0, target), onward(target));
        return true;
    }
    // A poll loop's back edge calls hooks->idle (idle.hpp).
    bool idle_loop(uint32_t pc, uint32_t target) const {
        if (!f_.pure_call) return false;
        return poll_loop(f_.insns, target, pc, f_.pure_call);
    }
    // Any other backward branch: a safe point when the runtime says one is due (cpu.hpp, g_poll_due).
    // The registers stay in the locals; the stack pointer goes back first if the function has it.
    std::string back_to(uint32_t pc, uint32_t target) {
        if (target > pc) return std::format("goto L_{:08X};", target);
        // (The call sits at the function's end, out of the loop's way: one block per back edge.)
        polls_ += std::format("P_{:08X}: @SP@poll_now(c); goto L_{:08X};\n", pc, target);
        return std::format("{{ if (poll_due()) [[unlikely]] goto P_{:08X}; goto L_{:08X}; }}", pc, target);
    }
    std::string idle_then(uint32_t target) {
        return std::format("{{ {} c.hooks->idle(c); {} goto L_{:08X}; }}", sync_out(), sync_all_in(), target);
    }

    std::string call_to(uint32_t target) {
        callees_.insert(target);
        flow_[cur_].way = Flow::kCall, flow_[cur_].callee = target;
        name_args(target);
        return std::format("{} @FN{:08X}#{}@ {}", sync_out(kCallee, 0, target), target, cur_, sync_in(target));
    }

    // A paired result: each half computed from the old values, then both written.
    bool pair(std::string& out, unsigned d, const std::string& v0, const std::string& v1) {
        if (vec_)
            out = std::format("    {} = ps::make({}, {});{}\n", Q(d), v0, v1, wrote(FP(d)));
        else if (single_)
            out = std::format("    {{ const float t0 = {}; const float t1 = {}; {} = t0; {} = t1;{} }}\n", v0, v1, F(d), P(d), wrote(FP(d)));
        else
            out = std::format("    {{ const double t0 = {}; const double t1 = {}; {} = t0; {} = t1; }}\n", v0, v1, F(d), P(d));
        return true;
    }

    // A single-precision result: both halves of the FPR (Broadway with paired singles on).
    bool fill(std::string& out, unsigned d, const std::string& value) {
        if (vec_)
            out = std::format("    {} = ps::splat({});{}\n", Q(d), value, wrote(FP(d)));
        else if (single_)
            out = std::format("    {{ const float t = {}; {} = t; {} = t;{} }}\n", value, F(d), P(d), wrote(FP(d)));
        else
            out = std::format("    {{ const double t = {}; {} = t; {} = t; }}\n", value, F(d), P(d));
        return true;
    }

    // Vector mode: a paired result, both halves from one vector expression of the old values.
    bool vpair(std::string& out, unsigned d, const std::string& v) {
        out = std::format("    {} = {};{}\n", Q(d), v, wrote(FP(d)));
        return true;
    }
    // ps0 alone (ps1 stays).
    std::string set_ps0(unsigned d, const std::string& v) {
        if (vec_) return std::format("{0} = ps::set_lo({0}, {1});", Q(d), v);
        return std::format("{} = {};", F(d), v);
    }

    // Single mode's floating point (cpu.hpp's fp::..._s). False: not one of its instructions.
    bool single_insn(const Insn& in, std::string& out) {
        const unsigned d = in.rd(), a = in.ra(), b = in.rb(), cr = in.rc_reg();
        auto line = [&](std::string s) { out = "    " + s + "\n"; };
        auto ea_d = [&]() { return a ? R(a) + plus(in.simm()) : std::format("{}u", static_cast<uint32_t>(in.simm())); };
        auto ea_x = [&]() { return std::format("{} + {}", RA0(a), R(b)); };
        auto op2 = [](const char* f, const std::string& x, const std::string& y) { return std::format("fp::{}({}, {})", f, x, y); };
        auto one = [&](unsigned dst, const std::string& v) { line(std::format("{}{}", set_ps0(dst, v), wrote(F0(dst)))); return true; };
        auto madd = [&](const std::string& x, const std::string& cv, const std::string& y, bool sub, bool neg) {
            return std::format("fp::{}madd_s({}, {}, {}, {})", neg ? "n" : "", x, cv, y, sub);
        };
        if (double_store(in.op) || double_load(in.op)) {
            const bool x = in.op == Op::stfdx || in.op == Op::stfdux || in.op == Op::lfdx || in.op == Op::lfdux;
            const bool u = in.op == Op::stfdu || in.op == Op::stfdux || in.op == Op::lfdu || in.op == Op::lfdux;
            const std::string ea = u ? (x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm())) : (x ? ea_x() : ea_d());
            const std::string update = u ? std::format(" {} = ea;", R(a)) : std::string();
            const uint64_t bit = F0(d);
            if (double_load(in.op)) {
                // The register is the Cpu's from here; fetched again as a float if it's read as one.
                // (sync_out only where there is a fetch: it notes the "written" flags it reads.)
                const std::string again = single_->need[cur_] ? fetch(single_->need[cur_], sync_out(kEverything, bit)) : std::string();
                if (const auto to = converted_.find(cur_); to != converted_.end())
                    line(to->second.empty() ? std::format("{{{}{} }}", wrote(bit, false), again) : std::format("{{ {}{}{} }}", to->second, wrote(bit, false), again));
                else if (const std::string words = forwarded(); !words.empty())
                    line(std::format("{{ c.ps0[{}] = fp::from_bits({});{}{} }}", d, words, wrote(bit, false), again));
                else if (const auto fixed = small_constant(in, 8))
                    line(std::format("{{ c.ps0[{}] = fp::from_bits(0x{:X}ull);{}{} }}", d, *fixed, wrote(bit, false), again));
                else
                    line(std::format("{{ const uint32_t ea = {}; c.ps0[{}] = readf64(m, ea);{}{}{} }}", ea, d, update,
                                     wrote(bit, false), again));
                return true;
            }
            // Ours if we wrote it (a flag says, where only some paths did), else the Cpu's.
            std::string value = std::format("c.ps0[{}]", d);
            if (single_->must[cur_] & bit) value = as_double(d);
            else if (single_->may[cur_] & bit) flags_read_ |= bit, value = std::format("((written & 0x{:X}ull) ? {} : c.ps0[{}])", bit, as_double(d), d);
            line(std::format("{{ const uint32_t ea = {}; writef64(m, ea, {});{} }}", ea, value, update));
            return true;
        }
        // A store taking a half as the register stands (SingleInfo::store_cpu): its double, from
        // our float where this run wrote it, else from the Cpu, through double mode's store.
        if (const uint64_t cpu = single_->store_cpu[cur_]) {
            auto dv = [&](unsigned h) {
                const uint64_t bit = uint64_t{1} << h;
                const std::string theirs = std::format("c.ps{}[{}]", h < 32 ? 0 : 1, h & 31);
                if ((cpu & bit) && !(single_->may[cur_] & bit)) return theirs;  // (naming no float: none is declared)
                const std::string ours = as_double(h);
                if (!(cpu & bit)) return ours;
                flags_read_ |= bit;
                return std::format("((written & 0x{:X}ull) ? {} : {})", bit, ours, theirs);
            };
            const bool x = in.op == Op::stfsx || in.op == Op::stfsux || in.op == Op::psq_stx || in.op == Op::psq_stux;
            const bool u = in.op == Op::stfsu || in.op == Op::stfsux || in.op == Op::psq_stu || in.op == Op::psq_stux;
            std::string ea, s;
            if (in.op == Op::stfs || in.op == Op::stfsx || in.op == Op::stfsu || in.op == Op::stfsux) {
                ea = u ? (x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm())) : (x ? ea_x() : ea_d());
                s = std::format("writef32(m, ea, fp::to_f({}));", dv(d));
            } else {
                const unsigned i = x ? in.psqx_i() : in.psq_i(), w = x ? in.psqx_w() : in.psq_w();
                const std::string base = u ? R(a) : RA0(a);
                ea = x ? (base == "0u" ? R(b) : std::format("{} + {}", base, R(b)))
                       : (base == "0u" ? std::format("{}u", static_cast<uint32_t>(in.psq_d())) : base + plus(in.psq_d()));
                s = std::format("psq_store(m, ea, {}, {}, {}, {}, {});", i, GQR(i), w != 0, dv(d), w ? std::string("0.0") : dv(32 + d));
            }
            line(std::format("{{ const uint32_t ea = {}; {}{} }}", ea, s, u ? std::format(" {} = ea;", R(a)) : ""));
            return true;
        }
        switch (in.op) {
        case Op::fadds: return fill(out, d, op2("add_s", F(a), F(b)));
        case Op::fsubs: return fill(out, d, op2("sub_s", F(a), F(b)));
        case Op::fmuls: return fill(out, d, op2("mul_s", F(a), F(cr)));
        case Op::fdivs: return fill(out, d, op2("div_s", F(a), F(b)));
        case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs:
            return fill(out, d, madd(F(a), F(cr), F(b), in.op == Op::fmsubs || in.op == Op::fnmsubs, in.op == Op::fnmadds || in.op == Op::fnmsubs));
        case Op::frsp: return fill(out, d, std::format("fp::single_s({})", F(b)));
        case Op::fres: return fill(out, d, std::format("fp::res_s({})", F(b)));
        case Op::fmr: return d == b ? (line("/* fmr to itself */"), true) : one(d, F(b));
        case Op::fneg: return one(d, std::format("fp::neg_s({})", F(b)));
        case Op::fabs: return one(d, std::format("fp::abs_s({})", F(b)));
        case Op::fnabs: return one(d, std::format("fp::nabs_s({})", F(b)));
        case Op::fsel: return one(d, std::format("{} >= -0.0f ? {} : {}", F(a), F(cr), F(b)));
        case Op::fcmpu: case Op::fcmpo: case Op::ps_cmpu0: case Op::ps_cmpo0:
            line(std::format("{} = fp::compare_s({}, {});", CR(in.crfd()), F(a), F(b)));
            return true;
        case Op::ps_cmpu1: case Op::ps_cmpo1: line(std::format("{} = fp::compare_s({}, {});", CR(in.crfd()), P(a), P(b))); return true;
        case Op::lfs: return fill(out, d, std::format("readf32(m, {})", ea_d()));
        case Op::lfsx: return fill(out, d, std::format("readf32(m, {})", ea_x()));
        case Op::lfsu: case Op::lfsux: {
            const std::string ea = in.op == Op::lfsux ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            if (vec_)
                line(std::format("{{ const uint32_t ea = {}; {} = ps::splat(readf32(m, ea)); {} = ea;{} }}", ea, Q(d), R(a), wrote(FP(d))));
            else
                line(std::format("{{ const uint32_t ea = {}; const float t = readf32(m, ea); {} = t; {} = t; {} = ea;{} }}", ea, F(d), P(d), R(a),
                                 wrote(FP(d))));
            return true;
        }
        case Op::stfs: line(std::format("writef32(m, {}, {});", ea_d(), F(d))); return true;
        case Op::stfsx: line(std::format("writef32(m, {}, {});", ea_x(), F(d))); return true;
        case Op::stfsu: case Op::stfsux: {
            const std::string ea = in.op == Op::stfsux ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            line(std::format("{{ const uint32_t ea = {}; writef32(m, ea, {}); {} = ea; }}", ea, F(d), R(a)));
            return true;
        }
        case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux:
        case Op::psq_st: case Op::psq_stu: case Op::psq_stx: case Op::psq_stux: {
            const bool x = in.op == Op::psq_lx || in.op == Op::psq_lux || in.op == Op::psq_stx || in.op == Op::psq_stux;
            const bool u = in.op == Op::psq_lu || in.op == Op::psq_lux || in.op == Op::psq_stu || in.op == Op::psq_stux;
            const bool load = in.op == Op::psq_l || in.op == Op::psq_lu || in.op == Op::psq_lx || in.op == Op::psq_lux;
            const unsigned i = x ? in.psqx_i() : in.psq_i(), w = x ? in.psqx_w() : in.psq_w();
            const std::string base = u ? R(a) : RA0(a);
            const std::string ea = x ? (base == "0u" ? R(b) : std::format("{} + {}", base, R(b)))
                                     : (base == "0u" ? std::format("{}u", static_cast<uint32_t>(in.psq_d())) : base + plus(in.psq_d()));
            std::string s = std::format("{{ const uint32_t ea = {}; ", ea);
            const uint64_t stored = w ? F0(d) : FP(d);
            const char* flushed = !load && (single_->flushed[cur_] & stored) == stored ? ", true" : "";
            if (vec_)
                s += load ? std::format("psq_load_v(m, ea, {}, {}, {}, {});{}", i, GQR(i), w != 0, Q(d), wrote(FP(d)))
                          : std::format("psq_store_v(m, ea, {}, {}, {}, {}{});", i, GQR(i), w != 0, Q(d), flushed);
            else
                s += load ? std::format("psq_load_s(m, ea, {}, {}, {}, {}, {});{}", i, GQR(i), w != 0, F(d), P(d), wrote(FP(d)))
                          : std::format("psq_store_s(m, ea, {}, {}, {}, {}, {}{});", i, GQR(i), w != 0, F(d), w ? std::string("0.0f") : P(d), flushed);
            if (u) s += std::format(" {} = ea;", R(a));
            line(s + " }");
            return true;
        }
        default: break;
        }
        if (vec_) {
            const bool sub = in.op == Op::ps_msub || in.op == Op::ps_nmsub, neg = in.op == Op::ps_nmadd || in.op == Op::ps_nmsub;
            auto vop = [&](const char* f, const std::string& x, const std::string& y) { return std::format("ps::{}({}, {})", f, x, y); };
            switch (in.op) {
            case Op::ps_add: return vpair(out, d, vop("add", Q(a), Q(b)));
            case Op::ps_sub: return vpair(out, d, vop("sub", Q(a), Q(b)));
            case Op::ps_div: return vpair(out, d, vop("div", Q(a), Q(b)));
            case Op::ps_mul: return vpair(out, d, vop("mul", Q(a), Q(cr)));
            case Op::ps_muls0: return vpair(out, d, vop("mul", Q(a), std::format("ps::dup_lo({})", Q(cr))));
            case Op::ps_muls1: return vpair(out, d, vop("mul", Q(a), std::format("ps::dup_hi({})", Q(cr))));
            case Op::ps_madd: case Op::ps_msub: case Op::ps_nmadd: case Op::ps_nmsub: case Op::ps_madds0: case Op::ps_madds1: {
                const std::string c = in.op == Op::ps_madds0 ? std::format("ps::dup_lo({})", Q(cr))
                                    : in.op == Op::ps_madds1 ? std::format("ps::dup_hi({})", Q(cr)) : Q(cr);
                return vpair(out, d, std::format("ps::{}madd({}, {}, {}, {})", neg ? "n" : "", Q(a), c, Q(b), sub));
            }
            case Op::ps_sum0: return vpair(out, d, std::format("ps::sum0({}, {}, {})", Q(a), Q(b), Q(cr)));
            case Op::ps_sum1: return vpair(out, d, std::format("ps::sum1({}, {}, {})", Q(a), Q(b), Q(cr)));
            case Op::ps_merge00: return vpair(out, d, vop("merge00", Q(a), Q(b)));
            case Op::ps_merge01: return vpair(out, d, vop("merge01", Q(a), Q(b)));
            case Op::ps_merge10: return vpair(out, d, vop("merge10", Q(a), Q(b)));
            case Op::ps_merge11: return vpair(out, d, vop("merge11", Q(a), Q(b)));
            case Op::ps_mr: return d == b ? (line("/* ps_mr to itself */" + wrote(FP(d))), true) : vpair(out, d, Q(b));
            case Op::ps_neg: return vpair(out, d, std::format("ps::neg({})", Q(b)));
            case Op::ps_abs: return vpair(out, d, std::format("ps::abs({})", Q(b)));
            case Op::ps_nabs: return vpair(out, d, std::format("ps::nabs({})", Q(b)));
            case Op::ps_sel: return vpair(out, d, std::format("ps::sel({}, {}, {})", Q(a), Q(cr), Q(b)));
            case Op::ps_res: return vpair(out, d, std::format("ps::res({})", Q(b)));
            case Op::ps_rsqrte: return vpair(out, d, std::format("ps::rsqrte({})", Q(b)));
            default: return false;
            }
        }
        switch (in.op) {
        case Op::ps_add: return pair(out, d, op2("add_s", F(a), F(b)), op2("add_s", P(a), P(b)));
        case Op::ps_sub: return pair(out, d, op2("sub_s", F(a), F(b)), op2("sub_s", P(a), P(b)));
        case Op::ps_div: return pair(out, d, op2("div_s", F(a), F(b)), op2("div_s", P(a), P(b)));
        case Op::ps_mul: return pair(out, d, op2("mul_s", F(a), F(cr)), op2("mul_s", P(a), P(cr)));
        case Op::ps_muls0: return pair(out, d, op2("mul_s", F(a), F(cr)), op2("mul_s", P(a), F(cr)));
        case Op::ps_muls1: return pair(out, d, op2("mul_s", F(a), P(cr)), op2("mul_s", P(a), P(cr)));
        case Op::ps_madd: case Op::ps_msub: case Op::ps_nmadd: case Op::ps_nmsub: case Op::ps_madds0: case Op::ps_madds1: {
            const bool sub = in.op == Op::ps_msub || in.op == Op::ps_nmsub, neg = in.op == Op::ps_nmadd || in.op == Op::ps_nmsub;
            const std::string c0 = in.op == Op::ps_madds1 ? P(cr) : F(cr), c1 = in.op == Op::ps_madds0 ? F(cr) : P(cr);
            return pair(out, d, madd(F(a), c0, F(b), sub, neg), madd(P(a), c1, P(b), sub, neg));
        }
        case Op::ps_sum0: return pair(out, d, op2("add_s", F(a), P(b)), std::format("fp::single_s({})", P(cr)));
        case Op::ps_sum1: return pair(out, d, std::format("fp::single_s({})", F(cr)), op2("add_s", F(a), P(b)));
        case Op::ps_merge00: return pair(out, d, F(a), F(b));
        case Op::ps_merge01: return pair(out, d, F(a), P(b));
        case Op::ps_merge10: return pair(out, d, P(a), F(b));
        case Op::ps_merge11: return pair(out, d, P(a), P(b));
        case Op::ps_mr: return pair(out, d, F(b), P(b));
        case Op::ps_neg: return pair(out, d, std::format("fp::neg_s({})", F(b)), std::format("fp::neg_s({})", P(b)));
        case Op::ps_abs: return pair(out, d, std::format("fp::abs_s({})", F(b)), std::format("fp::abs_s({})", P(b)));
        case Op::ps_nabs: return pair(out, d, std::format("fp::nabs_s({})", F(b)), std::format("fp::nabs_s({})", P(b)));
        case Op::ps_sel:
            return pair(out, d, std::format("{} >= -0.0f ? {} : {}", F(a), F(cr), F(b)), std::format("{} >= -0.0f ? {} : {}", P(a), P(cr), P(b)));
        case Op::ps_res: return pair(out, d, std::format("fp::res_s({})", F(b)), std::format("fp::res_s({})", P(b)));
        case Op::ps_rsqrte: return pair(out, d, std::format("fp::rsqrte_s({})", F(b)), std::format("fp::rsqrte_s({})", P(b)));
        default: return false;
        }
    }

    // Single mode: an instruction that reads a double in the Cpu, or makes one (SingleInfo::cpu),
    // lifted with the double helpers as double mode lifts it. A float operand is read as its
    // double; a single result goes to a float (that double's float, which loses nothing); a
    // double result goes to the Cpu's register.
    bool mixed() const { return single_->mixed[cur_]; }
    bool mixed_insn(const Insn& in, std::string& out) {
        const unsigned d = in.rd(), a = in.ra(), b = in.rb(), cr = in.rc_reg();
        const uint64_t cpu = single_->cpu[cur_];
        auto line = [&](std::string s) { out = "    " + s + "\n"; return true; };
        auto v = [&](unsigned n) { return (cpu & F0(n)) ? std::format("c.ps0[{}]", n) : as_double(n); };
        auto vp = [&](unsigned n) { return as_double(32 + n); };  // (only a ps0 is ever a double in the Cpu)
        const bool x = in.op == Op::stfsx || in.op == Op::stfsux || in.op == Op::stfiwx;
        const bool u = in.op == Op::stfsu || in.op == Op::stfsux;
        auto mem = [&](const std::string& s) {
            const std::string ea = u ? (x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm()))
                                     : x ? std::format("{} + {}", RA0(a), R(b))
                                         : a ? R(a) + plus(in.simm()) : std::format("{}u", static_cast<uint32_t>(in.simm()));
            return line(std::format("{{ const uint32_t ea = {}; {}{} }}", ea, s, u ? std::format(" {} = ea;", R(a)) : ""));
        };
        // A double result: ps0 in the Cpu.
        auto dbl = [&](const std::string& value) { return line(std::format("c.ps0[{}] = {};{}", d, value, wrote(F0(d), false))); };
        // A single-precision result, both halves: floats.
        auto sgl = [&](const std::string& value) {
            if (vec_) return line(std::format("{} = ps::splat(fp::to_f({}));{}", Q(d), value, wrote(FP(d))));
            return line(std::format("{{ const float t = fp::to_f({}); {} = t; {} = t;{} }}", value, F(d), P(d), wrote(FP(d))));
        };
        // The same for a double rounded to single precision (fp::single's): to_f(single(value)) in one.
        auto rounded = [&](const std::string& value) {
            if (vec_) return line(std::format("{} = ps::splat(fp::single_to_f({}));{}", Q(d), value, wrote(FP(d))));
            return line(std::format("{{ const float t = fp::single_to_f({}); {} = t; {} = t;{} }}", value, F(d), P(d), wrote(FP(d))));
        };
        auto arith = [&](const char* f, const std::string& left, const std::string& right) {
            if (vec_) return line(std::format("{} = ps::splat(fp::{}_to_f({}, {}));{}", Q(d), f, left, right, wrote(FP(d))));
            return line(std::format("{{ const float t = fp::{}_to_f({}, {}); {} = t; {} = t;{} }}", f, left, right, F(d), P(d), wrote(FP(d))));
        };
        auto madd = [&](bool single) {
            const bool sub = in.op == Op::fmsub || in.op == Op::fnmsub || in.op == Op::fmsubs || in.op == Op::fnmsubs;
            const bool neg = in.op == Op::fnmadd || in.op == Op::fnmsub || in.op == Op::fnmadds || in.op == Op::fnmsubs;
            const std::string r = single ? std::format("fp::single(fp::madd_single({}, {}, {}, {}))", v(a), v(cr), v(b), sub)
                                         : std::format("fp::flush(fp::madd({}, {}, {}, {}))", v(a), v(cr), v(b), sub);
            return neg ? "fp::neg_unless_nan(" + r + ")" : r;
        };
        switch (in.op) {
        case Op::fadd: return dbl(std::format("fp::flush(fp::add({}, {}))", v(a), v(b)));
        case Op::fsub:
            if (const std::string n = conversion("double"); !n.empty()) return dbl(n);
            return dbl(std::format("fp::flush(fp::sub({}, {}))", v(a), v(b)));
        case Op::fmul: return dbl(std::format("fp::flush(fp::mul({}, {}))", v(a), v(cr)));
        case Op::fdiv: return dbl(std::format("fp::flush(fp::div({}, {}))", v(a), v(b)));
        case Op::fmadd: case Op::fmsub: case Op::fnmadd: case Op::fnmsub: return dbl(madd(false));
        case Op::fadds: return arith("add", v(a), v(b));
        case Op::fsubs:
            if (const std::string n = conversion("float"); !n.empty()) {
                if (vec_) return line(std::format("{} = ps::splat({});{}", Q(d), n, wrote(FP(d))));
                return line(std::format("{{ const float t = {}; {} = t; {} = t;{} }}", n, F(d), P(d), wrote(FP(d))));
            }
            return arith("sub", v(a), v(b));
        case Op::fmuls:
            // (A float has 24 bits: rounding it to 25 is nothing.)
            return arith("mul", v(a), (cpu & F0(cr)) ? std::format("fp::round25({})", v(cr)) : v(cr));
        case Op::fdivs: return arith("div", v(a), v(b));
        case Op::fmadds: case Op::fmsubs: return rounded(std::format("fp::madd_single({}, {}, {}, {})", v(a), v(cr), v(b), in.op == Op::fmsubs));
        case Op::fnmadds: case Op::fnmsubs: return sgl(madd(true));
        case Op::frsp: return rounded(v(b));
        case Op::fres:  // (of a double in the Cpu, the analysis made it a resume point: see analyse_single)
            return line(std::format("{{ const double r = fp::estimate_reciprocal({}); float t; if (!fp::to_f_exact(r, t)) [[unlikely]] {{ {}c.ps0[{}] = r; "
                                    "c.ps1[{}] = r; {}; @RC@ }} {} }}",
                                    v(b), sync_out(), d, d, twin(single_->resume[cur_]),
                                    vec_ ? std::format("{} = ps::splat(t);{}", Q(d), wrote(FP(d))) : std::format("{} = t; {} = t;{}", F(d), P(d), wrote(FP(d)))));
        case Op::frsqrte: return dbl(std::format("fp::estimate_rsqrt({})", v(b)));
        case Op::fctiw: return dbl(std::format("fp::to_int({}, false)", v(b)));
        case Op::fctiwz: return dbl(std::format("fp::to_int({}, true)", v(b)));
        // A move of a double in the Cpu (the analysis made it one).
        case Op::fmr: return d == b ? line("/* fmr to itself */") : dbl(v(b));
        case Op::fneg: return dbl(std::format("fp::from_bits(fp::bits({}) ^ fp::kSign)", v(b)));
        case Op::fabs: return dbl(std::format("fp::from_bits(fp::bits({}) & ~fp::kSign)", v(b)));
        case Op::fnabs: return dbl(std::format("fp::from_bits(fp::bits({}) | fp::kSign)", v(b)));
        case Op::fsel:  // (choosing between two doubles, or between two floats on a double)
            if (cpu & (F0(b) | F0(cr))) return dbl(std::format("{} >= -0.0 ? {} : {}", v(a), v(cr), v(b)));
            return line(std::format("{}{}", set_ps0(d, std::format("{} >= -0.0 ? {} : {}", v(a), F(cr), F(b))), wrote(F0(d))));
        case Op::fcmpu: case Op::fcmpo: case Op::ps_cmpu0: case Op::ps_cmpo0:
            return line(std::format("{} = fp::compare({}, {});", CR(in.crfd()), v(a), v(b)));
        case Op::ps_cmpu1: case Op::ps_cmpo1: return line(std::format("{} = fp::compare({}, {});", CR(in.crfd()), vp(a), vp(b)));
        case Op::stfs: case Op::stfsx: case Op::stfsu: case Op::stfsux: return mem(std::format("writef32(m, ea, fp::to_f({}));", v(d)));
        case Op::stfiwx: return mem(std::format("write32(m, ea, static_cast<uint32_t>(fp::bits({})));", v(d)));
        default:
            error_ = std::format("single mode: {} with a double in the Cpu", ppc::spec(in.op).name);
            return false;
        }
    }

    // The bits of mfcr's word that anything looks at. A compiler turns a comparison into a number
    // with mfcr and one rlwinm that takes the bit out, and the word's register is written again
    // straight after: then the other fields needn't be gathered (nor kept, by everything before).
    uint32_t mfcr_wanted() const {
        const unsigned d = f_.insns[cur_].second.rd();
        uint32_t wanted = 0;
        for (size_t k = cur_ + 1; k < f_.insns.size() && k < cur_ + 12; ++k) {
            const auto& [a, in] = f_.insns[k];
            if (a != f_.insns[k - 1].first + 4 || labels_.contains(a)) break;
            RegEffects e;
            if (in.op == Op::rlwinm && in.rd() == d) {
                const uint32_t m = rot_mask(in.mb(), in.me());
                wanted |= std::rotr(m, static_cast<int>(in.rb()));
                if (in.ra() == d) return wanted ? wanted : 0xFFFFFFFFu;
            } else if (const auto& spec = ppc::spec(in.op); (spec.flags & (ppc::kFloat | ppc::kPaired)) &&
                       (!(spec.flags & (ppc::kLoad | ppc::kStore)) || (in.ra() != d && (!std::string_view(spec.name).ends_with('x') || in.rb() != d)))) {
                continue;  // (an epilogue's loads of the FPRs it saved)
            } else if (!simple_effects(in, e) || (e.reads >> d & 1)) {
                break;
            } else if (e.writes >> d & 1) {
                return wanted ? wanted : 0xFFFFFFFFu;
            }
        }
        return 0xFFFFFFFFu;
    }

    std::string trap(uint32_t pc, const char* why) {
        return std::format("{} c.hooks->trap(c, {}, \"{}\");", sync_out(), hex(pc), why);
    }

    bool insn(uint32_t pc, const Insn& in, std::string& out) {
        if (single_ && mixed()) return mixed_insn(in, out);
        if (single_ && single_insn(in, out)) return true;
        const unsigned d = in.rd(), a = in.ra(), b = in.rb();
        const bool record_form = (ppc::spec(in.op).flags & ppc::kRc) && in.rc();
        auto line = [&](std::string s) { out = "    " + s + "\n"; };
        // The result register, then the record form on it.
        auto arith = [&](unsigned dst, std::string expr) {
            std::string s = std::format("{} = {};", R(dst), expr);
            if (record_form) s += std::format(" {} = record(r{}, {});", CR(0), dst, SO());
            line(s);
        };
        auto ea_d = [&]() { return a ? R(a) + plus(in.simm()) : std::format("{}u", static_cast<uint32_t>(in.simm())); };
        auto ea_x = [&]() { return std::format("{} + {}", RA0(a), R(b)); };
        switch (in.op) {
        // ---------------------------------------------------------------- integer arithmetic
        case Op::addi: arith(d, a ? R(a) + plus(in.simm()) : std::format("{}u", static_cast<uint32_t>(in.simm()))); return true;
        case Op::addis: arith(d, std::format("{} + {}u", RA0(a), static_cast<uint32_t>(in.simm()) << 16)); return true;
        case Op::add: arith(d, std::format("{} + {}", R(a), R(b))); return true;
        case Op::subf: arith(d, std::format("{} - {}", R(b), R(a))); return true;
        case Op::neg: arith(d, std::format("0u - {}", R(a))); return true;
        case Op::addic: arith(d, std::format("add_carry({}, {}u, 0u, {})", R(a), static_cast<uint32_t>(in.simm()), CA())); return true;
        case Op::addic_rc:
            line(std::format("{0} = add_carry({1}, {2}u, 0u, {3}); {4} = record({0}, {5});", R(d), R(a),
                             static_cast<uint32_t>(in.simm()), CA(), CR(0), SO()));
            return true;
        case Op::addc: arith(d, std::format("add_carry({}, {}, 0u, {})", R(a), R(b), CA())); return true;
        case Op::adde: arith(d, std::format("add_carry({}, {}, {}, {})", R(a), R(b), CA(), CA())); return true;
        case Op::addme: arith(d, std::format("add_carry({}, 0xFFFFFFFFu, {}, {})", R(a), CA(), CA())); return true;
        case Op::addze: arith(d, std::format("add_carry({}, 0u, {}, {})", R(a), CA(), CA())); return true;
        case Op::subfc: arith(d, std::format("add_carry(~{}, {}, 1u, {})", R(a), R(b), CA())); return true;
        case Op::subfe: arith(d, std::format("add_carry(~{}, {}, {}, {})", R(a), R(b), CA(), CA())); return true;
        case Op::subfic: arith(d, std::format("add_carry(~{}, {}u, 1u, {})", R(a), static_cast<uint32_t>(in.simm()), CA())); return true;
        case Op::subfme: arith(d, std::format("add_carry(~{}, 0xFFFFFFFFu, {}, {})", R(a), CA(), CA())); return true;
        case Op::subfze: arith(d, std::format("add_carry(~{}, 0u, {}, {})", R(a), CA(), CA())); return true;
        case Op::mulli: arith(d, std::format("{} * {}u", R(a), static_cast<uint32_t>(in.simm()))); return true;
        case Op::mullw: arith(d, std::format("{} * {}", R(a), R(b))); return true;
        case Op::mulhw: arith(d, std::format("mulhw({}, {})", R(a), R(b))); return true;
        case Op::mulhwu: arith(d, std::format("mulhwu({}, {})", R(a), R(b))); return true;
        case Op::divw: arith(d, std::format("divw({}, {})", R(a), R(b))); return true;
        case Op::divwu: arith(d, std::format("divwu({}, {})", R(a), R(b))); return true;
        // ---------------------------------------------------------------- compare
        case Op::cmp: line(std::format("{} = compare_signed(static_cast<int32_t>({}), static_cast<int32_t>({}), {});", CR(in.crfd()), R(a), R(b), SO())); return true;
        case Op::cmpl: line(std::format("{} = compare_unsigned({}, {}, {});", CR(in.crfd()), R(a), R(b), SO())); return true;
        case Op::cmpi: line(std::format("{} = compare_signed(static_cast<int32_t>({}), {}, {});", CR(in.crfd()), R(a), in.simm(), SO())); return true;
        case Op::cmpli: line(std::format("{} = compare_unsigned({}, {}u, {});", CR(in.crfd()), R(a), in.uimm(), SO())); return true;
        // ---------------------------------------------------------------- logical (rA = op(rS, ...))
        case Op::and_: arith(a, std::format("{} & {}", R(d), R(b))); return true;
        case Op::andc: arith(a, std::format("{} & ~{}", R(d), R(b))); return true;
        case Op::or_:
            if (a == d && b == d && !in.rc()) return true;
            arith(a, std::format("{} | {}", R(d), R(b))); return true;
        case Op::orc: arith(a, std::format("{} | ~{}", R(d), R(b))); return true;
        case Op::xor_: arith(a, std::format("{} ^ {}", R(d), R(b))); return true;
        case Op::nor: arith(a, std::format("~({} | {})", R(d), R(b))); return true;
        case Op::nand: arith(a, std::format("~({} & {})", R(d), R(b))); return true;
        case Op::eqv: arith(a, std::format("~({} ^ {})", R(d), R(b))); return true;
        case Op::andi_rc: line(std::format("{0} = {1} & {2}u; {3} = record({0}, {4});", R(a), R(d), in.uimm(), CR(0), SO())); return true;
        case Op::andis_rc: line(std::format("{0} = {1} & {2}u; {3} = record({0}, {4});", R(a), R(d), in.uimm() << 16, CR(0), SO())); return true;
        case Op::ori:
            if (a == d && in.uimm() == 0) return true;  // (nop: it doesn't read the register)
            arith(a, std::format("{} | {}u", R(d), in.uimm())); return true;
        case Op::oris: arith(a, std::format("{} | {}u", R(d), in.uimm() << 16)); return true;
        case Op::xori: arith(a, std::format("{} ^ {}u", R(d), in.uimm())); return true;
        case Op::xoris: arith(a, std::format("{} ^ {}u", R(d), in.uimm() << 16)); return true;
        case Op::cntlzw: arith(a, std::format("static_cast<uint32_t>(std::countl_zero({}))", R(d))); return true;
        case Op::extsb: arith(a, std::format("static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>({})))", R(d))); return true;
        case Op::extsh: arith(a, std::format("static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>({})))", R(d))); return true;
        // ---------------------------------------------------------------- rotate and shift
        case Op::rlwinm: arith(a, rotated(R(d), b, rot_mask(in.mb(), in.me()))); return true;
        case Op::rlwnm: {
            const uint32_t m = rot_mask(in.mb(), in.me());
            const std::string v = std::format("rotl32({}, {})", R(d), R(b));
            arith(a, m == 0xFFFFFFFFu ? v : std::format("{} & {}", v, hex(m)));
            return true;
        }
        case Op::rlwimi: {
            const uint32_t m = rot_mask(in.mb(), in.me());
            arith(a, std::format("({}) | ({} & {})", rotated(R(d), b, m), R(a), hex(~m)));
            return true;
        }
        case Op::slw: arith(a, std::format("slw({}, {})", R(d), R(b))); return true;
        case Op::srw: arith(a, std::format("srw({}, {})", R(d), R(b))); return true;
        case Op::sraw: arith(a, std::format("sraw({}, {}, {})", R(d), R(b), CA())); return true;
        case Op::srawi: arith(a, std::format("sraw({}, {}u, {})", R(d), b, CA())); return true;
        // ---------------------------------------------------------------- loads and stores
        case Op::lbz: arith(d, std::format("read8(m, {})", ea_d())); return true;
        case Op::lhz: arith(d, std::format("read16(m, {})", ea_d())); return true;
        case Op::lha: arith(d, std::format("static_cast<uint32_t>(static_cast<int16_t>(read16(m, {})))", ea_d())); return true;
        case Op::lwz: arith(d, std::format("read32(m, {})", ea_d())); return true;
        case Op::lbzx: arith(d, std::format("read8(m, {})", ea_x())); return true;
        case Op::lhzx: arith(d, std::format("read16(m, {})", ea_x())); return true;
        case Op::lhax: arith(d, std::format("static_cast<uint32_t>(static_cast<int16_t>(read16(m, {})))", ea_x())); return true;
        case Op::lwzx: arith(d, std::format("read32(m, {})", ea_x())); return true;
        case Op::lhbrx: arith(d, std::format("std::byteswap(static_cast<uint16_t>(read16(m, {})))", ea_x())); return true;
        case Op::lwbrx: arith(d, std::format("std::byteswap(read32(m, {}))", ea_x())); return true;
        case Op::lbzu: case Op::lhzu: case Op::lhau: case Op::lwzu:
        case Op::lbzux: case Op::lhzux: case Op::lhaux: case Op::lwzux: {
            const bool x = in.op == Op::lbzux || in.op == Op::lhzux || in.op == Op::lhaux || in.op == Op::lwzux;
            const std::string ea = x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            std::string load;
            switch (in.op) {
            case Op::lbzu: case Op::lbzux: load = "read8(m, ea)"; break;
            case Op::lhzu: case Op::lhzux: load = "read16(m, ea)"; break;
            case Op::lhau: case Op::lhaux: load = "static_cast<uint32_t>(static_cast<int16_t>(read16(m, ea)))"; break;
            default: load = "read32(m, ea)"; break;
            }
            line(std::format("{{ const uint32_t ea = {}; {} = {}; {} = ea; }}", ea, R(d), load, R(a)));
            return true;
        }
        case Op::stb: line(std::format("write8(m, {}, {});", ea_d(), R(d))); return true;
        case Op::sth: line(std::format("write16(m, {}, {});", ea_d(), R(d))); return true;
        case Op::stw: line(std::format("write32(m, {}, {});", ea_d(), R(d))); return true;
        case Op::stbx: line(std::format("write8(m, {}, {});", ea_x(), R(d))); return true;
        case Op::sthx: line(std::format("write16(m, {}, {});", ea_x(), R(d))); return true;
        case Op::stwx: line(std::format("write32(m, {}, {});", ea_x(), R(d))); return true;
        case Op::sthbrx: line(std::format("write16(m, {}, std::byteswap(static_cast<uint16_t>({})));", ea_x(), R(d))); return true;
        case Op::stwbrx: line(std::format("write32(m, {}, std::byteswap({}));", ea_x(), R(d))); return true;
        case Op::stbu: case Op::sthu: case Op::stwu: case Op::stbux: case Op::sthux: case Op::stwux: {
            const bool x = in.op == Op::stbux || in.op == Op::sthux || in.op == Op::stwux;
            const std::string ea = x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            const char* w = (in.op == Op::stbu || in.op == Op::stbux) ? "write8" : (in.op == Op::sthu || in.op == Op::sthux) ? "write16" : "write32";
            line(std::format("{{ const uint32_t ea = {}; {}(m, ea, {}); {} = ea; }}", ea, w, R(d), R(a)));
            return true;
        }
        // One check for all the words (cpu.hpp, is_slow_n); the slow way goes through the Cpu's registers.
        case Op::lmw: case Op::stmw: {
            const bool load = in.op == Op::lmw;
            std::string fast, slow;
            for (unsigned r = d; r < 32; ++r) {
                fast += load ? std::format(" {} = get32(m, ea + {}u);", R(r), 4 * (r - d)) : std::format(" put32(m, ea + {}u, {});", 4 * (r - d), R(r));
                slow += load ? std::format(" {0} = c.r[{1}];", R(r), r) : std::format(" c.r[{1}] = {0};", R(r), r);
            }
            slow = load ? std::format(" load_words_slow(c, ea, {});{}", d, slow) : std::format("{} store_words_slow(c, ea, {});", slow, d);
            line(std::format("{{ const uint32_t ea = {}; if (is_slow_n(ea, {}u)) [[unlikely]] {{{} }} else {{{} }} }}", ea_d(), 4 * (32 - d), slow, fast));
            return true;
        }
        case Op::lwarx:
            line(std::format("{{ const uint32_t ea = {}; {} = read32(m, ea); c.reserve = 1; c.reserved = ea; }}", ea_x(), R(d)));
            return true;
        case Op::stwcx_rc:
            line(std::format("{{ const uint32_t ea = {0}; if (c.reserve && c.reserved == ea) {{ write32(m, ea, {1}); {2} = 2u | {3}; }} "
                             "else {{ {2} = {3}; }} c.reserve = 0; }}",
                             ea_x(), R(d), CR(0), SO()));
            return true;
        case Op::dcbz: line(std::format("zero_block(m, {});", ea_x())); return true;
        case Op::dcbf: case Op::dcbst: case Op::dcbt: case Op::dcbtst: case Op::icbi:
        case Op::sync: case Op::isync: case Op::eieio:
            line("/* cache or ordering hint: nothing to do on a coherent host */");
            return true;
        // ---------------------------------------------------------------- condition register
        case Op::crand: case Op::crandc: case Op::creqv: case Op::crnand:
        case Op::crnor: case Op::cror: case Op::crorc: case Op::crxor: {
            auto bit = [&](unsigned n) { return std::format("(({} >> {}u) & 1u)", CR(n >> 2), 3 - (n & 3)); };
            const std::string x = bit(a), y = bit(b);
            std::string v;
            switch (in.op) {
            case Op::crand: v = x + " & " + y; break;
            case Op::crandc: v = x + " & (" + y + " ^ 1u)"; break;
            case Op::creqv: v = "(" + x + " ^ " + y + ") ^ 1u"; break;
            case Op::crnand: v = "(" + x + " & " + y + ") ^ 1u"; break;
            case Op::crnor: v = "(" + x + " | " + y + ") ^ 1u"; break;
            case Op::cror: v = x + " | " + y; break;
            case Op::crorc: v = x + " | (" + y + " ^ 1u)"; break;
            default: v = x + " ^ " + y; break;
            }
            const unsigned sh = 3 - (d & 3);
            const std::string f = CR(d >> 2);
            line(std::format("{{ const uint32_t v = {}; {} = ({} & {}u) | (v << {}u); }}", v, f, f, 15u & ~(1u << sh), sh));
            return true;
        }
        case Op::mcrf:
            line(in.crfd() == in.crfs() ? std::string("/* mcrf to itself */") : std::format("{} = {};", CR(in.crfd()), CR(in.crfs())));
            return true;
        case Op::mcrxr:
            if (f_.xer_sticky_zero) line(std::format("{} = {} << 1; {} = 0u;", CR(in.crfd()), CA(), CA()));
            else line(std::format("{} = ({} << 3) | ({} << 2) | ({} << 1); {} = 0u; {} = 0u; {} = 0u;", CR(in.crfd()), SO(), OV(), CA(), SO(), OV(), CA()));
            return true;
        case Op::mfcr: {
            std::string v;
            const uint32_t wanted = mfcr_wanted();
            for (unsigned n = 0; n < 8; ++n)
                if (wanted & (0xF0000000u >> (4 * n))) v += std::format("{}({} << {})", v.empty() ? "" : " | ", CR(n), 28 - 4 * n);
            line(std::format("{} = {};", R(d), v));
            return true;
        }
        case Op::mtcrf: {
            std::string s;
            for (unsigned n = 0; n < 8; ++n)
                if (in.crm() & (0x80u >> n)) s += std::format("{} = ({} >> {}) & 15u; ", CR(n), R(d), 28 - 4 * n);
            line(s.empty() ? "/* mtcrf with an empty mask */" : s);
            return true;
        }
        // ---------------------------------------------------------------- special-purpose registers
        case Op::mfspr: {
            const unsigned n = in.spr();
            if (n == kLr) line(std::format("{} = {};", R(d), LR()));
            else if (n == kCtr) line(std::format("{} = {};", R(d), CTR()));
            else if (n == kXer) {
                line(std::format("{} = ({} << 31) | ({} << 30) | ({} << 29) | (c.xer_bc & 0x7Fu);", R(d), SO(), OV(), CA()));
            } else line(std::format("{} = c.gqr[{}];", R(d), n - kGqr0));
            return true;
        }
        case Op::mtspr: {
            const unsigned n = in.spr();
            if (n == kLr) line(std::format("{} = {};", LR(), R(d)));
            else if (n == kCtr) line(std::format("{} = {};", CTR(), R(d)));
            else if (n == kXer && f_.xer_sticky_zero) {
                error_ = "mtxer in a program said never to set XER[SO]";
                return false;
            } else if (n == kXer)
                line(std::format("{0} = {4} >> 31; {1} = ({4} >> 30) & 1u; {2} = ({4} >> 29) & 1u; c.xer_bc = {4} & 0x7Fu;", SO(), OV(), CA(), "", R(d)));
            else {
                // Through to the Cpu (native code and the out-of-line psq helpers read it there) and the local.
                writes_gqr_ = true;
                // (@GQn=rX@: the local's update, if a psq instruction uses that GQR; expand() knows.)
                line(std::format("c.gqr[{0}] = {1};@GQ{0}={1}@", n - kGqr0, R(d)));
            }
            return true;
        }
        // ---------------------------------------------------------------- traps
        case Op::tw: case Op::twi: {
            const unsigned to = d;
            const std::string x = R(a), y = in.op == Op::tw ? R(b) : std::format("{}u", static_cast<uint32_t>(in.simm()));
            if (to == 31) {
                line(trap(pc, "unconditional trap"));
                return true;
            }
            std::vector<std::string> c;
            if (to & 16) c.push_back(std::format("static_cast<int32_t>({}) < static_cast<int32_t>({})", x, y));
            if (to & 8) c.push_back(std::format("static_cast<int32_t>({}) > static_cast<int32_t>({})", x, y));
            if (to & 4) c.push_back(std::format("{} == {}", x, y));
            if (to & 2) c.push_back(std::format("{} < {}", x, y));
            if (to & 1) c.push_back(std::format("{} > {}", x, y));
            std::string cond = c.empty() ? "false" : c[0];
            for (size_t k = 1; k < c.size(); ++k) cond += " || " + c[k];
            line(std::format("if ({}) {{ {} }}", cond, trap(pc, "conditional trap")));
            return true;
        }
        // ---------------------------------------------------------------- branches
        case Op::b: {
            const uint32_t t = in.branch_target(pc);
            if (in.lk()) {
                if (f_.not_calls.contains(pc)) {
                    line(std::format("{} = {};", LR(), hex(pc + 4)));
                    return true;
                }
                if (in.aa() && f_.outside_image && f_.outside_image(t)) {
                    // `bla` into low memory (exception-vector code, copied there at run time): the dispatcher's.
                    flow_[cur_].way = Flow::kIndirect;
                    line(std::format("{} = {}; {} c.hooks->call(c, {}); {}", LR(), hex(pc + 4), sync_out(kCallee), hex(t), sync_in()));
                    kind_[cur_] = kReadAll;
                    return true;
                }
                if (!f_.is_function || !f_.is_function(t)) {
                    error_ = std::format("call to {:08X}, which isn't a known function", t);
                    return false;
                }
                line(std::format("{} = {}; {}", LR(), hex(pc + 4), call_to(t)));
                kind_[cur_] = kCall, callee_[cur_] = t;
                return true;
            }
            if (present_.contains(t)) {
                if (idle_loop(pc, t)) line(idle_then(t)), kind_[cur_] = kReadAll;
                else line(back_to(pc, t));
                return true;
            }
            std::string s;
            if (!tail_to(t, s)) return false;
            line(s);
            return true;
        }
        case Op::bc: {
            const uint32_t t = in.branch_target(pc);
            std::string pre;
            const std::string cond = condition(in, pre);
            if (in.lk()) {
                pre += std::format("{} = {}; ", LR(), hex(pc + 4));
                if (t == pc + 4) {  // the get-PC idiom: only LR changes
                    line(pre);
                    return true;
                }
                if (!f_.is_function || !f_.is_function(t)) {
                    error_ = std::format("conditional call to {:08X}, which isn't a known function", t);
                    return false;
                }
                flow_[cur_].maybe = true;
                line(std::format("{}if ({}) {{ {} }}", pre, cond, call_to(t)));
                return true;
            }
            if (present_.contains(t)) {
                if (idle_loop(pc, t)) line(std::format("{}if ({}) {}", pre, cond, idle_then(t)));
                else line(std::format("{}if ({}) {}", pre, cond, back_to(pc, t)));
                return true;
            }
            std::string s;
            if (!tail_to(t, s)) return false;
            flow_[cur_].maybe = true;
            line(std::format("{}if ({}) {{ {} }}", pre, cond, s));
            return true;
        }
        case Op::bclr: {
            std::string pre;
            const std::string cond = condition(in, pre);
            flow_[cur_].way = in.lk() ? Flow::kIndirect : Flow::kReturn, flow_[cur_].maybe = cond != "true";
            if (in.lk()) {
                line(std::format("{{ const uint32_t t = {0}; {1}{0} = {2}; if ({3}) {{ {4} }} }}", LR(), pre,
                                 hex(pc + 4), cond, indirect_call("t & ~3u", pc, cond == "true")));
                return true;
            }
            line(cond == "true" ? std::format("{}{} @RT@", pre, sync_out(kCaller)) : std::format("{}if ({}) {{ {} @RT@ }}", pre, cond, sync_out(kCaller)));
            return true;
        }
        case Op::bcctr: {
            if (auto it = tables_.find(pc); it != tables_.end()) {
                std::string s = std::format("switch ({}) {{", CTR());
                for (uint32_t t : it->second->targets) s += std::format(" case {}: goto L_{:08X};", hex(t), t);
                if (!it->second->guessed) {
                    s += std::format(" default: {} }}", trap(pc, "switch to an address outside its table"));
                    line(s);
                    return true;
                }
                // Not found, only guessed (Cfg::catch_unread_switches): any other address is called, as below.
                flow_[cur_].way = Flow::kTailIndirect, flow_[cur_].maybe = true;
                line(s + std::format(" default: break; }} {{ {} c.hooks->call(c, {} & ~3u); @RC@ }}", sync_out(kOnward), CTR()));
                return true;
            }
            std::string pre;
            const std::string cond = condition(in, pre);
            flow_[cur_].way = in.lk() ? Flow::kIndirect : Flow::kTailIndirect, flow_[cur_].maybe = cond != "true";
            if (in.lk()) {
                line(std::format("{}{} = {}; if ({}) {{ {} }}", pre, LR(), hex(pc + 4), cond, indirect_call(CTR() + " & ~3u", pc, cond == "true")));
                return true;
            }
            line(std::format("{}if ({}) {{ {} c.hooks->call(c, {} & ~3u); @RC@ }}", pre, cond, sync_out(kOnward), CTR()));
            return true;
        }
        // ---------------------------------------------------------------- floating point (rt::fp)
        case Op::fadd: line(std::format("{} = fp::flush(fp::add({}, {}));", F(d), F(a), F(b))); return true;
        case Op::fsub:
            if (const std::string n = conversion("double"); !n.empty()) line(std::format("{} = {};", F(d), n));
            else line(std::format("{} = fp::flush(fp::sub({}, {}));", F(d), F(a), F(b)));
            return true;
        case Op::fmul: line(std::format("{} = fp::flush(fp::mul({}, {}));", F(d), F(a), F(in.rc_reg()))); return true;
        case Op::fdiv: line(std::format("{} = fp::flush(fp::div({}, {}));", F(d), F(a), F(b))); return true;
        case Op::fadds: return fill(out, d, std::format("fp::single(fp::add({}, {}))", F(a), F(b)));
        case Op::fsubs:
            if (const std::string n = conversion("float"); !n.empty()) return fill(out, d, std::format("fp::to_d_made({})", n));
            return fill(out, d, std::format("fp::single(fp::sub({}, {}))", F(a), F(b)));
        case Op::fmuls: return fill(out, d, std::format("fp::single(fp::mul({}, fp::round25({})))", F(a), F(in.rc_reg())));
        case Op::fdivs: return fill(out, d, std::format("fp::single(fp::div({}, {}))", F(a), F(b)));
        case Op::fmadd: case Op::fmsub: case Op::fnmadd: case Op::fnmsub: {
            const bool sub = in.op == Op::fmsub || in.op == Op::fnmsub, neg = in.op == Op::fnmadd || in.op == Op::fnmsub;
            const std::string v = std::format("fp::flush(fp::madd({}, {}, {}, {}))", F(a), F(in.rc_reg()), F(b), sub);
            line(std::format("{} = {};", F(d), neg ? "fp::neg_unless_nan(" + v + ")" : v));
            return true;
        }
        case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs: {
            const bool sub = in.op == Op::fmsubs || in.op == Op::fnmsubs, neg = in.op == Op::fnmadds || in.op == Op::fnmsubs;
            const std::string v = std::format("fp::single(fp::madd_single({}, {}, {}, {}))", F(a), F(in.rc_reg()), F(b), sub);
            return fill(out, d, neg ? "fp::neg_unless_nan(" + v + ")" : v);
        }
        case Op::frsp: return fill(out, d, std::format("fp::single({})", F(b)));
        case Op::fres: return fill(out, d, std::format("fp::estimate_reciprocal({})", F(b)));
        case Op::frsqrte: line(std::format("{} = fp::estimate_rsqrt({});", F(d), F(b))); return true;
        case Op::fctiw: line(std::format("{} = fp::to_int({}, false);", F(d), F(b))); return true;
        case Op::fctiwz: line(std::format("{} = fp::to_int({}, true);", F(d), F(b))); return true;
        case Op::fmr: line(d == b ? std::string("/* fmr to itself */") : std::format("{} = {};", F(d), F(b))); return true;
        case Op::fneg: line(std::format("{} = fp::from_bits(fp::bits({}) ^ fp::kSign);", F(d), F(b))); return true;
        case Op::fabs: line(std::format("{} = fp::from_bits(fp::bits({}) & ~fp::kSign);", F(d), F(b))); return true;
        case Op::fnabs: line(std::format("{} = fp::from_bits(fp::bits({}) | fp::kSign);", F(d), F(b))); return true;
        case Op::fsel: line(std::format("{} = {} >= -0.0 ? {} : {};", F(d), F(a), F(in.rc_reg()), F(b))); return true;
        case Op::fcmpu: case Op::fcmpo: line(std::format("{} = fp::compare({}, {});", CR(in.crfd()), F(a), F(b))); return true;
        // FP loads and stores: lfs fills both halves (the manual's bit conversion), lfd only ps0.
        case Op::lfs: return fill(out, d, std::format("fp::to_d(readf32(m, {}))", ea_d()));
        case Op::lfsx: return fill(out, d, std::format("fp::to_d(readf32(m, {}))", ea_x()));
        case Op::lfd:
            if (const auto to = converted_.find(cur_); to != converted_.end()) line(to->second.empty() ? "/* converted below */" : to->second);
            else if (const std::string words = forwarded(); !words.empty()) line(std::format("{} = fp::from_bits({});", F(d), words));
            else line(std::format("{} = readf64(m, {});", F(d), ea_d()));
            return true;
        case Op::lfdx: line(std::format("{} = readf64(m, {});", F(d), ea_x())); return true;
        case Op::lfsu: case Op::lfsux: case Op::lfdu: case Op::lfdux: {
            const bool x = in.op == Op::lfsux || in.op == Op::lfdux, s1 = in.op == Op::lfsu || in.op == Op::lfsux;
            const std::string ea = x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            if (s1)
                line(std::format("{{ const uint32_t ea = {}; const double t = fp::to_d(readf32(m, ea)); {} = t; {} = t; {} = ea; }}", ea, F(d), P(d), R(a)));
            else
                line(std::format("{{ const uint32_t ea = {}; {} = readf64(m, ea); {} = ea; }}", ea, F(d), R(a)));
            return true;
        }
        case Op::stfs: line(std::format("writef32(m, {}, fp::to_f({}));", ea_d(), F(d))); return true;
        case Op::stfsx: line(std::format("writef32(m, {}, fp::to_f({}));", ea_x(), F(d))); return true;
        case Op::stfd: line(std::format("writef64(m, {}, {});", ea_d(), F(d))); return true;
        case Op::stfdx: line(std::format("writef64(m, {}, {});", ea_x(), F(d))); return true;
        case Op::stfiwx: line(std::format("write32(m, {}, static_cast<uint32_t>(fp::bits({})));", ea_x(), F(d))); return true;
        case Op::stfsu: case Op::stfsux: case Op::stfdu: case Op::stfdux: {
            const bool x = in.op == Op::stfsux || in.op == Op::stfdux, s1 = in.op == Op::stfsu || in.op == Op::stfsux;
            const std::string ea = x ? std::format("{} + {}", R(a), R(b)) : R(a) + plus(in.simm());
            line(std::format("{{ const uint32_t ea = {}; {}; {} = ea; }}", ea,
                             s1 ? std::format("writef32(m, ea, fp::to_f({}))", F(d)) : std::format("writef64(m, ea, {})", F(d)), R(a)));
            return true;
        }
        // ---------------------------------------------------------------- paired singles
        case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux:
        case Op::psq_st: case Op::psq_stu: case Op::psq_stx: case Op::psq_stux: {
            const bool x = in.op == Op::psq_lx || in.op == Op::psq_lux || in.op == Op::psq_stx || in.op == Op::psq_stux;
            const bool u = in.op == Op::psq_lu || in.op == Op::psq_lux || in.op == Op::psq_stu || in.op == Op::psq_stux;
            const bool load = in.op == Op::psq_l || in.op == Op::psq_lu || in.op == Op::psq_lx || in.op == Op::psq_lux;
            const unsigned i = x ? in.psqx_i() : in.psq_i(), w = x ? in.psqx_w() : in.psq_w();
            const std::string base = u ? R(a) : RA0(a);
            const std::string ea = x ? (base == "0u" ? R(b) : std::format("{} + {}", base, R(b)))
                                     : (base == "0u" ? std::format("{}u", static_cast<uint32_t>(in.psq_d())) : base + plus(in.psq_d()));
            std::string s = std::format("{{ const uint32_t ea = {}; ", ea);
            s += load ? std::format("psq_load(m, ea, {}, {}, {}, {}, {});", i, GQR(i), w != 0, F(d), P(d))
                      : std::format("psq_store(m, ea, {}, {}, {}, {}, {});", i, GQR(i), w != 0, F(d), P(d));
            if (load) defs_[cur_].f |= uint64_t{1} << d | uint64_t{1} << (32 + d);  // (out-parameters: not assignments in the text)
            if (u) s += std::format(" {} = ea;", R(a));
            line(s + " }");
            return true;
        }
        case Op::ps_add: return pair(out, d, std::format("fp::single(fp::add({}, {}))", F(a), F(b)), std::format("fp::single(fp::add({}, {}))", P(a), P(b)));
        case Op::ps_sub: return pair(out, d, std::format("fp::single(fp::sub({}, {}))", F(a), F(b)), std::format("fp::single(fp::sub({}, {}))", P(a), P(b)));
        case Op::ps_div: return pair(out, d, std::format("fp::single(fp::div({}, {}))", F(a), F(b)), std::format("fp::single(fp::div({}, {}))", P(a), P(b)));
        case Op::ps_mul: {
            const unsigned cr = in.rc_reg();
            return pair(out, d, std::format("fp::single(fp::mul({}, fp::round25({})))", F(a), F(cr)),
                        std::format("fp::single(fp::mul({}, fp::round25({})))", P(a), P(cr)));
        }
        case Op::ps_muls0: case Op::ps_muls1: {
            const std::string cv = in.op == Op::ps_muls0 ? F(in.rc_reg()) : P(in.rc_reg());
            return pair(out, d, std::format("fp::single(fp::mul({}, fp::round25({})))", F(a), cv),
                        std::format("fp::single(fp::mul({}, fp::round25({})))", P(a), cv));
        }
        case Op::ps_madd: case Op::ps_msub: case Op::ps_nmadd: case Op::ps_nmsub:
        case Op::ps_madds0: case Op::ps_madds1: {
            const bool sub = in.op == Op::ps_msub || in.op == Op::ps_nmsub, neg = in.op == Op::ps_nmadd || in.op == Op::ps_nmsub;
            const unsigned cr = in.rc_reg();
            const std::string c0 = in.op == Op::ps_madds1 ? P(cr) : F(cr), c1 = in.op == Op::ps_madds0 ? F(cr) : P(cr);
            auto one = [&](const std::string& x, const std::string& cv, const std::string& y) {
                const std::string v = std::format("fp::single(fp::madd_single({}, {}, {}, {}))", x, cv, y, sub);
                return neg ? "fp::neg_unless_nan(" + v + ")" : v;
            };
            return pair(out, d, one(F(a), c0, F(b)), one(P(a), c1, P(b)));
        }
        case Op::ps_sum0:
            return pair(out, d, std::format("fp::single(fp::add({}, {}))", F(a), P(b)), std::format("fp::single({})", P(in.rc_reg())));
        case Op::ps_sum1:
            return pair(out, d, std::format("fp::single({})", F(in.rc_reg())), std::format("fp::single(fp::add({}, {}))", F(a), P(b)));
        case Op::ps_merge00: return pair(out, d, F(a), F(b));
        case Op::ps_merge01: return pair(out, d, F(a), P(b));
        case Op::ps_merge10: return pair(out, d, P(a), F(b));
        case Op::ps_merge11: return pair(out, d, P(a), P(b));
        case Op::ps_mr: return pair(out, d, F(b), P(b));
        case Op::ps_neg: return pair(out, d, std::format("fp::from_bits(fp::bits({}) ^ fp::kSign)", F(b)), std::format("fp::from_bits(fp::bits({}) ^ fp::kSign)", P(b)));
        case Op::ps_abs: return pair(out, d, std::format("fp::from_bits(fp::bits({}) & ~fp::kSign)", F(b)), std::format("fp::from_bits(fp::bits({}) & ~fp::kSign)", P(b)));
        case Op::ps_nabs: return pair(out, d, std::format("fp::from_bits(fp::bits({}) | fp::kSign)", F(b)), std::format("fp::from_bits(fp::bits({}) | fp::kSign)", P(b)));
        case Op::ps_sel: {
            const unsigned cr = in.rc_reg();
            return pair(out, d, std::format("{} >= -0.0 ? {} : {}", F(a), F(cr), F(b)), std::format("{} >= -0.0 ? {} : {}", P(a), P(cr), P(b)));
        }
        case Op::ps_res: return pair(out, d, std::format("fp::estimate_reciprocal({})", F(b)), std::format("fp::estimate_reciprocal({})", P(b)));
        case Op::ps_rsqrte:
            return pair(out, d, std::format("fp::single(fp::estimate_rsqrt({}))", F(b)), std::format("fp::single(fp::estimate_rsqrt({}))", P(b)));
        case Op::ps_cmpu0: case Op::ps_cmpo0: line(std::format("{} = fp::compare({}, {});", CR(in.crfd()), F(a), F(b))); return true;
        case Op::ps_cmpu1: case Op::ps_cmpo1: line(std::format("{} = fp::compare({}, {});", CR(in.crfd()), P(a), P(b))); return true;
        default:
            error_ = std::format("{} isn't handled by the lifter", ppc::spec(in.op).name);
            return false;
        }
    }

    const LiftInput& f_;
    const SingleInfo* single_;  // single mode, with its analysis; else null
    const SingleInfo* resume_;  // the double version of a single-mode function with resume points; else null
    bool twin_;
    DirectEntry direct_;  // how this function is called directly
    Regs callers_own_;    // its arguments that neither it nor what it calls can write: still the caller's after the call
    bool vec_;  // vector mode (single mode's FPRs as ps::V)
    std::string name_;
    size_t cur_ = 0;  // the instruction being emitted (an index into f_.insns)
    std::set<uint32_t> present_, labels_, callees_;
    std::map<uint32_t, const JumpTable*> tables_;
    std::set<unsigned> gprs_, crs_, fprs_, ps1s_;
    std::set<std::string> specials_;
    std::set<unsigned> gqrs_;
    bool writes_gqr_ = false;  // an mtspr to a GQR
    uint64_t flags_read_ = 0;
    bool uses_pipe_ = false;    // several stores to the write-gather pipe at once (pipe_runs)
    bool uses_memory_ = false;  // a load or store: the function takes the guest's base (Mem) on entry
    std::vector<Regs> defs_, din_;   // per instruction: the locals it assigns; those dirty before it
    Regs tested_;                    // (LiftInput::check_kept)
    std::vector<Piece> pieces_;      // the body, by instruction
    std::vector<Flow> flow_;         // per instruction (double mode)
    std::vector<size_t> falls_from_;  // the instructions that run into the next function
    std::vector<Kind> kind_;
    std::vector<uint32_t> callee_;   // per kCall instruction
    std::string polls_;  // the safe points' blocks, after the body
    std::string error_;
    std::map<size_t, unsigned> kept_;  // find_forwards: a stw (by index) whose value stkN keeps
    unsigned kept_count_ = 0;
    std::map<size_t, std::pair<int, int>> forwards_;  // an lfd (by index): its high and low words' stkN (-1: read)
    // find_conversions: the arguments of a subtraction (by index) that converts an integer; the text of an lfd only such
    // a one reads; and what one that others read as well has to keep first.
    std::map<size_t, std::string> conversions_, converted_, before_;
};

}  // namespace

// r1 before each instruction, as "the start's plus n", followed through stwu r1,n(r1) and addi r1,r1,n;
// nothing if two paths to an instruction disagree, or if it isn't the start's wherever the function ends.
std::optional<std::vector<std::optional<int32_t>>> stack_offsets(const LiftInput& f) {
    const auto succ = successors(f);
    std::vector<std::optional<int32_t>> at(f.insns.size());
    std::vector<size_t> work;
    if (!at.empty()) at[0] = 0, work.push_back(0);
    while (!work.empty()) {
        const size_t k = work.back();
        work.pop_back();
        const auto& [a, in] = f.insns[k];
        int32_t n = *at[k];
        if ((in.op == Op::stwu && in.ra() == 1) || (in.op == Op::addi && in.rd() == 1 && in.ra() == 1)) n += in.simm();
        else if (in.op == Op::bclr || in.op == Op::bcctr) {
            const bool guessed = std::ranges::any_of(f.jtabs, [pc = a](const JumpTable& t) { return t.at == pc && t.guessed; });
            if (!in.lk() && (guessed || !(in.op == Op::bcctr && succ[k].size() > 1)) && n != 0) return {};
        } else if (in.op == Op::b || in.op == Op::bc) {  // (out of the function)
            if (!in.lk() && n != 0 && std::ranges::none_of(f.insns, [t = in.branch_target(a)](const auto& i) { return i.first == t; })) return {};
        }
        if (f.falls_into == a + 4 && !Cfg::is_terminator(in) && n != 0) return {};
        for (size_t t : succ[k]) {
            if (at[t] && *at[t] != n) return {};
            if (!at[t]) at[t] = n, work.push_back(t);
        }
    }
    return at;
}

// Which of r14 to r31 and f14 to f31 (their ps0) a function's own instructions give back at every way
// out, and per instruction those it loads again. A register is still the caller's until something
// writes it; stw, stmw or stfd through r1 saves such a one in the frame, and it is the caller's
// again when the same width is loaded from that place, with nothing stored through r1 over it since.
// (A store through another pointer isn't looked at, nor what a callee does to its caller's frame: a
// program that overwrites its saved registers returns with garbage on the console. qilin's
// --check-kept has every function test it.)
Kept kept_registers(const LiftInput& f, std::span<const Flow> flow, bool keeps_stack) {
    constexpr uint64_t kSaved = 0xFFFFC000u;
    const size_t n = f.insns.size();
    Kept result{{kSaved, kSaved | kSaved << 32}, std::vector<Regs>(n), {}};
    Regs& kept = result.keeps;
    Regs written;
    // The compiler's helpers (frame_code), by the call: their loads and stores are this function's.
    std::map<size_t, std::vector<Insn>> helpers;
    for (size_t k = 0; k < n; ++k) {
        written |= flow[k].def;
        const auto& [a, call] = f.insns[k];
        if (!f.frame_code || call.op != Op::b || !call.lk() || f.not_calls.contains(a)) continue;
        std::vector<Insn> code = f.frame_code(call.branch_target(a));
        for (const Insn& in : code)
            if (ppc::spec(in.op).flags & ppc::kLoad) (in.op == Op::lfd ? written.f : written.g) |= uint64_t{1} << in.rd();
        if (!code.empty()) helpers[k] = std::move(code);
    }
    if (written.g & kSaved || written.f & (kSaved | kSaved << 32)) {
        const auto at = stack_offsets(f);
        if (!at || !keeps_stack) return kept = kept - written, result;
        std::map<size_t, int32_t> r11;  // where a helper finds the frame: addi r11,r1,n in the straight run before
        for (const auto& [k, code] : helpers)
            for (size_t j = k; j-- > 0 && f.insns[j].first + 4 == f.insns[j + 1].first;) {
                const Insn& in = f.insns[j].second;
                if (ppc::spec(in.op).flags & ppc::kBranch) break;
                if (!(flow[j].def.g >> 11 & 1)) continue;
                if (in.op == Op::addi && in.ra() == 1 && (*at)[j]) r11[k] = *(*at)[j] + in.simm(), result.frame_calls.push_back(k);
                break;
            }
        // The registers an instruction (or a helper) stores or loads through r1 by displacement: found(n for
        // GPR n or 32 + n for FPR n's ps0, the offset from the start's r1, whether it's a store).
        const auto moved = [&](size_t k, const auto& found) {
            const auto one = [&](const Insn& in, int32_t base) {
                const bool store = (ppc::spec(in.op).flags & ppc::kStore) != 0;
                switch (in.op) {
                case Op::stw: case Op::lwz: found(in.rd(), base + in.simm(), store); break;
                case Op::stmw: case Op::lmw:
                    for (unsigned r = in.rd(); r < 32; ++r) found(r, base + in.simm() + 4 * static_cast<int32_t>(r - in.rd()), store);
                    break;
                case Op::stfd: case Op::lfd: found(32 + in.rd(), base + in.simm(), store); break;
                default: break;
                }
            };
            if (const auto h = r11.find(k); h != r11.end())
                for (const Insn& in : helpers.at(k)) one(in, h->second);
            else if (const Insn& in = f.insns[k].second; in.ra() == 1 && (*at)[k]) one(in, *(*at)[k]);
        };
        std::array<std::optional<int32_t>, 64> place;  // each one's, the first it is stored at
        for (size_t k = 0; k < n; ++k)
            moved(k, [&](unsigned id, int32_t offset, bool store) {
                if (store && !place[id]) place[id] = offset;
            });
        struct State {
            uint64_t theirs = 0, saved = 0;  // bit n: GPR n; bit 32 + n: ps0 of FPR n
            bool operator==(const State&) const = default;
        };
        const auto step = [&](size_t k, State s) {
            const Insn& in = f.insns[k].second;
            uint64_t gone = (flow[k].def.g & 0xFFFFFFFFu) | flow[k].def.f << 32, saves = 0, loads = 0;
            const auto over = [&](int32_t offset, unsigned width) {
                for (unsigned id = 0; id < 64; ++id)
                    if (place[id] && offset < *place[id] + (id < 32 ? 4 : 8) && *place[id] < offset + static_cast<int32_t>(width)) s.saved &= ~(uint64_t{1} << id);
            };
            moved(k, [&](unsigned id, int32_t offset, bool store) {
                if (store) over(offset, id < 32 ? 4 : 8);
                else gone |= uint64_t{1} << id;
                if (place[id] == offset) (store ? saves : loads) |= uint64_t{1} << id;
            });
            if (helpers.contains(k) && !r11.contains(k)) gone = ~uint64_t{0}, s.saved = 0;
            const ppc::Spec& spec = ppc::spec(in.op);
            if ((spec.flags & (ppc::kStore | ppc::kCache)) && (in.ra() == 1 || (in.rb() == 1 && std::ranges::contains(spec.operands, ppc::Opnd::rB)))) {
                int32_t offset = 0;
                unsigned width = 0;
                if (!(*at)[k]) s.saved = 0;
                else if (in.op == Op::stwu) over(*(*at)[k] + in.simm(), 4);
                else if (stack_store(in, offset, width)) over(*(*at)[k] + offset, width);
                else if (in.op != Op::stmw) s.saved = 0;
            }
            s.saved |= saves & s.theirs;
            loads &= s.saved;
            s.theirs = (s.theirs & ~gone) | loads;
            result.loads[k] = {loads & kSaved, loads >> 32 & kSaved};
            return s;
        };
        const auto succ = successors(f);
        std::vector<State> in(n, State{~uint64_t{0}, ~uint64_t{0}});
        std::vector<bool> reached(n, false);
        std::vector<size_t> work{0};
        in[0] = {~uint64_t{0}, 0}, reached[0] = true;
        while (!work.empty()) {
            const size_t k = work.back();
            work.pop_back();
            const State s = step(k, in[k]);
            for (size_t t : succ[k]) {
                const State both{in[t].theirs & s.theirs, in[t].saved & s.saved};
                if (reached[t] && both == in[t]) continue;
                in[t] = both, reached[t] = true, work.push_back(t);
            }
        }
        uint64_t theirs = ~uint64_t{0};
        for (size_t k = 0; k < n; ++k) {
            if (!reached[k]) continue;
            const State s = step(k, in[k]);
            const Flow::Way way = flow[k].way;
            if (way == Flow::kReturn || way == Flow::kTail || way == Flow::kTailIndirect || (f.falls_into == f.insns[k].first + 4 && !Cfg::is_terminator(f.insns[k].second)))
                theirs &= s.theirs;
        }
        kept.g &= theirs;
        kept.f = (kept.f & theirs >> 32 & kSaved) | (kept.f & ~written.f & kSaved << 32);
    }
    return result;
}

CallSummary summarize(const LiftInput& f) {
    Emitter e(f);
    const Lifted l = e.run();
    CallSummary s = e.summary();
    s.lifted = l.ok;
    s.quiet = l.ok && !(s.own.gpr >> 1 & 1) && !l.code.contains("poll_now") && !l.code.contains("hooks") &&
              std::ranges::all_of(s.flow, [](const Flow& w) { return w.way == Flow::kNone || w.way == Flow::kReturn; });
    // Nothing else may write r1 (the lines' own registers: a load, an update form, lmw).
    s.keeps_stack = l.ok && stack_offsets(f) && std::ranges::none_of(f.insns, [&, k = size_t{0}](const auto& i) mutable {
        const Regs& def = s.flow[k++].def;
        const Insn& in = i.second;
        return (def.g >> 1 & 1) && !(in.op == Op::stwu && in.ra() == 1) && !(in.op == Op::addi && in.rd() == 1 && in.ra() == 1);
    });
    if (l.ok) {
        const Kept kept = kept_registers(f, s.flow, s.keeps_stack);
        s.keeps = kept.keeps;
        for (size_t k : kept.frame_calls) s.flow[k].frame = true;
    }
    // A stub, or a call through a pointer (the dispatcher's: anything may run): everything.
    if (!l.ok || l.code.contains("c.hooks->call")) s.own.all = true;
    return s;
}

std::map<uint32_t, RegSet> close_over_calls(const std::map<uint32_t, CallSummary>& summaries) {
    std::map<uint32_t, RegSet> sets;
    for (const auto& [a, s] : summaries) sets[a] = s.own;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& [a, s] : summaries) {
            RegSet r = sets[a];
            for (uint32_t callee : s.callees) {
                const auto it = sets.find(callee);
                if (it == sets.end()) r.all = true;
                else r.add(it->second);
            }
            if (!(r == sets[a])) sets[a] = r, changed = true;
        }
    }
    return sets;
}

// Vector mode is for paired-single work: arithmetic, merges, psq_l and psq_st other than a
// prologue's and epilogue's through the stack pointer. Scalar single-precision code keeps its
// floats (a vector would only add the moves of each result into both halves).
bool paired_work(const LiftInput& f) {
    for (const auto& [a, in] : f.insns) {
        if ((ppc::spec(in.op).flags & (ppc::kPaired | ppc::kFloat)) != (ppc::kPaired | ppc::kFloat)) continue;  // (not dcbz_l)
        const bool psq = in.op == Op::psq_l || in.op == Op::psq_lu || in.op == Op::psq_st || in.op == Op::psq_stu;
        if (!(psq && in.ra() == 1)) return true;
    }
    return false;
}

// LiftInput::ints_by_call: each psq access through a GQR other than the float pairs' (GQR0) as the
// form that calls for the integer types. One that needs no test of its address has it there again.
std::string ints_by_call(std::string code) {
    for (const std::string_view name : {std::string_view("psq_load_v"), std::string_view("psq_store_v"), std::string_view("psq_load_s"), std::string_view("psq_store_s")})
        for (size_t at = code.find(name); at != std::string::npos; at = code.find(name, at + name.size())) {
            const size_t after = at + name.size(), open = code.compare(after, 6, "_stack") == 0 ? after + 6 : after;
            if (code.compare(open, 4, "(m, ") != 0) continue;
            const size_t gqr = code.find(", ", open + 4);  // (the address is a name or a sum: no comma in it)
            if (gqr == std::string::npos || code[gqr + 2] < '1' || code[gqr + 2] > '7' || code[gqr + 3] != ',') continue;
            code.replace(after, open - after, "<false, true>");
        }
    return code;
}

// The double version as data for run_double (cpu.hpp): the instructions from the function's lowest
// to its highest, 0 where one isn't its own, and where each resume point goes on. Empty where the
// function's parts lie far apart: that one is compiled.
std::string interpreted_twin(const LiftInput& f, const SingleInfo& info) {
    const uint32_t first = f.insns.front().first, count = (f.insns.back().first - first) / 4 + 1;
    if (count > 2 * f.insns.size() + 64) return {};
    std::vector<uint32_t> code(count, 0), from(info.resumes + 1, (f.start - first) / 4);
    for (size_t k = 0; k < f.insns.size(); ++k) {
        const auto& [a, in] = f.insns[k];
        code[(a - first) / 4] = in.word;
        if (info.resume[k]) from[info.resume[k]] = (a - first) / 4 + 1;
    }
    const auto list = [](const std::vector<uint32_t>& v) {
        std::string s;
        for (size_t k = 0; k < v.size(); ++k) s += std::format("{}{}", k == 0 ? "" : k % 16 ? "," : ",\n        ", v[k]);
        return s;
    };
    std::string s = std::format("QILIN_TWIN static void {}_d(Cpu& c{}) {{\n    static constexpr uint32_t code[] = {{{}}};\n",
                                f.name.empty() ? fn_name(f.start) : f.name, info.resumes ? ", unsigned resume" : "", list(code));
    if (info.resumes) s += std::format("    static constexpr uint32_t from[] = {{{}}};\n", list(from));
    return s + std::format("    run_double(c, code, {}u, {}, {});\n}}\n", count, hex(first), info.resumes ? "from[resume]" : std::format("{}u", from[0]));
}

std::string direct_entry(const std::string& name, const DirectEntry& e) {
    std::string s = std::format("{} {}_{}(::qilin::rt::Cpu& c", e.float_result ? "float" : e.result ? "uint32_t" : "void", name, e.has_floats() ? "f" : "r");
    for (const auto& [local, field] : e.names()) s += ", uint32_t " + local;
    for (unsigned n = 1; n <= 8; ++n)
        if (e.floats >> n & 1) s += std::format(", float f{}", n);
    return s + ")";
}

std::vector<std::pair<std::string, std::string>> DirectEntry::names() const {
    std::vector<std::pair<std::string, std::string>> v;
    for (unsigned n = 0; n < 32; ++n) {
        if (args >> n & 1) v.emplace_back(std::format("r{}", n), std::format("c.r[{}]", n));
        if (n == 1 && (args & kLr)) v.emplace_back("lr", "c.lr");
    }
    return v;
}

Lifted lift(const LiftInput& f) {
    Emitter e(f);
    Lifted out = e.run();
    if (!out.ok) return out;
    out.code = e.expand(out.code);
    // Single mode, where the function's floating point allows it (and nothing in it waits for
    // interrupts: that reads the registers back). With halves read before they're written, the
    // double version stays, for when they don't hold single-precision values.
    const uint64_t floats = f.exit_live && f.direct && f.name.empty() && f.native_entry.empty() ? f.direct(f.start).floats : 0;
    SingleInfo info = analyse_single(f, floats);
    if (!info.ok) return out;
    const bool vectors = f.paired_vectors && paired_work(f);
    uint64_t read = 0;
    {
        Emitter first(f, &info, nullptr, false, vectors);  // finds which "written" flags the ways out (and stfd) read
        if (!first.run().ok) return out;
        read = first.flags_read();
    }
    info.flags = read;
    Emitter s(f, &info, nullptr, false, vectors);
    Lifted single = s.run();
    if (!single.ok || single.code.contains("c.hooks->idle")) return out;  // (a poll loop reads the registers back)
    single.code = s.expand(single.code);
    if (f.ints_by_call) single.code = ints_by_call(std::move(single.code));
    single.single = true;
    if (info.live_in || info.resumes || floats) {
        if (f.interpret_double)
            if (std::string twin = interpreted_twin(f, info); !twin.empty()) {
                single.code = std::move(twin) + single.code;
                return single;
            }
        Emitter d(f, nullptr, &info, true);
        Lifted twin = d.run();
        if (!twin.ok) return out;
        single.code = d.expand(twin.code) + single.code;
    }
    return single;
}

FloatFacts float_facts(const LiftInput& f) {
    FloatFacts facts;
    constexpr uint64_t kArgs = 0x1FE;  // f1 to f8
    SingleInfo info = analyse_single(f);
    if (!info.ok) return facts;
    for (size_t k = 0; k < f.insns.size(); ++k)
        if (info.call[k] && (info.need[k] & F0(1)) && f.insns[k].second.op == Op::b) facts.f1_wanted.push_back(f.insns[k].second.branch_target(f.insns[k].first));
    if (info.resumes || (info.live_in & ~kArgs) || f.falls_into) return facts;
    facts.args = static_cast<uint32_t>(info.live_in);
    info = analyse_single(f, facts.args);  // (again, with them in hand)
    if (!info.ok || info.resumes || info.live_in) return facts;
    facts.pure = facts.returns_f1 = true;
    std::set<uint32_t> inside;
    for (const auto& [a, in] : f.insns) inside.insert(a);
    for (size_t k = 0; k < f.insns.size(); ++k) {
        const auto& [a, in] = f.insns[k];
        if (in.lk()) continue;
        const bool has = ((info.must[k] | info.def[k]) & F0(1)) != 0;
        if (in.op == Op::bclr && !has) facts.returns_f1 = false;
        if (in.op == Op::bcctr && std::ranges::none_of(f.jtabs, [a](const JumpTable& t) { return t.at == a && !t.guessed; })) facts.returns_f1 = false;
        if ((in.op == Op::b || in.op == Op::bc) && !inside.contains(in.branch_target(a)) &&
            !(info.by_float[k] && f.direct(in.branch_target(a)).float_result)) facts.returns_f1 = false;
    }
    return facts;
}

LiftInput lift_input(const Cfg& cfg, const Function& f) {
    LiftInput in;
    in.start = f.start;
    for (uint32_t a : f.insns) {
        const Insn i = cfg.insn(a);
        in.insns.emplace_back(a, i);
        if (i.op == Op::b && i.lk() && i.branch_target(a) == a + 4) in.not_calls.insert(a);
    }
    in.jtabs = f.jtabs;
    in.falls_into = f.falls_into;
    const auto& fs = cfg.functions();
    in.is_function = [&fs](uint32_t a) { return fs.contains(a); };
    in.outside_image = [&cfg](uint32_t a) { return cfg.outside_image(a); };
    in.frame_code = [&cfg](uint32_t a) {
        std::vector<Insn> code;
        for (; cfg.in_text(a) && code.size() < 18; a += 4) {
            const Insn i = cfg.insn(a);
            if (i.op == Op::bclr && !i.lk() && (i.rd() & 0x14) == 0x14) return code;
            const bool save = i.op == Op::stw || i.op == Op::stfd, load = i.op == Op::lwz || i.op == Op::lfd;
            if (!(save || load) || i.ra() != 11 || i.rd() < 14 || (!code.empty() && i.op != code[0].op)) break;
            code.push_back(i);
        }
        return std::vector<Insn>{};
    };
    in.pure_call = [&cfg](uint32_t target, RegEffects& e) {
        const FunctionInsns code = [&cfg](uint32_t start) {
            std::vector<std::pair<uint32_t, Insn>> v;
            const auto it = cfg.functions().find(start);
            if (it != cfg.functions().end())
                for (uint32_t a : it->second.insns) v.emplace_back(a, cfg.insn(a));
            return v;
        };
        return pure_function(target, code, e);
    };
    return in;
}

}  // namespace qilin
