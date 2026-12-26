// Which registers something can still read: over the whole program, call by call.
//
// The guest's registers live in the Cpu between functions (cpu.hpp), so a lifted function must
// store there, before it returns, whatever its caller may read, and, before it calls, whatever the
// callee may. Most of what a function leaves in the volatile registers nobody ever looks at. This
// works out what that is, from the instructions alone. No calling convention is assumed:
//
// - a function's *uses* are the registers it, or anything it calls, reads before writing them, on
//   some path; its *must* those written on every path to its return;
// - live after a call: what the code after it can read before writing; and live at a function's
//   return: that of every place it can return to. One whose address the program holds somewhere may be
//   called through a pointer, so it also returns to every call through a register, anywhere in
//   the program; and any may be called by native code, and returns into that.
//
// Native code is the one thing the instructions don't show; it keeps to this contract, which is
// the calling convention's (docs/recompiler-core.md, "Registers nobody reads again"):
// - a native function put in place of one of the game's reads no register but native_uses(), and
//   the FPRs the original reads;
// - it returns with r1 as it was;
// - after native code has called the game's code, neither it nor the code it returns to reads a
//   register but native_reads_back(): the volatile rest holds nothing once native code has run.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <vector>

#include "cfg.hpp"
#include "dol.hpp"
#include "lift.hpp"

namespace qilin {

// r1 to r10, r13 to r31 and LR; f1 to f8 where the original's own code can't say.
Regs native_uses(bool original_known);
// r1 to r4, r13 to r31, CR2 to CR4, f1 (its ps0: no function returns a pair in it to native code)
// and both halves of f14 to f31.
Regs native_reads_back();

// One function of the program, as it runs.
struct ProgramFunction {
    CallSummary summary;     // of the game's own instructions (summarize)
    bool known = false;      // ... which could all be lifted; if not, the summary says nothing
    bool native = false;     // calls of its address go to native code (a plan's replace, drop or wrap)
    bool runs = false;       // its lifted body runs (a plan's lift or wrap)
    bool pointed = true;     // its address is somewhere in the program's data or built by its code, so
    bool steady = false;   // LiftInput::steady_call names it: it is called by name as well
                             // that a call through a register can reach it
};

class Liveness {
public:
    // `callers`: what whoever calls the program's functions from outside it reads after them.
    explicit Liveness(const std::map<uint32_t, ProgramFunction>& program, const Regs& callers = native_reads_back());

    // The registers something may read where the lifted body of `function` returns.
    const Regs& exit(uint32_t function) const { return nodes_.at(function).exit; }
    // Live after each instruction of it.
    std::vector<Regs> after(uint32_t function) const;
    // What a call to `function` needs and leaves; null if the program has no such function.
    const CalleeFacts* facts(uint32_t function) const;
    // What a call through a register may need: the uses of any function a pointer can hold.
    const Regs& indirect_uses() const { return indirect_uses_; }
    // What the return of a function that a pointer can reach leaves readable, for the callers no one knows.
    const Regs& unknown_callers() const { return unknown_callers_; }

    // Whether a call of `function`, or (0) any call through a register, returns with r1 as it was.
    bool keeps_stack(uint32_t function) const { return function ? nodes_.at(function).keeps_stack : pointers_keep_stack_; }
    // And which of r14 to r31 and f14 to f31 as they were.
    const Regs& keeps(uint32_t function) const { return function ? nodes_.at(function).keeps : pointers_keep_; }

    // How the program's lifted code calls `function` (lift.hpp): none for one that is native code, or
    // that none calls by its address.
    DirectEntry direct(uint32_t function) const;
    // Finds which functions take and return floats in registers (DirectEntry::floats). `input` makes a
    // function's LiftInput, all but what give() adds.
    // `each` runs work(0) to work(count - 1), in any order, on several threads if it likes.
    using Each = std::function<void(size_t count, const std::function<void(size_t)>& work)>;
    static void one_by_one(size_t count, const std::function<void(size_t)>& work) {
        for (size_t k = 0; k < count; ++k) work(k);
    }
    void find_floats(const std::function<LiftInput(uint32_t)>& input, const Each& each = one_by_one);
    // One that must be entered through the Cpu all the same (native code runs first).
    void no_direct(uint32_t function) { nodes_.at(function).direct = {}, nodes_.at(function).by_name = false; }
    void set_leaf(uint32_t function) { nodes_.at(function).direct.leaf = true; }

    // All of it into a function's input.
    void give(LiftInput& input) const;

private:
    struct Node {
        const ProgramFunction* fn = nullptr;
        CalleeFacts facts;       // of a call to the address (native code's, if it is native)
        CalleeFacts body;        // of the lifted body
        Regs exit;
        std::vector<Regs> in;    // live before each instruction
        std::vector<uint32_t> callers;
        DirectEntry direct;
        bool by_name = false;  // called by name, and may be entered directly
        bool keeps_stack = false, check_stack = false;
        Regs keeps, checked;
        bool queued = false;
    };
    void find_must();
    void find_may();
    void find_stack();
    void find_kept();
    void find_live(bool returns);
    void find_direct();
    Regs out_of(const Node& n, size_t k) const;
    bool solve(Node& n, bool returns);

    std::map<uint32_t, Node> nodes_;
    bool pointers_keep_stack_ = false;
    Regs pointers_keep_;
    Regs indirect_uses_, unknown_callers_, callers_;
};

// Every address of code in the program's data, or that its code builds in a register: what a call
// through a register can reach (ProgramFunction::pointed), as the function discovery takes it too.
std::set<uint32_t> pointed_code(const Cfg& cfg, const Dol& dol);

}  // namespace qilin
