// The lifter: one guest function to one C++ function over qilin::rt::Cpu
// (runtime/include/qilin/rt/cpu.hpp).
//
// Slice 1 (v0.4.0): integer arithmetic, logic, rotates and shifts, compares
// and the condition register, integer loads and stores (with update, indexed,
// byte-reversed, multiple, lwarx/stwcx.), dcbz and the cache hints, LR, CTR,
// XER and the GQRs, traps, and all branches and calls. Anything else (floating
// point, paired singles, privileged and system instructions, overflow-enable
// and string forms) makes the function a stub that traps with the reason when
// it's called, so nothing is skipped silently (docs/recompiler-core.md).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cfg.hpp"
#include "decoder.hpp"
#include "idle.hpp"

namespace qilin {

// Registers as a set: what a function and everything it calls may load from the
// Cpu or write back to it. A caller writes back before a call, and reads again
// after it, only its registers in the callee's set: the rest stay in its locals,
// where nothing the callee reaches can see or change them.
struct RegSet {
    uint32_t gpr = 0, fpr0 = 0, fpr1 = 0;  // bit n: rn, ps0 of FPR n, ps1 of FPR n
    uint32_t other = 0;                    // bits 0-7: CR fields 0-7; 8 LR, 9 CTR, 10-12 XER's SO, OV, CA; kWritesGqr
    static constexpr uint32_t kWritesGqr = 1u << 13;  // writes a GQR (mtspr): a caller reads its GQR locals again
    bool all = false;                      // everything: it calls through a pointer, or isn't lifted code
    void add(const RegSet& o) { gpr |= o.gpr, fpr0 |= o.fpr0, fpr1 |= o.fpr1, other |= o.other, all |= o.all; }
    bool operator==(const RegSet&) const = default;
};
// Registers one by one, as the lifted code's locals: g, GPR n is bit n, CR field n bit 32 + n, then
// LR, CTR, XER's SO, OV and CA bits 40-44; f, ps0 of FPR n is bit n, ps1 bit 32 + n.
struct Regs {
    uint64_t g = 0, f = 0;
    static constexpr uint64_t kAllG = 0x1FFFFFFFFFFFull;
    static constexpr Regs all() { return {kAllG, ~uint64_t{0}}; }
    constexpr Regs operator|(const Regs& o) const { return {g | o.g, f | o.f}; }
    constexpr Regs operator&(const Regs& o) const { return {g & o.g, f & o.f}; }
    constexpr Regs operator-(const Regs& o) const { return {g & ~o.g, f & ~o.f}; }  // those of this not in o
    Regs& operator|=(const Regs& o) { return g |= o.g, f |= o.f, *this; }
    Regs& operator&=(const Regs& o) { return g &= o.g, f &= o.f, *this; }
    bool operator==(const Regs&) const = default;
};
// What one instruction reads (before writing it) and surely writes, and where it leaves the function:
// what the whole program's register liveness works on (liveness.hpp).
struct Flow {
    enum Way : uint8_t {
        kNone,
        kCall,          // a call to `callee`, which comes back here
        kIndirect,      // a call through a register
        kReturn,
        kTail,          // on to `callee` (a branch out, or running into the next function), and never back
        kTailIndirect,  // on through a register
    };
    Regs use, def;
    uint32_t callee = 0;
    Way way = kNone;
    bool maybe = false;  // only on a condition
    bool frame = false;  // a call that saves or restores this function's own registers (LiftInput::frame_code)
};
// One function's own registers, and the functions it calls, tail-calls or falls into.
struct CallSummary {
    RegSet own;
    std::set<uint32_t> callees;
    bool lifted = false;    // every instruction could be lifted; if not, the rest says nothing
    bool quiet = false;     // names no r1, calls nothing, no safe point (DirectEntry)
    bool keeps_stack = false;  // its own instructions leave r1 at every way out as they found it (what it calls aside)
    Regs keeps;                // and which of r14 to r31 and f14 to f31: not written, or saved in its frame and loaded again
    uint32_t assigned = 0;  // the GPRs its instructions write (bit n: rn): LiftInput::small_data_fixed
    Regs writes;                               // every register its instructions write
    std::vector<Flow> flow;                    // per instruction
    std::vector<std::vector<uint32_t>> next;   // per instruction: those it goes on to, in the function
};
// What a call to a function needs and leaves (liveness.hpp): the registers it, or what it calls, reads
// before writing them; those it surely writes before it returns; those it may write.
struct CalleeFacts {
    Regs uses, must, may;
};

// How lifted code calls a function directly: some of the registers it reads (LR too) go in as arguments, and r3
// comes back as the result, in the host's registers instead of through the Cpu. The Cpu's copies are
// then stale, and who holds the value sees to them: the callee has an argument as a register it has
// written itself (it stores it wherever something may read it), but for one it can't write, which
// the caller still holds after the call. fn_<address> stays for every other caller.
// r1 is such an argument of all but the quiet ones (an interrupt's handler puts its frame below the
// Cpu's r1, so whoever may let one in has to have it, and stores it first). The callee leaves its
// own frame's in the Cpu: after the call it is the caller's to store again.
struct DirectEntry {
    static constexpr uint64_t kLr = uint64_t{1} << 40;
    uint64_t args = 0;    // GPRs (bit n: rn) and LR, the bits of Regs::g
    bool result = false;  // returns r3
    bool quiet = false;   // needs no stack pointer, not even in the Cpu: it has no r1, calls nothing and has no safe point
    // Beside that, for callers in single mode (lift.cpp) of a function in single mode that never goes over
    // to its double version: fn_<address>_f, which takes FPRs' ps0 as floats as well, and returns f1's
    // if anyone wants it (r3 is then in the Cpu).
    uint32_t floats = 0;        // f1 to f8 (bit n: fn)
    bool float_result = false;  // returns f1
    bool has_floats() const { return floats || float_result; }
    bool any() const { return args || result || has_floats(); }
    DirectEntry without_floats() const {
        DirectEntry e = *this;
        e.floats = 0, e.float_result = false, e.floats_beside = has_floats();
        e.leaf = leaf && !has_floats();
        return e;
    }
    DirectEntry with_floats() const {
        DirectEntry e = *this;
        e.result = result && !float_result;
        return e;
    }
    // Small and calling nothing: a file that calls it has its text as well, as fn_<address>_ri (or _fi), so
    // that the compiler can put it in place of the call.
    bool leaf = false;
    bool floats_beside = false;  // (of without_floats: there is an _f)
    // The arguments in their order, each as the lifted code's local and the Cpu's field.
    std::vector<std::pair<std::string, std::string>> names() const;
};
// Its declaration, but for the semicolon: fn_<address>_r's, or fn_<address>_f's where `e` has floats.
std::string direct_entry(const std::string& name, const DirectEntry& e);

struct LiftInput {
    uint32_t start = 0;
    std::vector<std::pair<uint32_t, ppc::Insn>> insns;  // reachable instructions, by address
    std::vector<JumpTable> jtabs;
    std::set<uint32_t> not_calls;                       // `bl` to the next instruction (reads the PC)
    uint32_t falls_into = 0;                            // the next function, if execution runs into it
    std::string name;                                   // its C++ name, if not fn_<start> (a wrapped function's body)
    std::string native_entry;                           // optional guarded C++ path before the lifted body
    bool single_leaf_only = false;                      // single mode for leaf functions only, as before v0.23 (to measure against)
    bool paired_vectors = true;                         // single mode's paired-single work on vectors (lift.cpp, cpu.hpp's ps::V)
    // Nothing in the program sets XER[SO] or XER[OV]: no overflow-enable form and no mtspr to XER
    // in lifted code (mcrxr only clears them), and the runtime starts both at 0 and never sets
    // them. Both are then 0 wherever lifted code runs: compares and record forms put a constant 0
    // in their SO bit, and nothing keeps, writes back or reads again a copy of either.
    bool xer_sticky_zero = false;
    // Nothing in the program writes r2 or r13 (the EABI's small data bases, set once at start-up):
    // they are these constants wherever lifted code runs, and the code names the values instead
    // of the registers (no local, no write-back; an access off either is to a known address).
    bool small_data_fixed = false;
    uint32_t r2_value = 0, r13_value = 0;
    // With small_data_fixed: the word at an address of the second small data area (r2's), where the compiler puts
    // the constants a function names, if no lifted function stores through r2; else nothing.
    std::function<std::optional<uint32_t>(uint32_t)> constant;
    // GQR0 is 0 (float pairs) for as long as any lifted code runs: nothing in the program writes it
    // (the SDK's context switch leaves it out for that reason), and a Cpu starts with it.
    bool gqr0_zero = false;
    std::function<bool(uint32_t)> is_function;          // a known function start (tail and call targets)
    std::function<bool(uint32_t)> outside_image;        // not in the DOL's image: a `bla` there goes to the dispatcher
    // What a called function, with all it calls, may touch (close_over_calls); null, or a null
    // answer: everything, and every register goes back and forth around the call.
    std::function<const RegSet*(uint32_t)> callee_regs;
    // The whole program's register liveness (liveness.hpp): which registers anything can still read
    // where this function returns, and after each of its instructions; what its callees need and
    // leave (null for one unknown), and what a call through a register may need. A register no
    // one reads again isn't written back. Without it (exit_live null): all of them may be.
    const Regs* exit_live = nullptr;
    std::vector<Regs> live_after;
    std::function<const CalleeFacts*(uint32_t)> callee_facts;
    Regs indirect_uses = Regs::all();
    bool check_stack = false;                           // stop the program if this function returns with another r1 (Liveness::find_stack)
    // The instructions of a function that only saves r14 to r31 or f14 to f31 at r11, or loads them, from the one
    // it is entered at (the compiler's _savegpr_26 and the like); else none.
    std::function<std::vector<ppc::Insn>(uint32_t)> frame_code;
    Regs pointers_keep;                                 // what every function a call through a register can reach returns with as it was
    Regs keep_checked;                                  // of check_stack: the registers it tests as well as it returns
    bool check_kept = false;                            // (a test's build: each function that restores registers tests them as it returns)
    // The function a call through a register nearly always goes to, by the call's address; 0: not known.
    std::function<uint32_t(uint32_t)> steady_call;
    std::function<DirectEntry(uint32_t)> direct;        // how a function is called directly, this one too (with exit_live only)
    // Whether the load or store at this address is one a frame waits at for memory (cold_loads.hpp): it tells the
    // runtime's trail its address first (qilin/rt/ahead.hpp).
    std::function<bool(uint32_t)> cold_load;
    bool poison = false;                                // (a test's build: registers left stale hold garbage instead)
    // Single mode's double version as the function's own instructions, for the runtime's interpreter
    // (cpu.hpp, run_double), and not compiled: for the functions no race runs, whose double versions
    // are a quarter of the compiler's time and hardly ever taken.
    bool interpret_double = false;
    // Single mode's quantised loads and stores as calls (cpu.hpp, kPsqIntsByCall): the switch over the four
    // integer types at each of a movie decoder's hundreds makes a third of a minute of compiling.
    bool ints_by_call = false;
    bool shared_checks = true;                          // one test of the slow range for a block's accesses through one register
    // A call target that is pure (idle.hpp), with its effects: lets poll loops call getters.
    std::function<bool(uint32_t, RegEffects&)> pure_call;
};

// What single mode makes of a function's floats (Liveness::find_floats), given LiftInput::direct as it is so far.
struct FloatFacts {
    bool pure = false;               // single mode, and nothing in it can go over to the double version but its arguments
    uint32_t args = 0;               // f1 to f8: read before written, so that they must hold singles (pure only)
    bool returns_f1 = false;         // f1's ps0 is a single of its own wherever it returns (pure only)
    std::vector<uint32_t> f1_wanted;  // the callees whose f1 it reads as a single
};
FloatFacts float_facts(const LiftInput& f);

struct Lifted {
    bool ok = false;
    bool single = false;  // in single mode (its floating point in floats)
    std::string code;   // the definition, when ok
    std::string why;    // why not, when !ok: the first instruction outside the slice
    uint32_t why_at = 0;
};

std::string fn_name(uint32_t address);  // "fn_80004000"

// Is this instruction in the current slice?
bool in_slice(const ppc::Insn& in, std::string* why = nullptr);

Lifted lift(const LiftInput& f);

// For LiftInput::callee_regs: each function's summary, then the sets closed over the call
// graph (a callee with no summary makes its callers' sets "all").
CallSummary summarize(const LiftInput& f);
std::map<uint32_t, RegSet> close_over_calls(const std::map<uint32_t, CallSummary>& summaries);

// The input for one of Cfg's functions.
LiftInput lift_input(const Cfg& cfg, const Function& f);

}  // namespace qilin
