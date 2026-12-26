#include "liveness.hpp"

#include <algorithm>
#include <bit>
#include <deque>
#include <functional>
#include <set>
#include <utility>

namespace qilin {

namespace {
constexpr uint64_t gprs(unsigned from, unsigned to) { return ((uint64_t{1} << (to + 1)) - 1) & ~((uint64_t{1} << from) - 1); }
constexpr uint64_t kLrBit = uint64_t{1} << 40;
}  // namespace

Regs native_uses(bool original_known) {
    return {gprs(1, 10) | gprs(13, 31) | kLrBit, original_known ? 0 : gprs(1, 8)};
}
Regs native_reads_back() {
    return {gprs(1, 4) | gprs(13, 31) | gprs(34, 36), gprs(1, 1) | gprs(14, 31) | gprs(14, 31) << 32};
}

Liveness::Liveness(const std::map<uint32_t, ProgramFunction>& program, const Regs& callers) : callers_(callers) {
    for (const auto& [a, f] : program) nodes_[a].fn = &f;
    for (const auto& [a, f] : program)
        if (f.known)
            for (uint32_t callee : f.summary.callees)
                if (const auto it = nodes_.find(callee); it != nodes_.end()) it->second.callers.push_back(a);
    find_must();
    find_may();
    find_stack();
    find_kept();
    // Uses first (nothing live at a return); then what is live at each return, on top of that.
    for (auto& [a, n] : nodes_)
        if (n.fn->known) n.in.assign(n.fn->summary.flow.size(), Regs{});
    find_live(false);
    find_live(true);
    find_direct();
}

// Written on every path from the entry to a return: forwards over each function, from "everything"
// down. A call through a register, or of native code, writes nothing for sure.
void Liveness::find_must() {
    for (auto& [a, n] : nodes_) {
        n.body.must = n.fn->known ? Regs::all() : Regs{};
        n.facts.must = n.fn->native ? Regs{} : n.body.must;
    }
    std::deque<uint32_t> work;
    for (auto& [a, n] : nodes_)
        if (n.fn->known) work.push_back(a), n.queued = true;
    std::vector<Regs> in;
    while (!work.empty()) {
        Node& n = nodes_.at(work.front());
        work.pop_front();
        n.queued = false;
        const CallSummary& s = n.fn->summary;
        in.assign(s.flow.size(), Regs::all());
        if (!in.empty()) in[0] = {};
        Regs leaves = Regs::all();
        const auto called = [&](uint32_t callee) {
            const auto it = nodes_.find(callee);
            return it == nodes_.end() ? Regs{} : it->second.facts.must;
        };
        for (bool changed = true; changed;) {
            changed = false;
            leaves = Regs::all();
            for (size_t k = 0; k < s.flow.size(); ++k) {
                const Flow& f = s.flow[k];
                Regs out = in[k] | f.def;
                if (f.way == Flow::kReturn || f.way == Flow::kTailIndirect) leaves &= out;
                else if (f.way == Flow::kTail) leaves &= out | called(f.callee);
                else if (f.way == Flow::kCall && !f.maybe) out |= called(f.callee);
                for (uint32_t t : s.next[k])
                    if (const Regs both = in[t] & out; !(both == in[t])) in[t] = both, changed = true;
            }
        }
        if (leaves == n.body.must) continue;
        n.body.must = leaves;
        if (n.fn->native) continue;
        n.facts.must = leaves;
        for (uint32_t c : n.callers)
            if (Node& m = nodes_.at(c); m.fn->known && !m.queued) work.push_back(c), m.queued = true;
    }
}

// Written on some path, by the function or anything it calls.
void Liveness::find_may() {
    std::deque<uint32_t> work;
    for (auto& [a, n] : nodes_) {
        n.body.may = n.fn->known ? n.fn->summary.writes : Regs::all();
        if (n.fn->known)
            for (const Flow& f : n.fn->summary.flow)
                if (f.way == Flow::kIndirect || f.way == Flow::kTailIndirect ||
                    ((f.way == Flow::kCall || f.way == Flow::kTail) && !nodes_.contains(f.callee)))
                    n.body.may = Regs::all();
        n.facts.may = n.fn->native ? Regs::all() : n.body.may;
        work.push_back(a), n.queued = true;
    }
    while (!work.empty()) {
        Node& n = nodes_.at(work.front());
        work.pop_front();
        n.queued = false;
        for (uint32_t c : n.callers) {
            Node& m = nodes_.at(c);
            const Regs more = m.body.may | n.facts.may;
            if (more == m.body.may) continue;
            m.body.may = more;
            if (m.fn->native) continue;
            m.facts.may = more;
            if (!m.queued) work.push_back(c), m.queued = true;
        }
    }
}

// Which functions return with r1 as it was: those whose own instructions do, and which call none that
// doesn't; from "all of them" down (a call that returns has only finitely many inside it). Where every
// function a pointer can hold does, calls through a register do too. r1 is then none of what the call
// may write: the caller's local stays good. A function that changes stacks and back (the SDK's audio
// callback: r1 kept in a global) can't be proven to by its instructions, and is made to: it tests r1
// as it returns, and stops the program if it isn't the one it was called with. (That needs one way out
// only, returns, and no single mode, whose double version may take over with the frame up.)
void Liveness::find_stack() {
    for (auto& [a, n] : nodes_) n.keeps_stack = n.fn->native || (n.fn->known && n.fn->summary.keeps_stack);
    for (auto& [a, n] : nodes_) {
        if (n.keeps_stack || !n.fn->known || n.fn->summary.own.fpr0 || n.fn->summary.own.fpr1) continue;
        n.keeps_stack = n.check_stack = std::ranges::none_of(n.fn->summary.flow, [](const Flow& f) { return f.way == Flow::kTail || f.way == Flow::kTailIndirect; });
    }
    pointers_keep_stack_ = true;
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& [a, n] : nodes_) {
            if (!n.keeps_stack) {
                if (n.fn->pointed && pointers_keep_stack_) pointers_keep_stack_ = false, changed = true;
                continue;
            }
            if (n.fn->native) continue;
            for (const Flow& f : n.fn->summary.flow) {
                const auto it = nodes_.find(f.callee);
                const bool call = f.way != Flow::kNone && f.way != Flow::kReturn;
                if (call && !(f.callee && it != nodes_.end() ? it->second.keeps_stack : pointers_keep_stack_)) n.keeps_stack = false, changed = true;
            }
        }
    }
    constexpr Regs kSp{uint64_t{1} << 1, 0};
    for (auto& [a, n] : nodes_)
        if (n.keeps_stack) n.facts.may = n.facts.may - kSp, n.body.may = n.body.may - kSp;
}

// The same for the registers a callee gives back, r14 to r31 and f14 to f31: those its own instructions
// restore (CallSummary::keeps) and everything it calls does. They are the caller's locals across the call,
// and neither stored again nor loaded: only the callee, which saves them, reads the Cpu's.
void Liveness::find_kept() {
    constexpr uint64_t kSaved = gprs(14, 31);
    for (auto& [a, n] : nodes_) {
        n.keeps = n.fn->native ? Regs{kSaved, kSaved | kSaved << 32} : Regs{};
        if (n.fn->known && n.fn->runs) n.keeps = n.fn->summary.keeps;
        // (One that has to test r1 can't be followed through its frame: it tests what else it writes, too.)
        if (n.check_stack) n.checked = n.fn->summary.writes & Regs{kSaved, 0}, n.keeps |= n.checked;
    }
    pointers_keep_ = {kSaved, kSaved | kSaved << 32};
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& [a, n] : nodes_) {
            Regs keeps = n.keeps;
            if (n.fn->known && n.fn->runs)
                for (const Flow& f : n.fn->summary.flow) {
                    if (f.way == Flow::kNone || f.way == Flow::kReturn || f.frame) continue;
                    const auto it = f.callee ? nodes_.find(f.callee) : nodes_.end();
                    keeps &= it != nodes_.end() ? it->second.keeps : f.callee ? Regs{} : pointers_keep_;
                }
            if (!(keeps == n.keeps)) n.keeps = keeps, changed = true;
            if (const Regs all = pointers_keep_ & keeps; n.fn->pointed && !(all == pointers_keep_)) pointers_keep_ = all, changed = true;
        }
    }
    for (auto& [a, n] : nodes_) n.facts.may = n.facts.may - n.keeps, n.body.may = n.body.may - n.keeps;
}

Regs Liveness::out_of(const Node& n, size_t k) const {
    Regs out;
    for (uint32_t t : n.fn->summary.next[k]) out |= n.in[t];
    return out;
}

// Backwards over one function to a fixed point; true if what is live at its entry grew. With
// `returns`, n.exit is live where it returns; without, nothing is (its uses).
bool Liveness::solve(Node& n, bool returns) {
    const CallSummary& s = n.fn->summary;
    const Regs exit = returns ? n.exit : Regs{};
    const Regs before = n.in.empty() ? Regs{} : n.in[0];
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = s.flow.size(); k-- > 0;) {
            const Flow& f = s.flow[k];
            Regs live = out_of(n, k);
            const auto through = [&](const Regs& after) {
                if (f.way == Flow::kIndirect || f.way == Flow::kTailIndirect) return indirect_uses_ | after;
                const auto it = nodes_.find(f.callee);
                return it == nodes_.end() ? Regs::all() : it->second.facts.uses | (after - it->second.facts.must);
            };
            switch (f.way) {
            case Flow::kNone: break;
            case Flow::kCall: case Flow::kIndirect: live = f.maybe ? live | through(live) : through(live); break;
            case Flow::kReturn: live |= exit; break;
            case Flow::kTail: case Flow::kTailIndirect: live |= through(exit); break;
            }
            live = f.use | (live - f.def);
            if (const Regs in = n.in[k] | live; !(in == n.in[k])) n.in[k] = in, changed = true;
        }
    }
    return !n.in.empty() && !(n.in[0] == before);
}

void Liveness::find_live(bool returns) {
    std::deque<uint32_t> work;
    const auto queue = [&](uint32_t a, Node& n) {
        if (n.fn->known && !n.queued) work.push_back(a), n.queued = true;
    };
    if (!returns) {
        // What each function reads before writing it, with nothing live at its returns.
        for (auto& [a, n] : nodes_) {
            if (n.fn->native) n.facts.uses = native_uses(n.fn->known);
            else if (!n.fn->known) n.facts.uses = Regs::all();
            if (n.fn->pointed) indirect_uses_ |= n.facts.uses;
            queue(a, n);
        }
        while (!work.empty()) {
            Node& n = nodes_.at(work.front());
            work.pop_front();
            n.queued = false;
            if (!solve(n, false)) continue;
            n.body.uses = n.in[0];
            // (Native code in its place: the floating-point arguments the original takes; the general
            // registers by the contract, whatever scratch register the original's code looked into.)
            n.facts.uses |= n.fn->native ? Regs{0, n.body.uses.f} : n.body.uses;
            for (uint32_t c : n.callers) queue(c, nodes_.at(c));
            if (const Regs all = indirect_uses_ | n.facts.uses; n.fn->pointed && !(all == indirect_uses_)) {
                indirect_uses_ = all;
                for (auto& [a, m] : nodes_)
                    if (m.fn->known && m.fn->summary.own.all) queue(a, m);
            }
        }
        return;
    }
    // From the callers down: a function's returns see what its callers' code after the call reads.
    // Only bodies that run are callers.
    unknown_callers_ = callers_;
    for (auto& [a, n] : nodes_) {
        if (!n.fn->runs) continue;
        n.exit = callers_;  // (unknown_callers_, where a pointer can reach it: below as they grow)
        queue(a, n);
    }
    while (!work.empty()) {
        const uint32_t at = work.front();
        Node& n = nodes_.at(at);
        work.pop_front();
        n.queued = false;
        solve(n, true);
        Regs unknown = unknown_callers_;
        const auto returns_to = [&](const Flow& f, const Regs& live) {
            const auto it = f.callee ? nodes_.find(f.callee) : nodes_.end();
            if (it == nodes_.end()) {  // (through a register)
                unknown |= live;
                return;
            }
            // (Native code in its place reads native_reads_back, which every return sees; around the
            // original, it hands on what that returns.)
            if (it->second.fn->native && !it->second.fn->runs) return;
            Node& m = it->second;
            if (const Regs exit = m.exit | live; !(exit == m.exit)) {
                m.exit = exit;
                queue(it->first, m);
            }
        };
        for (size_t k = 0; k < n.fn->summary.flow.size(); ++k) {
            const Flow& f = n.fn->summary.flow[k];
            if (f.way == Flow::kCall || f.way == Flow::kIndirect) returns_to(f, out_of(n, k));
            else if (f.way == Flow::kTail || f.way == Flow::kTailIndirect) returns_to(f, n.exit);
        }
        if (unknown == unknown_callers_) continue;
        unknown_callers_ = unknown;
        for (auto& [a, m] : nodes_)
            if (m.fn->runs && m.fn->pointed && !((m.exit | unknown) == m.exit)) m.exit |= unknown, queue(a, m);
    }
}

// The arguments are the first kMostArgs of r3 to r10 that a function reads before writing and names
// itself, or hands on to one that takes them so (a register it doesn't name is better left in the
// Cpu). More than that go through the host's memory anyway.
void Liveness::find_direct() {
    constexpr int kMostArgs = 5;
    std::set<uint32_t> called;
    for (const auto& [a, n] : nodes_) {
        if (n.fn->steady) called.insert(a);
        if (n.fn->runs)
            for (const Flow& f : n.fn->summary.flow)
                if (f.way == Flow::kCall || f.way == Flow::kTail) called.insert(f.callee);
    }
    for (int round = 0; round < 3; ++round)
        for (auto& [a, n] : nodes_) {
            if (n.fn->native || !n.fn->runs || !n.fn->known || !called.contains(a)) continue;
            n.by_name = true;
            uint64_t named = n.fn->summary.own.gpr | (n.fn->summary.own.other >> 8 & 1 ? DirectEntry::kLr : 0);
            for (const Flow& f : n.fn->summary.flow)
                if (const auto it = nodes_.find(f.callee); (f.way == Flow::kCall || f.way == Flow::kTail) && it != nodes_.end()) named |= it->second.direct.args;
            uint64_t args = n.facts.uses.g & named & 0x7F8u;
            while (std::popcount(args) > kMostArgs) args &= ~std::bit_floor(args);
            const bool quiet = n.fn->summary.quiet;
            if (!quiet && n.keeps_stack) args |= 1u << 1;
            args |= n.facts.uses.g & named & DirectEntry::kLr;
            n.direct = {args, ((n.facts.may & n.exit).g >> 3 & 1) != 0, quiet};
        }
}

// From none up: a function that calls one whose f1 comes back as a float needs no check of it, and may
// so become one that never goes over to its double version. One that stops qualifying (an argument it
// now has to give as a float is a double on some path) is left out for good, so this ends.
void Liveness::find_floats(const std::function<LiftInput(uint32_t)>& input, const Each& each) {
    struct Work {
        uint32_t start = 0;
        Node* node = nullptr;
        LiftInput in;
        FloatFacts facts;
        bool single = false, out = false, again = true;
    };
    std::vector<Work> all;
    for (auto& [a, n] : nodes_)
        if (n.fn->runs && n.fn->known) all.push_back({.start = a, .node = &n, .in = {}, .facts = {}});
    each(all.size(), [&](size_t k) {
        Work& w = all[k];
        w.in = input(w.start);
        give(w.in);
        w.single = lift(w.in).single;
        if (!w.single) w.in = {};
    });
    std::erase_if(all, [](const Work& w) { return !w.single; });
    for (bool changed = true; changed;) {
        changed = false;
        each(all.size(), [&](size_t k) {
            if (std::exchange(all[k].again, false)) all[k].facts = float_facts(all[k].in);
        });
        std::set<uint32_t> wanted, moved;
        for (const Work& w : all) wanted.insert(w.facts.f1_wanted.begin(), w.facts.f1_wanted.end());
        for (Work& w : all) {
            DirectEntry& e = w.node->direct;
            const bool had = e.has_floats(), pure = w.node->by_name && w.facts.pure && !w.out;
            const uint32_t args = pure ? w.facts.args : 0;
            // (Once it returns f1 it goes on doing so: its callers no longer say they want it.)
            const bool result = pure && w.facts.returns_f1 && (e.float_result || wanted.contains(w.start));
            if (args == e.floats && result == e.float_result) continue;
            if (had && ((e.floats & ~args) || (e.float_result && !result))) w.out = true, e.floats = 0, e.float_result = false;
            else e.floats = args, e.float_result = result;
            moved.insert(w.node->callers.begin(), w.node->callers.end());
        }
        // (What is known of a function depends on how its callees are called.)
        for (Work& w : all)
            if (moved.contains(w.start)) w.again = changed = true;
    }
}

DirectEntry Liveness::direct(uint32_t function) const {
    const auto it = nodes_.find(function);
    return it == nodes_.end() ? DirectEntry{} : it->second.direct;
}

std::vector<Regs> Liveness::after(uint32_t function) const {
    const Node& n = nodes_.at(function);
    std::vector<Regs> v(n.in.size());
    for (size_t k = 0; k < v.size(); ++k) v[k] = out_of(n, k);
    return v;
}

const CalleeFacts* Liveness::facts(uint32_t function) const {
    const auto it = nodes_.find(function);
    return it == nodes_.end() ? nullptr : &it->second.facts;
}

void Liveness::give(LiftInput& input) const {
    const auto it = nodes_.find(input.start);
    if (it == nodes_.end() || !it->second.fn->known || !it->second.fn->runs) return;
    input.exit_live = &it->second.exit;
    input.live_after = after(input.start);
    input.callee_facts = [this](uint32_t callee) { return facts(callee); };
    input.indirect_uses = indirect_uses_;
    input.pointers_keep = pointers_keep_ | Regs{uint64_t{pointers_keep_stack_} << 1, 0};
    input.check_stack = it->second.check_stack, input.keep_checked = it->second.checked;
    input.direct = [this](uint32_t callee) { return direct(callee); };
}

std::set<uint32_t> pointed_code(const Cfg& cfg, const Dol& dol) {
    std::set<uint32_t> at{dol.entry};
    for (const auto& [start, f] : cfg.functions()) at.insert(f.imm_ptrs.begin(), f.imm_ptrs.end());
    for (const DolSection& s : dol.sections)
        for (uint32_t a = (s.address + 3) & ~3u; !s.text && a + 4 <= s.end(); a += 4)
            if (const uint32_t v = dol.u32(a); cfg.in_text(v)) at.insert(v);
    return at;
}

}  // namespace qilin
