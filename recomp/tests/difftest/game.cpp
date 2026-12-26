// qilin_game_difftest: the game's own functions, lifted with the library plan,
// each run against the reference interpreter (ref.cpp) from the same states.
//
//   qilin_game_difftest <main.dol> [--trials n] [--seed n] [--steps n] [--only address] [--data symbols-data.txt]
//   qilin_game_difftest <main.dol> --times file [--reps n] [--trials n]
//   qilin_game_difftest <main.dol> --thp movie.thp [--frames n] [--reps n]
//   qilin_game_difftest <main.dol> --natives trials [--seed n] [--only address] [--all-registers 1] | --time rounds
//
// Where qilin_difftest checks each instruction alone, this checks what the
// lifter makes of whole functions: its register model across calls, branches,
// jump tables, tail calls, falling into the next function, single mode and
// the write-backs on every way out. The interpreter runs first, on the DOL's
// image with everything around it made to look like a running game's memory:
// a heap of 64-byte objects whose first word is mostly a vtable of the image,
// the rest pointers to other objects, small numbers, floats and function
// addresses; BSS and the stack likewise; and the first megabyte of the address
// space backed too, so that a null or small "pointer" reads something on both
// sides instead of ending the run. Each function's arguments follow its own
// first use of them: a register it loads through gets an object, one it
// compares with a small constant a number near it.
//
// A run counts when it comes back to its caller (or traps) having stayed
// inside that memory and inside the program; then the lifted function runs
// from the same state, and every register and every byte of memory must
// agree. Code the plan replaces or drops, and the few functions the lifter
// refuses, return at once on both sides (the lifted thunk calls a hook that
// does nothing here). Runs that go astray are skipped and counted.
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#endif
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <thread>
#endif

#include "cfg.hpp"
#include "dol.hpp"
#include "functions.hpp"
#include "lift.hpp"
#include "native_cases.hpp"
#include "liveness.hpp"
#include "qilin/rt/cpu.hpp"
#include "qilin/rt/memory.hpp"
#include "ref.hpp"

using namespace qilin;
using ppc::Insn;
using ppc::Op;

namespace {

// The test's memory: the image low in it, then soup. Above the heap, a zone
// of function addresses (a stand-in vtable) and the stack. And [0, kLow).
constexpr uint32_t kLo = 0x80000000u, kHi = 0x80800000u, kSize = kHi - kLo;
constexpr uint32_t kLow = 0x100000u;
constexpr uint32_t kHeapLo = 0x80480000u, kHeapHi = 0x80700000u, kObject = 0x40u;
constexpr uint32_t kVtableLo = 0x80700000u, kVtableHi = 0x80740000u;
constexpr uint32_t kStackTop = 0x807F0000u;
constexpr uint32_t kReturn = 0xFFFFFFFCu;  // LR on entry: back to the test
constexpr uint32_t kPage = 4096;

struct Trapped {
    uint32_t pc;
};
struct Astray {  // the lifted code did what the interpreter's run rules out
    std::string what;
};

// What the interpreter needs to know of the program, by text word.
enum : uint8_t { kStart = 1, kNoBody = 2, kTable = 4, kAbsent = 8 };  // kNoBody: replaced, dropped or not liftable: returns at once
// (kAbsent: no function in the table: a build with some of the generated files only, for a quick look at those.)
struct Program {
    uint32_t text_lo = 0, text_hi = 0;
    std::vector<Insn> code;
    std::vector<uint8_t> flags;
    std::map<uint32_t, std::vector<uint32_t>> tables;  // by the bctr's address: targets, sorted

    bool in_text(uint32_t a) const { return a >= text_lo && a < text_hi && a % 4 == 0 && code[(a - text_lo) / 4].valid(); }
    size_t index(uint32_t a) const { return (a - text_lo) / 4; }
    bool function(uint32_t a) const { return a >= text_lo && a < text_hi && a % 4 == 0 && (flags[index(a)] & kStart); }
};

// What a replaced function does, for the few the movie decoder needs (--thp); the same on both
// sides. Null: every replaced function returns at once.
void (*g_native)(uint32_t function, uint32_t* gpr, uint8_t* mem) = nullptr;

enum class End { Returned, Trap, Skipped, Broken };
struct Outcome {
    End end = End::Skipped;
    const char* why = "";
    uint32_t pc = 0;
};

// Where the functions of a run have put their callers' r14 to r31 and f14 to f31. The lifted code relies on a
// function giving those back (liveness.hpp, find_kept), which it proves from the instructions, all but one thing:
// that no pointer writes over them in the frame. A run on random arguments in which one does (a digit loop
// that runs on past its buffer) returns with garbage on the console, and is none the two can be compared on. Only
// that: a slot written by a store that isn't the stack pointer's, and then loaded again with other bytes than were saved.
class Frames {
public:
    // Before an instruction: false if it loads back a register that a pointer wrote over.
    bool loads(const Insn& in, const ref::State& s) const {
        const bool wide = in.op == Op::lfd;
        if (!(in.op == Op::lwz || in.op == Op::lmw || wide) || in.rd() < 14 || !stack_base(in)) return true;
        const uint32_t from = s.gpr[in.ra()] + static_cast<uint32_t>(in.simm()), to = from + (wide ? 8 : in.op == Op::lmw ? 4 * (32 - in.rd()) : 4);
        return std::ranges::none_of(saved_, [&](const Saved& w) {
            return w.hurt && from < w.from + w.bytes.size() && w.from < to && !std::equal(w.bytes.begin(), w.bytes.end(), s.mem + w.from);
        });
    }
    // After one that stored [from, to).
    void stored(const Insn& in, uint32_t from, uint32_t to, const ref::State& s) {
        const uint32_t stack = s.gpr[1];
        std::erase_if(saved_, [&](const Saved& w) { return w.from < stack; });  // (frames given up)
        const unsigned reg = in.rd() + (in.op == Op::stfd ? 32u : 0u);
        const bool save = (in.op == Op::stw || in.op == Op::stmw || in.op == Op::stfd) && in.rd() >= 14 && stack_base(in);
        // (The first of each in a frame is the caller's; one stored again is a value of the function's own.)
        if (save && std::ranges::none_of(saved_, [&](const Saved& w) { return w.reg == reg && w.stack == stack; })) {
            saved_.push_back({from, stack, reg, false, {s.mem + from, s.mem + to}});
            return;
        }
        if (in.ra() == 1) return;  // (the function's own doing, which the proof has looked at)
        for (Saved& w : saved_) w.hurt = w.hurt || (from < w.from + w.bytes.size() && w.from < to);
    }

private:
    static bool stack_base(const Insn& in) { return in.ra() == 1 || in.ra() == 11; }  // (r11: the save and restore routines')
    struct Saved {
        uint32_t from, stack;
        unsigned reg;  // 32 + n: FPR n
        bool hurt;
        std::vector<uint8_t> bytes;
    };
    std::vector<Saved> saved_;
};

Outcome interpret(ref::State& s, const Program& p, uint32_t entry, unsigned max_steps, std::vector<uint32_t>& executed) {
    Frames frames;
    std::vector<uint32_t> returns;  // where each call in progress comes back to
    uint32_t pc = entry;
    auto skip = [&](const char* why) { return Outcome{End::Skipped, why, pc}; };
    for (unsigned steps = 0; steps < max_steps; ++steps) {
        if (!p.in_text(pc)) return skip("left the code");
        const size_t i = p.index(pc);
        if (p.flags[i] & kAbsent) return skip("came to code left out of this build");
        const bool no_body = (p.flags[i] & kStart) && (p.flags[i] & kNoBody);
        const Insn in = no_body ? ppc::decode(0x4E800020u) : p.code[i];  // (a blr)
        if (!no_body) executed.push_back(static_cast<uint32_t>(i));
        else if (g_native) g_native(pc, s.gpr, s.mem);
        const unsigned bo = in.rd(), bi = in.ra();
        // A call: the lifted code calls the function and carries on at `back`.
        auto call = [&](uint32_t target, uint32_t back) {
            returns.push_back(back);
            pc = target;
        };
        switch (in.op) {
        case Op::b: {
            const uint32_t target = in.branch_target(pc);
            if (!in.lk()) {
                pc = target;
                break;
            }
            s.lr = pc + 4;
            if (target == pc + 4) pc += 4;  // reads the PC
            else if (!p.in_text(target)) return skip("called outside the code");
            else call(target, pc + 4);
            break;
        }
        case Op::bc: {
            const uint32_t target = in.branch_target(pc);
            const bool taken = ref::branch_taken(s, bo, bi);
            if (in.lk()) s.lr = pc + 4;
            if (!taken || target == pc + 4) pc += 4;
            else if (in.lk()) call(target, pc + 4);
            else pc = target;
            break;
        }
        case Op::bclr: {
            const uint32_t target = s.lr & ~3u;
            const bool taken = ref::branch_taken(s, bo, bi);
            if (in.lk()) s.lr = pc + 4;
            if (!taken) {
                pc += 4;
            } else if (in.lk()) {
                if (!p.function(target)) return skip("indirect call to something that isn't a function");
                call(target, pc + 4);
            } else if (returns.empty()) {
                // A lifted function returns to its caller whatever LR holds; only a run where
                // LR says the same is one the two can be compared on.
                if (target != kReturn) return skip("returned somewhere else");
                return {End::Returned, "", pc};
            } else {
                if (target != returns.back()) return skip("returned somewhere else");
                pc = returns.back();
                returns.pop_back();
            }
            break;
        }
        case Op::bcctr: {
            if (p.flags[i] & kTable) {  // a switch: an address outside its table traps
                const std::vector<uint32_t>& t = p.tables.at(pc);
                if (!std::ranges::binary_search(t, s.ctr)) return {End::Trap, "", pc};
                pc = s.ctr;
                break;
            }
            const bool taken = ref::branch_taken(s, bo, bi);
            const uint32_t target = s.ctr & ~3u;
            if (in.lk()) s.lr = pc + 4;
            if (!taken) {
                pc += 4;
            } else {
                if (!p.function(target)) return skip("indirect call to something that isn't a function");
                if (in.lk()) call(target, pc + 4);
                else pc = target;  // a tail call
            }
            break;
        }
        default:
            if (!frames.loads(in, s)) return skip("loaded a saved register that a pointer wrote over");
            s.stored_from = s.stored_to = 0;
            if (!ref::step(s, in, pc)) return {End::Broken, "the reference doesn't know an instruction of a lifted function", pc};
            if (s.fault) return skip("touched memory outside the test's");
            if (s.trapped) return {End::Trap, "", pc};
            if (s.stored_from != s.stored_to) frames.stored(in, s.stored_from, s.stored_to, s);
            pc += 4;
            break;
        }
        if (returns.size() > 160) return skip("calls nested too deeply");
    }
    return skip("ran too long");
}

// The write-gather pipe on the lifted side: a buffer much longer than the room it says it has.
std::vector<uint8_t> g_pipe(1 << 16);
void pipe_write(rt::Cpu&, uint32_t v, unsigned size) {
    for (unsigned k = 0; k < size; ++k) *rt::g_pipe_at++ = static_cast<uint8_t>(v >> (8 * (size - 1 - k)));
}

// ---- the lifted side's hooks
uint32_t slow_read(rt::Cpu&, uint32_t a, unsigned) { throw Astray{std::format("loaded from {:08X}", a)}; }
void slow_write(rt::Cpu&, uint32_t a, uint32_t, unsigned) { throw Astray{std::format("stored to {:08X}", a)}; }
void on_call(rt::Cpu& c, uint32_t target) {
    const gen::FunctionEntry* b = gen::kFunctions;
    const gen::FunctionEntry* e = b + gen::kFunctionCount;
    const auto it = std::lower_bound(b, e, target, [](const gen::FunctionEntry& f, uint32_t a) { return f.address < a; });
    if (it == e || it->address != target) throw Astray{std::format("called {:08X}, which isn't a function", target)};
    it->fn(c);
}
void on_trap(rt::Cpu&, uint32_t pc, const char* why) {
    if (std::string_view(why).starts_with("not lifted")) return;  // a function the lifter refuses: returns at once here
    throw Trapped{pc};
}
void on_replaced(rt::Cpu& c, uint32_t f) {  // replaced or dropped code: returns at once here
    if (g_native) g_native(f, c.r, c.mem);
}
// (Loops' safe points: taken on every pass here, when --poll says so, to show they disturb nothing.)
const rt::CpuHooks kHooks{slow_read, slow_write, on_call, on_trap, on_replaced, [](rt::Cpu&) {}, [](rt::Cpu&) {}};

// The same for the whole program's runs: what the lifted code stores there, as it was stored. The room ends
// after a few bytes, now here and now there, so that every way a store can go is taken.
struct Pipe {
    std::vector<uint8_t> taken;
    uint8_t buffer[512 + 8];
    unsigned round = 0;
    void open(unsigned trial) {
        taken.clear(), round = trial;
        room();
    }
    void take() {
        taken.insert(taken.end(), buffer, rt::g_pipe_at);
        room();
    }
    void room() {
        static constexpr unsigned kRooms[] = {512, 7, 64, 3, 33, 512, 100, 16};
        rt::g_pipe_at = buffer, rt::g_pipe_end = buffer + kRooms[round++ % std::size(kRooms)];
    }
} g_rooms;
void pipe_write_rooms(rt::Cpu&, uint32_t value, unsigned size) {
    for (unsigned k = size; k-- > 0;) *rt::g_pipe_at++ = static_cast<uint8_t>(value >> (8 * k));
    if (rt::g_pipe_at >= rt::g_pipe_end) g_rooms.take();
}

uint32_t g_current = 0;
unsigned g_trial = 0;
void on_crash(int) {
    std::fprintf(stderr, "game difftest: the lifted fn_%08X crashed the host (trial %u): rerun with --only %08X\n", g_current, g_trial, g_current);
    std::_Exit(3);
}

uint32_t parse_u32(std::string_view s, int radix) {
    uint32_t v = 0;
    if (s.starts_with("0x") || s.starts_with("0X")) s.remove_prefix(2), radix = 16;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, radix);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        std::println(stderr, "game difftest: not a number: {}", s);
        std::exit(2);
    }
    return v;
}

// What a function first does with each GPR, read off its instructions in
// address order (not by path: a hint for choosing arguments, nothing more).
enum class Use : uint8_t { Unknown, Pointer, Index, Number };
struct ArgHints {
    Use use[32] = {};
    uint32_t bound[32] = {};  // Number: the constant it's compared with
};
ArgHints hints_of(const Function& f, const Cfg& cfg) {
    ArgHints h;
    bool seen[32] = {};
    for (uint32_t a : f.insns) {
        const Insn in = cfg.insn(a);
        const ppc::Spec& s = ppc::spec(in.op);
        if ((s.flags & ppc::kLk) && in.lk()) break;  // a call: the registers are the callee's from here
        bool d_form = false, has_rb = false, has_ra = false, has_rd = false;
        for (ppc::Opnd o : s.operands) {
            d_form |= o == ppc::Opnd::d_rA0 || o == ppc::Opnd::psq_d_rA0;
            has_rb |= o == ppc::Opnd::rB;
            has_ra |= o == ppc::Opnd::rA || o == ppc::Opnd::rA0;
            has_rd |= o == ppc::Opnd::rD;
        }
        has_ra |= d_form;
        const bool memory = (s.flags & (ppc::kLoad | ppc::kStore)) || in.op == Op::dcbz;
        auto first = [&](unsigned r, Use u, uint32_t bound = 0) {
            if (!seen[r]) h.use[r] = u, h.bound[r] = bound;
            seen[r] = true;
        };
        if (memory) {
            if (in.ra() != 0) first(in.ra(), Use::Pointer);
            if (!d_form && has_rb) first(in.rb(), in.ra() == 0 ? Use::Pointer : Use::Index);
        } else if ((in.op == Op::cmpi || in.op == Op::cmpli) && in.uimm() < 0x400) {
            first(in.ra(), Use::Number, in.uimm());
        }
        if (has_rd) seen[in.rd()] = true;
        if (has_ra) seen[in.ra()] = true;
        if (has_rb) seen[in.rb()] = true;
    }
    return h;
}

// The host's time, for --times: its cycle counter where there is one to read, or nanoseconds.
uint64_t ticks() {
#if defined(__x86_64__) || defined(_M_X64)
    return __rdtsc();
#else
    return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::println(stderr, "usage: qilin_game_difftest <main.dol> [--trials n] [--seed n] [--steps n] [--only address] [--data symbols-data.txt]");
        return 2;
    }
    unsigned trials = 8, max_steps = 20000;
    uint32_t seed = 20261125u, only = 0;
    std::string data_path, thp_path, time_path;
    unsigned thp_frames = 3, thp_reps = 5;
    bool natives = false, time_natives = false, all_registers = false;
    unsigned time_rounds = 40;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string_view o = argv[i];
        if (o == "--trials") trials = parse_u32(argv[i + 1], 10);
        else if (o == "--seed") seed = parse_u32(argv[i + 1], 10);
        else if (o == "--steps") max_steps = parse_u32(argv[i + 1], 10);
        else if (o == "--only") only = parse_u32(argv[i + 1], 16);
        else if (o == "--data") data_path = argv[i + 1];
        else if (o == "--poll") rt::g_poll_due = parse_u32(argv[i + 1], 10) != 0;
        else if (o == "--thp") thp_path = argv[i + 1];
        else if (o == "--times") time_path = argv[i + 1];
        else if (o == "--frames") thp_frames = parse_u32(argv[i + 1], 10);
        else if (o == "--reps") thp_reps = parse_u32(argv[i + 1], 10);
        else if (o == "--natives") natives = true, trials = parse_u32(argv[i + 1], 10);
        else if (o == "--all-registers") all_registers = parse_u32(argv[i + 1], 10) != 0;
        else if (o == "--time") time_natives = true, time_rounds = parse_u32(argv[i + 1], 10);
        else {
            std::println(stderr, "game difftest: unknown option {}", o);
            return 2;
        }
    }
    const auto dol = Dol::load(argv[1]);
    if (!dol) {
        std::println(stderr, "game difftest: {}", dol.error());
        return 1;
    }
    if (dol->image_end() > kHeapLo || dol->base() < kLo) {
        std::println(stderr, "game difftest: the image doesn't fit below the test's heap");
        return 1;
    }
    Cfg cfg(*dol);
    cfg.run();
    if (cfg.functions().size() != gen::kFunctionCount) {
        std::println(stderr, "game difftest: built from another main.dol ({} functions here, {} lifted)", cfg.functions().size(), gen::kFunctionCount);
        return 1;
    }

    Program p;
    for (const DolSection& s : dol->sections)
        if (s.text) {
            if (!p.text_lo) p.text_lo = s.address;
            p.text_hi = s.end();
        }
    p.code.resize((p.text_hi - p.text_lo) / 4);
    p.flags.assign(p.code.size(), 0);
    for (uint32_t a = p.text_lo; a < p.text_hi; a += 4) p.code[p.index(a)] = cfg.insn(a);
    for (unsigned k = 0; k < gen::kReplacedCount; ++k) p.flags[p.index(gen::kReplaced[k].address)] |= kNoBody;
    for (unsigned k = 0; k < gen::kFunctionCount; ++k)
        if (!gen::kFunctions[k].fn) p.flags[p.index(gen::kFunctions[k].address)] |= kAbsent;
    std::vector<uint32_t> lifted;  // the functions under test
    std::map<uint32_t, ArgHints> hints;
    size_t lifted_insns = 0;
    for (const auto& [start, f] : cfg.functions()) {
        uint8_t& flags = p.flags[p.index(start)];
        flags |= kStart;
        if (!(flags & kNoBody) && !lift(lift_input(cfg, f)).ok) flags |= kNoBody;
        if (flags & kNoBody) continue;
        lifted.push_back(start);
        hints[start] = hints_of(f, cfg);
        lifted_insns += f.insns.size();
        for (const JumpTable& t : f.jtabs) {
            p.flags[p.index(t.at)] |= kTable;
            p.tables[t.at] = t.targets;
        }
    }

    // What a caller may still read after each function (liveness.hpp): the lifted code need leave no
    // more than that right, and built with --poison leaves garbage in the rest.
    std::map<uint32_t, ProgramFunction> program;
    const std::set<uint32_t> pointed = pointed_code(cfg, *dol);
    for (const auto& [start, f] : cfg.functions()) {
        ProgramFunction& q = program[start];
        q.summary = summarize(lift_input(cfg, f));
        q.known = q.summary.lifted;
        q.runs = !(p.flags[p.index(start)] & kNoBody);
        q.native = !q.runs;
        q.pointed = pointed.contains(start);
    }
    for (unsigned k = 0; k < gen::kWrappedCount; ++k) program[gen::kWrapped[k].address].runs = true;
    const Liveness liveness(program);
    std::vector<uint32_t> targets;  // the functions a pointer in memory may be to
    for (const uint32_t start : lifted)
        if (pointed.contains(start)) targets.push_back(start);

    // The small-data bases, as the program's start-up sets them (lis rN; ori rN).
    uint32_t sda[2] = {0, 0};  // r2, r13
    for (uint32_t a = p.text_lo; a + 4 < p.text_hi && !(sda[0] && sda[1]); a += 4) {
        const Insn hi = p.code[p.index(a)], lo = p.code[p.index(a + 4)];
        for (unsigned k = 0; k < 2; ++k) {
            const unsigned r = k ? 13 : 2;
            if (!sda[k] && hi.op == Op::addis && hi.rd() == r && hi.ra() == 0 && lo.op == Op::ori && lo.ra() == r && lo.rd() == r)
                sda[k] = (hi.uimm() << 16) | lo.uimm();
        }
    }

    // The image's vtables, as CodeWarrior lays them out: a type-info pointer (or 0), a zero, then
    // function addresses; an object's first word points at the first of those two words.
    std::vector<uint32_t> vtables, globals;
    for (const DolSection& s : dol->sections) {
        if (s.text) continue;
        for (uint32_t a = (s.address + 3) & ~3u; a + 16 <= s.end(); a += 4) {
            if (dol->u32(a + 4) == 0 && p.function(dol->u32(a + 8)) && p.function(dol->u32(a + 12)) && !p.function(dol->u32(a))) vtables.push_back(a);
            if ((a & 31) == 0) globals.push_back(a);
        }
    }
    // Named data, if given: better targets for a pointer into the image than every 32nd byte.
    if (!data_path.empty()) {
        std::ifstream f(data_path);
        std::string l;
        std::vector<uint32_t> named;
        while (std::getline(f, l))
            if (l.size() > 8 && l[0] != '#' && l[8] == ' ') {
                const uint32_t a = parse_u32(l.substr(0, 8), 16);
                if (dol->mapped(a, 4) && !cfg.in_text(a)) named.push_back(a);
            }
        if (named.empty()) {
            std::println(stderr, "game difftest: no data symbols in {}", data_path);
            return 1;
        }
        globals = std::move(named);
    }
    if (vtables.empty()) vtables.push_back(kVtableLo);

    // The memory every run starts from: [0, kLow) and [kLo, kHi).
    std::mt19937 soup_rng(seed);
    std::vector<uint8_t> pristine(kSize, 0), pristine_low(kLow, 0);
    auto put = [&](uint32_t a, uint32_t v) {
        uint8_t* at = a < kLow ? pristine_low.data() + a : pristine.data() + (a - kLo);
        for (unsigned k = 0; k < 4; ++k) at[k] = static_cast<uint8_t>(v >> (24 - 8 * k));
    };
    const uint32_t objects = (kHeapHi - kHeapLo - 0x200) / kObject;
    auto object = [&](std::mt19937& r) { return kHeapLo + 0x100 + (r() % objects) * kObject; };
    auto heap_pointer = [&](std::mt19937& r) { return kHeapLo + 0x100 + (r() % ((kHeapHi - kHeapLo - 0x200) / 8)) * 8; };
    auto global = [&](std::mt19937& r) { return globals[r() % globals.size()]; };
    auto soup = [&](std::mt19937& r) -> uint32_t {
        const unsigned k = r() % 100;
        if (k < 48) return object(r);
        if (k < 51) return heap_pointer(r);
        if (k < 55) return kVtableLo + (r() % ((kVtableHi - kVtableLo - 0x400) / 4)) * 4;
        if (k < 56) return targets[r() % targets.size()];
        if (k < 60) return global(r);
        if (k < 80) return r() % 32;
        if (k < 92) return 0;
        if (k < 96) return std::bit_cast<uint32_t>(std::ldexp(static_cast<float>(r()) / 4294967296.0f - 0.5f, static_cast<int>(r() % 12)));
        return static_cast<uint32_t>(r());
    };
    for (uint32_t a = 0; a < kLow; a += 4) put(a, soup(soup_rng));
    for (uint32_t a = kLo; a < dol->base(); a += 4) put(a, soup(soup_rng));
    for (uint32_t a = dol->image_end() & ~3u; a < kHi; a += 4) put(a, soup(soup_rng));
    for (uint32_t a = (dol->bss_address + 3) & ~3u; a + 4 <= dol->bss_address + dol->bss_size; a += 4) put(a, soup(soup_rng));
    for (uint32_t a = kVtableLo; a < kVtableHi; a += 4) put(a, targets[soup_rng() % targets.size()]);
    for (uint32_t a = kHeapLo + 0x100; a + kObject <= kHeapHi; a += kObject)  // most objects have a vtable, most of those a real one
        if (const unsigned k = soup_rng() % 10; k < 7) put(a, k < 5 ? vtables[soup_rng() % vtables.size()] : kVtableLo + (soup_rng() % 0x8000) * 4);
    std::copy(dol->image().begin(), dol->image().begin() + (dol->bss_address - dol->base()), pristine.begin() + (dol->base() - kLo));
    for (const DolSection& s : dol->sections)  // (the small-data sections lie inside the BSS range)
        std::copy_n(dol->image().begin() + (s.address - dol->base()), s.size, pristine.begin() + (s.address - kLo));

    rt::GuestMemory lifted_memory, ref_memory;
    for (rt::GuestMemory* m : {&lifted_memory, &ref_memory})
        if (!m->reserve() || !m->commit(kLo, kSize) || !m->commit(0, kLow)) {
            std::println(stderr, "game difftest: cannot reserve guest memory");
            return 1;
        }
    uint8_t* const lm = lifted_memory.base() + kLo;
    uint8_t* const rm = ref_memory.base() + kLo;
    for (uint8_t* base : {lifted_memory.base(), ref_memory.base()}) {
        std::memcpy(base + kLo, pristine.data(), kSize);
        std::memcpy(base, pristine_low.data(), kLow);
    }
    std::vector<uint8_t> dirty((kSize + kLow) / kPage, 0);  // the main range's pages, then the low one's
    std::signal(SIGSEGV, on_crash);

    std::vector<uint32_t> executed;
    // Where the registers a caller may still read (or, --all-registers 1, all of them) differ.
    const auto registers_differ = [&](const rt::Cpu& c, const ref::State& s, uint32_t function) {
        // (native_texgen.hpp stands for eleven routines, and leaves only what can be read.)
        const Regs read = all_registers && function != 0x80076EB8u ? Regs::all() : liveness.exit(function);
        std::vector<std::string> diffs;
        for (unsigned n = 0; n < 32; ++n) {
            const uint64_t x0 = std::bit_cast<uint64_t>(c.ps0[n]), x1 = std::bit_cast<uint64_t>(c.ps1[n]);
            if ((read.g >> n & 1) && c.r[n] != s.gpr[n]) diffs.push_back(std::format("r{} {:08X} vs {:08X}", n, c.r[n], s.gpr[n]));
            if ((read.f >> n & 1) && x0 != s.ps0[n]) diffs.push_back(std::format("f{}.ps0 {:016X} vs {:016X}", n, x0, s.ps0[n]));
            if ((read.f >> (32 + n) & 1) && x1 != s.ps1[n]) diffs.push_back(std::format("f{}.ps1 {:016X} vs {:016X}", n, x1, s.ps1[n]));
        }
        uint32_t fields = 0;
        for (unsigned n = 0; n < 8; ++n) fields |= (read.g >> (32 + n) & 1) ? 0xF0000000u >> (4 * n) : 0u;
        if ((c.cr ^ s.cr) & fields) diffs.push_back(std::format("cr {:08X} vs {:08X}", c.cr, s.cr));
        if ((c.xer() ^ s.xer) & ((read.g >> 44 & 1) ? 0xE000007Fu : 0xC000007Fu)) diffs.push_back("xer");
        if ((read.g >> 40 & 1) && c.lr != s.lr) diffs.push_back(std::format("lr {:08X} vs {:08X}", c.lr, s.lr));
        if ((read.g >> 41 & 1) && c.ctr != s.ctr) diffs.push_back(std::format("ctr {:08X} vs {:08X}", c.ctr, s.ctr));
        return diffs;
    };
    // --natives, --time: the routines with a native fast path (native_cases.hpp), here on the
    // inputs those choose by.
    if (natives || time_natives) {
        constexpr uint32_t kArea = 0x80500000u, kAreaSize = 0x4000u;
        const auto edge = [](std::mt19937& r) -> uint32_t {
            static constexpr uint32_t kEdges[] = {0u, 0x80000000u, 1u, 0x80000001u, 0x007FFFFFu, 0x00800000u, 0x80800000u, 0x00800001u, 0x01000000u,
                                                  0x20000000u, 0x1F800001u, 0x3F800000u, 0xBF800000u, 0x3F7FFFFFu, 0x3F000000u, 0x7F7FFFFFu, 0xFF7FFFFFu,
                                                  0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00001u, 0x7F800001u, 0xFFA00000u, 0x5F000000u, 0x7E000000u};
            return kEdges[r() % std::size(kEdges)];
        };
        // How the floats of one trial look: 0 a game's numbers, 1 small whole ones (exact zeros), 2 a
        // few edges among them, 3 tiny ones (results that vanish), 4 edges and any bits.
        const auto number = [&](std::mt19937& r, unsigned look) -> uint32_t {
            const float unit = static_cast<float>(r()) / 4294967296.0f * 2.0f - 1.0f;
            switch (look) {
            case 0: return std::bit_cast<uint32_t>(r() % 8 == 0 ? 0.0f : r() % 3 == 0 ? unit * 20000.0f : unit);
            case 1: return std::bit_cast<uint32_t>(static_cast<float>(static_cast<int>(r() % 5) - 2));
            case 2: return r() % 12 == 0 ? edge(r) : std::bit_cast<uint32_t>(unit);
            case 3: return std::bit_cast<uint32_t>(std::ldexp(unit, -static_cast<int>(r() % 130)));
            default: return r() % 2 ? edge(r) : static_cast<uint32_t>(r());
            }
        };
        rt::g_pipe_write = pipe_write;
        // What lifted callers do to a native start: they leave the registers stale that nothing reads
        // (liveness.hpp), so here those hold garbage on the native's side only, and what a caller may
        // read afterwards must come out right all the same. --all-registers 1, for a lift made with
        // --no-liveness: no garbage, and every register as the original leaves it. (The bytes a native
        // goes by can be in another build, whose callers read others.)
        const auto spoil = [&](rt::Cpu& c, uint32_t function, uint32_t noise) {
            if (all_registers) return;
            const CalleeFacts& facts = *liveness.facts(function);
            const Regs stale = Regs::all() - facts.uses - (liveness.exit(function) - facts.must);
            const uint32_t junk = 0xDEAD0000u | (noise & 0xFFFFu);
            const double junk_float = rt::fp::load_single(0x4B000000u | (noise & 0xFFFFu));
            for (unsigned n = 0; n < 32; ++n) {
                if (stale.g >> n & 1) c.r[n] = junk + n;
                if (stale.f >> n & 1) c.ps0[n] = junk_float;
                if (stale.f >> (32 + n) & 1) c.ps1[n] = -junk_float;
            }
            for (unsigned n = 0; n < 8; ++n)
                if (stale.g >> (32 + n) & 1) c.cr ^= 0xF0000000u >> (4 * n);
            if (stale.g >> 40 & 1) c.lr = junk;
            if (stale.g >> 41 & 1) c.ctr = junk;
            if (stale.g >> 44 & 1) c.set_xer(c.xer() ^ 0x20000000u);
        };
        size_t failed = 0;
        for (const difftest::NativeCase& test : difftest::kNativeCases) {
            if (only && only != test.address) continue;
            const auto entry = std::lower_bound(gen::kFunctions, gen::kFunctions + gen::kFunctionCount, test.address,
                                                [](const gen::FunctionEntry& f, uint32_t a) { return f.address < a; });
            size_t wrong = 0, compared_runs = 0;
            // The Yaz0 readers: a file of random pieces, in one bufferful or (the disc's) refilled
            // through the game's nextSrcData, whose DVDReadPrio copies from the file here.
            if (test.name.starts_with("JKR")) {
                const bool disc = test.address == 0x80012210u;
                const uint32_t v = sda[1] - (disc ? 0u : 164u);  // (the ARAM reader's variables: the same ones, further down)
                constexpr uint32_t kFile = 0x80600000u, kBuffer = 0x80700000u, kTo = 0x80402000u, kResult = 0x80500000u;
                g_native = [](uint32_t function, uint32_t* gpr, uint8_t* mem) {
                    if (function != 0x800ABCD4u) return;  // DVDReadPrio(file, to, size, offset, priority)
                    std::memcpy(mem + gpr[4], mem + kFile + gpr[6], gpr[5]);
                    gpr[3] = gpr[5];
                };
                double best = 1e9;
                const unsigned rounds = time_natives ? std::min(time_rounds, 20u) : trials;
                for (unsigned trial = 0; trial < rounds && wrong == 0; ++trial) {
                    std::mt19937 rng(seed ^ (trial * (time_natives ? 0u : 40503u)));
                    const uint32_t size = time_natives ? 0x80000u : rng() % 9 == 0 ? rng() % 4 : rng() % 6000, close = 1u << rng() % 13;
                    std::vector<uint8_t> file{'Y', 'a', 'z', static_cast<uint8_t>(!time_natives && rng() % 40 == 0 ? '1' : '0')};
                    for (int k = 3; k >= 0; --k) file.push_back(static_cast<uint8_t>(size >> (8 * k)));
                    file.resize(16);
                    const uint32_t literals = time_natives ? 6 : 1 + rng() % 15;  // of sixteen
                    for (uint32_t made = 0; made < size + 64;) {
                        const size_t flags = file.size();
                        file.push_back(0);
                        for (unsigned bit = 0; bit < 8; ++bit) {
                            if (rng() % 16 < literals) {
                                file[flags] |= static_cast<uint8_t>(0x80u >> bit), file.push_back(static_cast<uint8_t>(rng())), ++made;
                                continue;
                            }
                            const uint32_t back = (time_natives ? rng() % 4096 : rng() % close) & 0xFFFu, length = rng() % 24 ? 3 + rng() % 15 : 18 + rng() % 256;
                            file.push_back(static_cast<uint8_t>((length < 18 ? length - 2 : 0) << 4 | back >> 8)), file.push_back(static_cast<uint8_t>(back));
                            if (length >= 18) file.push_back(static_cast<uint8_t>(length - 18));
                            made += length;
                        }
                    }
                    const uint32_t bytes = static_cast<uint32_t>(file.size()), window = disc ? (time_natives ? 0x8000u : 0x400u) : bytes;
                    const uint32_t first = std::min(bytes, window);
                    const auto word = [&](uint32_t a, uint32_t value) {
                        value = std::byteswap(value);
                        std::memcpy(lm + (a - kLo), &value, 4), std::memcpy(rm + (a - kLo), &value, 4);
                    };
                    for (uint8_t* const mem : {lm, rm}) {
                        std::memcpy(mem + (kFile - kLo), file.data(), bytes), std::memcpy(mem + (kBuffer - kLo), file.data(), first);
                        std::mt19937 noise(trial);
                        for (uint32_t a = 0; a < 0x2000 + size; a += 4) {
                            const uint32_t x = static_cast<uint32_t>(noise());
                            std::memcpy(mem + (kTo - 0x1000 - kLo) + a, &x, 4);
                        }
                    }
                    word(v - 26612, 0), word(v - 26608, rng()), word(v - 26604, !time_natives && rng() % 4 == 0 ? 1 + rng() % 5000 : 0x100000), word(v - 26596, kResult);
                    word(v - 26624, bytes - first), word(v - 26620, kBuffer + first - 25), word(v - 26628, first), word(v - 26616, kResult + 64);
                    if (disc) word(v - 26648, kBuffer), word(v - 26644, kBuffer + first);
                    rt::Cpu c;
                    for (uint32_t& r : c.r) r = static_cast<uint32_t>(rng());
                    c.r[1] = kStackTop - 0x800, c.r[2] = sda[0], c.r[13] = sda[1], c.r[3] = kBuffer, c.r[4] = kTo;
                    c.lr = kReturn, c.cr = static_cast<uint32_t>(rng()), c.set_xer(static_cast<uint32_t>(rng()) & 0x2000007Fu);
                    c.mem = lifted_memory.base(), c.hooks = &kHooks;
                    g_current = test.address, g_trial = trial;
                    if (time_natives) {
                        const auto t0 = std::chrono::steady_clock::now();
                        entry->fn(c);
                        best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count());
                        continue;
                    }
                    ref::State s;
                    std::memcpy(s.gpr, c.r, sizeof s.gpr);
                    s.cr = c.cr, s.xer = c.xer(), s.lr = c.lr, s.ctr = c.ctr, s.mem = ref_memory.base();
                    s.lo = kLo, s.hi = kHi, s.low = kLow;
                    for (unsigned n = 0; n < 32; ++n) s.ps0[n] = std::bit_cast<uint64_t>(c.ps0[n]), s.ps1[n] = std::bit_cast<uint64_t>(c.ps1[n]);
                    executed.clear();
                    spoil(c, test.address, trial);
                    entry->fn(c);
                    if (const Outcome o = interpret(s, p, test.address, 4000000, executed); o.end != End::Returned) {
                        ++wrong, std::println(stderr, "FAIL {} trial {}: the reference didn't return ({})", test.name, trial, o.why);
                        break;
                    }
                    ++compared_runs;
                    for (const std::string& d : registers_differ(c, s, test.address)) ++wrong, std::println(stderr, "FAIL {} trial {}: {}", test.name, trial, d);
                    if (trial % 64 == 63 || trial + 1 == rounds || wrong) {
                        if (const auto at = std::mismatch(lm, lm + kSize, rm); at.first != lm + kSize)
                            ++wrong, std::println(stderr, "FAIL {} by trial {}: memory at {:08X}", test.name, trial, static_cast<uint32_t>(at.first - lm) + kLo);
                    }
                }
                g_native = nullptr;
                std::memcpy(lm, rm, kSize);
                if (time_natives) std::println("{:7.0f} us  {:08X} {} (512 KB)", best / 1000, test.address, test.name);
                else std::println("{:08X} {}: {} runs compared{}", test.address, test.name, compared_runs, wrong ? ", DIFFERS" : "");
                failed += wrong != 0;
                continue;
            }
            const auto set_up = [&](rt::Cpu& c, std::mt19937& rng, unsigned look, bool overlap, bool unaligned) {
                for (uint32_t& r : c.r) r = static_cast<uint32_t>(rng());
                c.r[1] = kStackTop - 0x800, c.r[2] = sda[0], c.r[13] = sda[1];
                c.lr = kReturn, c.cr = static_cast<uint32_t>(rng());
                c.set_xer(static_cast<uint32_t>(rng()) & 0x2000007Fu);
                c.mem = lifted_memory.base(), c.hooks = &kHooks;
                for (unsigned n = 0; n < 32; ++n) {
                    c.ps0[n] = rt::fp::load_single(number(rng, look == 4 ? 4 : 0)), c.ps1[n] = rt::fp::load_single(number(rng, look == 4 ? 4 : 0));
                    if (look == 4 && rng() % 8 == 0) c.ps1[n] = std::bit_cast<double>(static_cast<uint64_t>(rng()) << 32 | rng());
                }
                for (uint32_t a = 0; a < kAreaSize; a += 4) {
                    const uint32_t v = std::byteswap(number(rng, look));
                    std::memcpy(lifted_memory.base() + kArea + a, &v, 4);
                }
                unsigned gpr = 3, fpr = 1;
                uint32_t at = kArea + 256;
                for (const difftest::NativeArg& arg : test.args) {
                    if (arg.kind == 'N') c.r[gpr++] = 2 + rng() % 23;
                    else if (arg.kind == 'F') c.ps0[fpr] = c.ps1[fpr] = rt::fp::load_single(number(rng, look)), ++fpr;
                    else if (arg.kind) {
                        c.r[gpr] = at;
                        if (overlap && gpr > 3) c.r[gpr] = rng() % 3 ? c.r[3 + rng() % (gpr - 3)] : c.r[3 + rng() % (gpr - 3)] + 4 * (rng() % 33) - 64;
                        if (unaligned) c.r[gpr] += rng() % 4;
                        at += (arg.bytes + 127u) & ~63u;
                        ++gpr;
                    }
                }
                const auto word = [&](uint32_t a, uint32_t v) {
                    v = std::byteswap(v);
                    std::memcpy(lifted_memory.base() + a, &v, 4);
                };
                const auto half = [&](uint32_t a, uint32_t v) {
                    const uint16_t h = std::byteswap(static_cast<uint16_t>(v));
                    std::memcpy(lifted_memory.base() + a, &h, 2);
                };
                if (test.name.starts_with("J3DDeformer")) {
                    // this, the buffer, the cluster, the shapes' pointers; then the lists, and the
                    // positions to and from (the area's floats).
                    const uint32_t a = kArea, shapes = a + 0x40, to = a + 0x1000, from = overlap ? to + 4 * (rng() % 64) : a + 0x1800;
                    const uint32_t keys = 1 + rng() % 4, vertices = rng() % 40;
                    c.r[3] = a, c.r[4] = a + 0x10, c.r[5] = a + 0x20, c.r[6] = a + 0x80, c.r[7] = a + 0xC0;
                    word(a, shapes), word(shapes + 24, from), word(a + 0x14, to);
                    half(a + 0x30, keys), half(a + 0x32, vertices), word(a + 0x38, a + 0x100);
                    for (uint32_t k = 0; k < keys; ++k) word(a + 0x84 + 12 * k, a + 0x200 + 0x100 * k);
                    for (uint32_t v = 0; v < vertices; ++v) {
                        half(a + 0x100 + 2 * v, unaligned ? rng() % 100 : v);
                        for (uint32_t k = 0; k < keys; ++k) half(a + 0x200 + 0x100 * k + 2 * v, (rng() & 0xE000u) | (rng() % 100));
                    }
                } else if (test.name.starts_with("ExModel")) {
                    // this, its lists of models and of their data; then the shapes, controls and packets
                    const uint32_t a = kArea, models = time_natives ? 3 : rng() % 5;
                    c.r[3] = a, c.r[4] = rng() % 20 == 0 ? static_cast<uint32_t>(rng()) : rng() % 8;
                    half(a + 4, models), word(a + 8, a + 0x20), word(a + 12, a + 0x40);
                    for (uint32_t i = 0; i < models; ++i) {
                        const uint32_t model = a + 0x100 + 0x100 * i, shapes = time_natives ? 12 : rng() % 13;
                        word(a + 0x40 + 4 * i, rng() % 6 == 0 && !time_natives ? 0 : model), word(a + 0x20 + 4 * i, model), half(model + 124, shapes);
                        word(model + 196, a + 0x800 + 0x400 * i);
                        for (uint32_t k = 0; k < shapes; ++k) {
                            const uint32_t control = a + 0x2000 + 16 * (rng() % 64);
                            word(a + 0x800 + 0x400 * i + 60 * k + 12, control);
                            half(control + 8, rng()), word(control + 4, a + 0x2800 + 32 * (rng() % 64) + (overlap ? rng() % 4 : 0));
                        }
                    }
                } else if (test.name == "CrsData::GridC::searchGround") {
                    // The course as below, a cell with its list of triangles, which are around the point or
                    // not, and on the stack which kinds of ground count
                    const uint32_t a = kArea, course = a + 0x400, list = a + 0x900, triangle_list = a + 0xA00, corner_list = a + 0x2000;
                    const uint32_t holder = c.r[13] - 23608, holder_be = std::byteswap(a + 0x300), count = time_natives ? 24 : rng() % 40;
                    for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (holder - kLo), &holder_be, 4);
                    word(a + 0x344, course), word(course + 1244, a + 0x380), word(a + 0x384, a + 0x3A0);
                    lm[a + 0x3A4 - kLo] = !time_natives && rng() % 20 == 0;
                    c.r[3] = a, c.r[4] = a + 0x100, c.r[5] = a + 0x200, c.r[8] = list - 2 * 7, c.r[9] = triangle_list, c.r[10] = corner_list;
                    lm[a - kLo] = static_cast<uint8_t>(count), word(a + 4, 7);
                    const auto place = [&](float spread) { return look == 4 && rng() % 6 == 0 ? number(rng, 4) : std::bit_cast<uint32_t>((static_cast<float>(rng() % 2001) / 1000.0f - 1.0f) * spread); };
                    word(a + 0x200, place(100.0f)), word(a + 0x204, place(100.0f)), word(a + 0x208, place(100.0f));
                    const bool thick = rng() % 2 != 0;
                    for (uint32_t k = 0; k < 40; ++k) {
                        const uint32_t triangle = triangle_list + 36 * k;
                        half(list + 2 * k, rng() % 40);
                        float corner[3][2] = {};
                        const float at_x = std::bit_cast<float>(place(400.0f)), at_z = std::bit_cast<float>(place(400.0f));
                        for (uint32_t n = 0; n < 3; ++n) {
                            const uint32_t which = 3 * k + n, x = std::bit_cast<uint32_t>(at_x + std::bit_cast<float>(place(120.0f))), z = std::bit_cast<uint32_t>(at_z + std::bit_cast<float>(place(120.0f)));
                            word(triangle + 4 * n, which), word(corner_list + 12 * which, x), word(corner_list + 12 * which + 4, place(50.0f)), word(corner_list + 12 * which + 8, z);
                            corner[n][0] = std::bit_cast<float>(x), corner[n][1] = std::bit_cast<float>(z);
                        }
                        uint32_t bounds = 0;
                        for (uint32_t axis = 0; axis < 2; ++axis)
                            for (uint32_t high = 0; high < 2; ++high) {
                                uint32_t best_corner = 0;
                                for (uint32_t n = 1; n < 3; ++n)
                                    if (high ? corner[n][axis] > corner[best_corner][axis] : corner[n][axis] < corner[best_corner][axis]) best_corner = n;
                                bounds |= best_corner << (2 * axis + 4 * high);
                            }
                        lm[triangle + 24 - kLo] = static_cast<uint8_t>(!time_natives && rng() % 30 == 0 ? rng() : bounds);
                        lm[triangle + 22 - kLo] = static_cast<uint8_t>(rng() % 4 ? rng() % 20 : rng() % 2 ? 2 : 10);
                        lm[triangle + 32 - kLo] = static_cast<uint8_t>(thick ? rng() : 0);
                        // (Level ground a little way under the point.)
                        word(triangle + 12, std::bit_cast<uint32_t>(static_cast<float>(rng() % 200))), half(triangle + 16, 0), half(triangle + 18, 0x4000), half(triangle + 20, 0);
                    }
                    if (overlap && rng() % 3 == 0) c.r[4] = c.r[5];
                    const uint32_t mode = std::byteswap(time_natives ? 0u : rng() % 4), solid = std::byteswap(time_natives ? 0u : rng() % 2);
                    for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (c.r[1] + 8 - kLo), &mode, 4), std::memcpy(mem + (c.r[1] + 12 - kLo), &solid, 4);
                } else if (test.name.starts_with("CrsData")) {
                    // The course (the holder of the running one is a variable of the game's), the triangle,
                    // the plane, the point and the corners
                    const uint32_t a = kArea, course = a + 0x400, corner_list = a + 0x1000, holder = c.r[13] - 23608;
                    const uint32_t holder_be = std::byteswap(a + 0x300);
                    for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (holder - kLo), &holder_be, 4);
                    word(a + 0x344, course), word(course + 1244, a + 0x380), word(a + 0x384, a + 0x3A0);
                    lm[a + 0x3A4 - kLo] = rng() % 10 == 0;
                    c.r[3] = a, c.r[4] = a + 0x100, c.r[5] = a + 0x200, c.r[7] = corner_list;
                    for (uint32_t k = 0; k < 3; ++k) word(a + 4 * k, rng() % 20);
                    // (Which corner is lowest and highest, as the course's file has it, or any.)
                    const auto corner = [&](uint32_t k, uint32_t axis) {
                        uint32_t which, v;
                        std::memcpy(&which, lm + (a - kLo) + 4 * k, 4);
                        std::memcpy(&v, lm + (corner_list - kLo) + 12 * std::byteswap(which) + 4 * axis, 4);
                        return std::bit_cast<float>(std::byteswap(v));
                    };
                    const auto extreme = [&](uint32_t axis, bool high) {
                        uint32_t best_corner = 0;
                        for (uint32_t k = 1; k < 3; ++k)
                            if (high ? corner(k, axis) > corner(best_corner, axis) : corner(k, axis) < corner(best_corner, axis)) best_corner = k;
                        return best_corner;
                    };
                    lm[a + 24 - kLo] = static_cast<uint8_t>(rng() % 8 == 0 ? rng() : extreme(0, false) | extreme(2, false) << 2 | extreme(0, true) << 4 | extreme(2, true) << 6);
                    lm[a + 32 - kLo] = static_cast<uint8_t>(rng() % 2 ? rng() : 0);
                } else if (test.name == "J3DShape::loadPreDrawSetting") {
                    // The shape; the list sent last, this one or another; GX's own data, with nothing it has to send first
                    const uint32_t shape = kArea, list = kArea + 0x400;
                    // (behind the game's own pointer: that is a constant of the program, and one in the lifted code).
                    const uint32_t one = std::byteswap(1u), none = 0, last = std::byteswap(time_natives || rng() % 2 ? list : list + 0x20);
                    uint32_t gx = 0;
                    std::memcpy(&gx, lm + (sda[0] - 29688 - kLo), 4);
                    gx = std::byteswap(gx);
                    for (uint8_t* const mem : {lm, rm}) {
                        std::memcpy(mem + (gx - kLo), &one, 4), std::memcpy(mem + (gx + 1452 - kLo), &none, 4);
                        std::memcpy(mem + (sda[1] - 26248 - kLo), &last, 4);
                    }
                    c.r[3] = shape;
                    word(shape + 44, list);
                } else if (test.name == "J3DMaterial::calcCurrentMtx") {
                    // The material, its block with its virtual functions; J3DSys's flag
                    const uint32_t a = kArea, block = a + 0x100, flags = std::byteswap(static_cast<uint32_t>(rng()));
                    for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (0x803ACF90u + 52 - kLo), &flags, 4);
                    c.r[3] = overlap ? block + 4 * (rng() % 8) : a;
                    word(c.r[3] + 40, block), word(block, a + 0x200), word(a + 0x200 + 72, 0x800740D4u);
                } else if (test.name.starts_with("J3DDifferedTexMtx")) {
                    // The vertices' matrix; the material's block with its virtual functions, coordinates and
                    // textures; the shape's own matrices and the effects'; the view's in J3DSys
                    const uint32_t a = kArea, block = a + 0x100, functions = a + 0x200, matrices = a + 0x280, count = time_natives ? 2 : look == 1 && rng() % 4 == 0 ? rng() % 11 : 1 + rng() % 8;
                    const auto variable = [&](uint32_t where, uint32_t v) {
                        v = std::byteswap(v);
                        for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (where - kLo), &v, 4);
                    };
                    variable(sda[1] - 26176, block), variable(sda[1] - 26172, matrices);
                    const float turn = static_cast<float>(rng() % 628) / 100.0f;
                    const float view[12] = {std::cos(turn), 0, std::sin(turn), 5, 0.25f, 1, 0, -700, -std::sin(turn), 0, std::cos(turn), 1200};
                    for (uint32_t k = 0; k < 12; ++k) variable(0x803ACF90u + 4 * k, look < 3 ? std::bit_cast<uint32_t>(view[k]) : number(rng, look));
                    variable(0x803ACF90u + 52, time_natives ? 0u : static_cast<uint32_t>(rng()));
                    c.r[3] = a + 0x20;
                    word(block, functions), word(functions + 72, 0x800740D4u), word(functions + 80, 0x800740F8u);
                    word(matrices, a + 0x400), word(matrices + 4, a + 0x600), half(matrices + 8, count);
                    for (uint32_t k = 0; k < 8; ++k) {
                        const uint32_t texture = a + 0x800 + 64 * k;
                        lm[block + 8 + 6 * k - kLo] = static_cast<uint8_t>(time_natives ? 0 : rng() % 8 ? rng() % 2 : rng());
                        word(block + 56 + 4 * k, texture);
                        half(texture, time_natives ? 0 : rng() % 12 ? rng() % 2 << 8 : rng());
                        lm[texture + 1 - kLo] = static_cast<uint8_t>(time_natives ? 10 : rng() % 6 ? (rng() & 0x80u) | rng() % 13 : rng());
                    }
                } else if (test.name.starts_with("GXLoad") || test.name.starts_with("J3DFifo")) {
                    c.r[4] = rng() % 8 ? rng() % 160 : rng(), c.r[5] = rng() % 8 ? rng() % 3 : rng();
                } else if (test.name.starts_with("J3DGD")) {
                    // The list's object is a variable of the game's: its start, size, place and end
                    const uint32_t a = kArea, object = a + 0x40, list_at = overlap ? a + 0x40 + rng() % 400 : a + 0x1000 + rng() % 64;
                    const auto variable = [&](uint32_t where, uint32_t v) {
                        v = std::byteswap(v);
                        for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (where - kLo), &v, 4);
                    };
                    variable(sda[1] - 25144, object), variable(sda[1] - 25140, 0);
                    word(object, a + 0x1000), word(object + 4, 0x800), word(object + 8, list_at), word(object + 12, rng() % 6 == 0 && !time_natives ? list_at + rng() % 24 : list_at + 0x800);
                    if (test.args[0].kind) {
                        c.r[4] = rng() % 8 ? rng() % 160 : rng(), c.r[5] = rng() % 8 ? rng() % 3 : rng();
                    } else {
                        c.r[3] = rng() % 8;
                        if (test.name.starts_with("J3DGDSetTev")) c.r[4] = overlap && rng() % 4 == 0 ? c.r[1] - 40 + 2 * (rng() % 24) : a + 0x200 + (unaligned ? rng() % 4 : 0);
                        if (test.name == "J3DGDSetTexLookupMode") {
                            c.r[4] = rng() % 3, c.r[5] = rng() % 3, c.r[6] = rng() % 6, c.r[10] = rng() % 3;
                            for (unsigned r = 7; r < 10; ++r) c.r[r] = rng() % 8 ? rng() % 2 : rng();
                            for (unsigned f = 1; f < 4; ++f) c.ps0[f] = c.ps1[f] = rt::fp::load_single(look < 2 ? std::bit_cast<uint32_t>(static_cast<float>(rng() % 160) / 16.0f) : number(rng, look));
                        }
                    }
                } else if (test.name.starts_with("J3DGetKeyFrame")) {
                    const uint32_t wide = rng() % 2, step = wide ? 4 : 3, keys = 1 + rng() % 40, table = kArea, list = kArea + 0x100;
                    half(table, keys), half(table + 4, wide);
                    int32_t base = static_cast<int32_t>(rng() % 200) - 100;
                    const int32_t from = base;
                    for (uint32_t k = 0; k < keys; ++k) {
                        half(list + 2 * step * k, static_cast<uint32_t>(base));
                        for (uint32_t v = 1; v < step; ++v) half(list + 2 * (step * k + v), look == 1 ? 7 : rng());
                        if (k + 1 < keys) base += 1 + static_cast<int32_t>(rng() % 9) - (look == 4 && rng() % 4 == 0);
                    }
                    const float frame = static_cast<float>(from) + static_cast<float>(base - from) * (static_cast<float>(rng() % 1100) / 1000.0f - 0.05f);
                    c.r[3] = table, c.r[4] = list;
                    c.ps0[1] = look == 1 ? std::floor(frame) : look == 3 ? static_cast<double>(frame) * 1.000000001 : static_cast<double>(frame);
                    c.gqr[5] = 0x00070007u | (look == 2 ? 0x04000000u : 0u);
                }
            };
            if (time_natives) {
                std::mt19937 rng(seed);
                rt::Cpu c;
                set_up(c, rng, 0, false, false);
                const rt::Cpu start = c;
                // (An animation's frame moves: another key every call, as no branch predictor knows it.)
                const bool animated = test.name.starts_with("J3DGetKeyFrame");
                const bool is_list = test.name.starts_with("J3DGD");
                const bool has_floats = test.name == "J3DGDSetTexLookupMode" || test.args[2].kind == 'F';
                rt::g_pipe_end = g_pipe.data() + 4096;
                std::vector<float> frames(4096, 0.0f);
                if (animated) {
                    const auto key = [&](uint32_t k) {
                        int16_t v;
                        std::memcpy(&v, lm + (c.r[4] - kLo) + k, 2);
                        return static_cast<float>(std::byteswap(v));
                    };
                    const uint32_t step = lm[c.r[3] - kLo + 5] ? 8 : 6, keys = lm[c.r[3] - kLo + 1];
                    for (float& f : frames) f = key(0) + (key((keys - 1) * step) - key(0)) * static_cast<float>(rng() % 1000) / 1000.0f;
                }
                double best = 1e9;
                for (unsigned round = 0; round < time_rounds; ++round) {
                    constexpr unsigned kCalls = 2000;
                    const auto t0 = std::chrono::steady_clock::now();
                    const uint32_t list = is_list ? std::byteswap(kArea + 0x1000u) : 0;
                    for (unsigned k = 0; k < kCalls; ++k) {
                        std::copy_n(start.r + 3, 8, c.r + 3);
                        if (has_floats) std::copy_n(start.ps0 + 1, 4, c.ps0 + 1);
                        if (is_list) std::memcpy(lm + (kArea + 0x48 - kLo), &list, 4);
                        rt::g_pipe_at = g_pipe.data();
                        if (animated) c.ps0[1] = static_cast<double>(frames[(round * kCalls + k) % frames.size()]);
                        entry->fn(c);
                    }
                    best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / kCalls);
                    c = start;
                }
                std::println("{:7.1f} ns  {:08X} {}", best, test.address, test.name);
                continue;
            }
            for (unsigned trial = 0; trial < trials && wrong == 0; ++trial) {
                std::mt19937 rng(seed ^ (test.address * 2654435761u) ^ (trial * 40503u));
                rt::Cpu c;
                // (The stack: other bytes each time. LR and r1 are always the same, and what the trial before
                // left there would hide a store the native forgets.)
                for (uint32_t a = kStackTop - 0x800 - 0x400; a < kStackTop - 0x800 + 8; a += 4) {
                    const uint32_t v = static_cast<uint32_t>(rng());
                    for (uint8_t* const mem : {lm, rm}) std::memcpy(mem + (a - kLo), &v, 4);
                }
                set_up(c, rng, trial % 5, trial % 3 == 1, trial % 7 == 3);
                std::memcpy(rm + (kArea - kLo), lm + (kArea - kLo), kAreaSize);
                ref::State s;
                std::memcpy(s.gpr, c.r, sizeof s.gpr);
                s.cr = c.cr, s.xer = c.xer(), s.lr = c.lr, s.ctr = c.ctr, s.mem = ref_memory.base();
                s.lo = kLo, s.hi = kHi, s.low = kLow;
                std::memcpy(s.gqr, c.gqr, sizeof s.gqr);
                for (unsigned n = 0; n < 32; ++n) s.ps0[n] = std::bit_cast<uint64_t>(c.ps0[n]), s.ps1[n] = std::bit_cast<uint64_t>(c.ps1[n]);
                std::vector<uint8_t> piped;
                s.pipe = &piped;
                // (Room for the command, nearly always.)
                rt::g_pipe_at = g_pipe.data(), rt::g_pipe_end = g_pipe.data() + (trial % 9 == 4 ? 1 + rng() % 60 : 4096);
                executed.clear();
                if (interpret(s, p, test.address, 20000, executed).end != End::Returned) {
                    std::memcpy(rm, lm, kSize);
                    continue;
                }
                g_current = test.address, g_trial = trial;
                spoil(c, test.address, trial);
                try {
                    entry->fn(c);
                } catch (const Trapped& trap) {
                    ++wrong;
                    std::println(stderr, "FAIL {} trial {}: trapped at {:08X}", test.name, trial, trap.pc);
                    std::memcpy(lm, rm, kSize);
                    break;
                } catch (const Astray& astray) {
                    ++wrong;
                    std::println(stderr, "FAIL {} trial {}: {}", test.name, trial, astray.what);
                    std::memcpy(lm, rm, kSize);
                    break;
                }
                ++compared_runs;
                std::vector<std::string> diffs = registers_differ(c, s, test.address);
                if (!std::equal(piped.begin(), piped.end(), g_pipe.data(), rt::g_pipe_at)) diffs.push_back("what went down the pipe");
                if (test.name.starts_with("J3DDifferedTexMtx"))  // (its own frame, below r1 again, is nobody's: native_texgen.hpp)
                    std::memcpy(lm + (c.r[1] - 0x800 - kLo), rm + (c.r[1] - 0x800 - kLo), 0x800);
                // (Where they can write: the test's area and the stack below r1. All of it once, below.)
                for (const auto& [from, size] : {std::pair{kArea - 0x1000u, kAreaSize + 0x2000u}, std::pair{kStackTop - 0x1800u, 0x1800u}}) {
                    const uint8_t* const l = lm + (from - kLo);
                    const uint8_t* const r = rm + (from - kLo);
                    if (std::memcmp(l, r, size) == 0) continue;
                    const uint32_t i = static_cast<uint32_t>(std::mismatch(l, l + size, r).first - l);
                    diffs.push_back(std::format("memory at {:08X}: {:02X} vs {:02X}", from + i, l[i], r[i]));
                    std::memcpy(lm + (from - kLo), r, size);
                }
                if (diffs.empty()) continue;
                ++wrong;
                std::println(stderr, "FAIL {} trial {} (numbers {}, overlap {}, unaligned {}):", test.name, trial, trial % 5, trial % 3 == 1, trial % 7 == 3);
                for (size_t d = 0; d < diffs.size() && d < 12; ++d) std::println(stderr, "    {} (lifted vs reference)", diffs[d]);
            }
            if (std::memcmp(lm, rm, kSize) != 0) {
                ++wrong;
                std::println(stderr, "FAIL {}: memory outside the test's area", test.name);
                std::memcpy(lm, rm, kSize);
            }
            std::println("{:08X} {}: {} runs compared{}", test.address, test.name, compared_runs, wrong ? ", DIFFERS" : "");
            failed += wrong != 0;
        }
        std::println("{} routines differ", failed);
        return failed ? 1 : 0;
    }

    // --thp: the SDK's movie decoder on real frames, the heaviest paired-single code the game
    // has: THPInit, then THPVideoDecode on the first frames of a .thp file, on the reference and
    // lifted; everything must agree after each call. Then the lifted decode alone, timed.
    if (!thp_path.empty()) {
        constexpr uint32_t kThpInit = 0x800F7CC8u, kThpVideoDecode = 0x800F0800u;  // GM4E01 (the symbols port's names)
        constexpr uint32_t kLc = 0xE0000000u, kLcSize = 0x4000u;                    // the decoder works in the locked cache
        constexpr uint32_t kFile = 0x80500000u, kY = 0x80580000u, kU = 0x80600000u, kV = 0x80640000u, kWork = 0x80680000u;
        std::ifstream f(thp_path, std::ios::binary);
        const std::vector<uint8_t> movie{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
        auto be = [&](size_t o) { return o + 4 <= movie.size() ? read_be32(movie.data() + o) : 0u; };
        if (movie.size() < 0x40 || be(0) != 0x54485000u) {
            std::println(stderr, "game difftest: {} isn't a THP movie", thp_path);
            return 1;
        }
        const uint32_t components = be(be(0x20));
        const uint32_t width = be(be(0x20) + 20), height = be(be(0x20) + 24);  // (the video component's info comes first)
        if (!lifted_memory.commit(kLc, kLcSize) || !ref_memory.commit(kLc, kLcSize) || components == 0 || components > 16) {
            std::println(stderr, "game difftest: cannot set up the movie");
            return 1;
        }
        rt::Cpu c;
        c.mem = lifted_memory.base();
        c.hooks = &kHooks;
        c.r[1] = kStackTop;
        c.r[2] = sda[0];
        c.r[13] = sda[1];
        ref::State s;
        std::memcpy(s.gpr, c.r, sizeof s.gpr);
        s.mem = ref_memory.base();
        s.lo = kLo, s.hi = kHi, s.low = kLow, s.extra = kLc, s.extra_size = kLcSize;
        // The OS functions the decoder leans on: HID2 says the locked cache is on, DCZeroRange
        // clears the work area, LCStoreData copies a finished row out of the locked cache.
        g_native = [](uint32_t function, uint32_t* gpr, uint8_t* mem) {
            if (function == 0x800A96CCu) gpr[3] = 0xB0000000u;                                           // PPCMfhid2
            else if (function == 0x800E715Cu) std::memset(mem + (gpr[3] & ~31u), 0, (gpr[4] + (gpr[3] & 31u) + 31u) & ~31u);  // DCZeroRange
            else if (function == 0x800E7330u) std::memmove(mem + gpr[3], mem + gpr[4], gpr[5]);         // LCStoreData
        };
        using Clock = std::chrono::steady_clock;
        double lifted_seconds = 0;
        auto lifted_call = [&](uint32_t fn, std::initializer_list<uint32_t> args) {
            unsigned r = 3;
            for (uint32_t a : args) c.r[r++] = a;
            c.lr = kReturn;
            g_current = fn;
            const auto t0 = Clock::now();
            on_call(c, fn);
            lifted_seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        };
        auto both = [&](const char* what, uint32_t fn, std::initializer_list<uint32_t> args) {
            unsigned r = 3;
            for (uint32_t a : args) s.gpr[r++] = a;
            s.lr = kReturn;
            executed.clear();
            const Outcome end = interpret(s, p, fn, 2000000000u, executed);
            if (end.end != End::Returned) {
                std::println(stderr, "FAIL {}: the reference stopped at {:08X}: {}{}", what, end.pc, end.why, s.fault ? std::format(" ({:08X})", s.fault_at) : "");
                return false;
            }
            lifted_call(fn, args);
            std::vector<std::string> diffs = registers_differ(c, s, fn);
            for (unsigned g = 0; g < 8; ++g)
                if (c.gqr[g] != s.gqr[g]) diffs.push_back(std::format("gqr{}", g));
            for (const auto& [base, size] : {std::pair{kLo, kSize}, std::pair{0u, kLow}, std::pair{kLc, kLcSize}})
                if (std::memcmp(lifted_memory.base() + base, ref_memory.base() + base, size) != 0) {
                    uint32_t i = 0;
                    while (lifted_memory.base()[base + i] == ref_memory.base()[base + i]) ++i;
                    diffs.push_back(std::format("memory at {:08X}", base + i));
                }
            // (What nobody reads can differ; the next call starts from the same again.)
            std::memcpy(c.r, s.gpr, sizeof s.gpr);
            for (unsigned n = 0; n < 32; ++n) c.ps0[n] = std::bit_cast<double>(s.ps0[n]), c.ps1[n] = std::bit_cast<double>(s.ps1[n]);
            c.cr = s.cr, c.ctr = s.ctr, c.lr = s.lr, c.set_xer(s.xer & 0xE000007Fu);
            std::println("{}: {} instructions, returns {:08X}, {} differences", what, executed.size(), s.gpr[3], diffs.size());
            for (size_t d = 0; d < diffs.size() && d < 12; ++d) std::println(stderr, "    {} (lifted vs reference)", diffs[d]);
            return diffs.empty();
        };
        if (!both("THPInit", kThpInit, {})) return 1;
        std::vector<std::pair<uint32_t, uint32_t>> images;  // file offset and size of each frame's picture
        for (uint32_t at = be(0x28), size = be(0x18), n = 0; n < thp_frames && at + size <= movie.size(); ++n) {
            images.emplace_back(at + 8 + 4 * components, be(at + 8));
            const uint32_t next = be(at);
            at += size;
            size = next;
        }
        auto load = [&](const std::pair<uint32_t, uint32_t>& image) {
            for (uint8_t* base : {lifted_memory.base(), ref_memory.base()}) std::memcpy(base + kFile, movie.data() + image.first, image.second);
        };
        for (size_t n = 0; n < images.size(); ++n) {
            load(images[n]);
            if (!both(std::format("frame {}", n).c_str(), kThpVideoDecode, {kFile, kY, kU, kV, kWork})) return 1;
        }
#if defined(_WIN32)
        // Where the time goes (--reps 100 or so): this thread's program counter, sampled every
        // millisecond and counted by the lifted function whose code is nearest below it.
        std::vector<std::pair<uintptr_t, uint32_t>> by_host;
        for (unsigned k = 0; k < gen::kFunctionCount; ++k) by_host.emplace_back(reinterpret_cast<uintptr_t>(gen::kFunctions[k].fn), gen::kFunctions[k].address);
        std::ranges::sort(by_host);
        std::map<uint32_t, unsigned> samples;
        unsigned total_samples = 0;
        std::atomic<bool> sampling{thp_reps >= 50};
        HANDLE self = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
        std::thread sampler([&] {
            while (sampling.load()) {
                Sleep(1);
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL;
                if (SuspendThread(self) == static_cast<DWORD>(-1)) continue;
                const bool ok = GetThreadContext(self, &context);
                ResumeThread(self);
                if (!ok) continue;
#if defined(_M_ARM64) || defined(__aarch64__)
                const uintptr_t pc = context.Pc;
#else
                const uintptr_t pc = context.Rip;
#endif
                const auto it = std::ranges::upper_bound(by_host, std::pair{pc, 0xFFFFFFFFu});
                ++samples[it == by_host.begin() || pc - std::prev(it)->first > 0x40000 ? 0 : std::prev(it)->second];
                ++total_samples;
            }
        });
#endif
        double best = 1e9;
        for (unsigned rep = 0; rep < thp_reps; ++rep) {
            double total = 0;
            for (const auto& image : images) {
                std::memcpy(lifted_memory.base() + kFile, movie.data() + image.first, image.second);
                lifted_call(kThpVideoDecode, {kFile, kY, kU, kV, kWork});
                total += lifted_seconds;
            }
            best = std::min(best, total / static_cast<double>(images.size()));
        }
#if defined(_WIN32)
        sampling = false;
        sampler.join();
        std::vector<std::pair<unsigned, uint32_t>> hot;
        for (const auto& [fn, n] : samples) hot.emplace_back(n, fn);
        std::ranges::sort(hot, std::greater{});
        for (size_t k = 0; k < hot.size() && k < 12; ++k)
            std::println("  {:5.1f}% {:08X}{}", 100.0 * hot[k].first / total_samples, hot[k].second, hot[k].second ? "" : " (not lifted code)");
#endif
        const double blocks = (width / 16) * (height / 16) * 6.0;
        std::println("THP {}x{}: lifted decode {:.3f} ms a frame ({:.0f} ns an 8x8 block), best of {} passes over {} frames",
                     width, height, best * 1e3, best * 1e9 / blocks, thp_reps, images.size());
        return 0;
    }

    std::vector<uint8_t> covered(p.code.size(), 0);
    std::map<std::string, size_t> skipped;
    size_t to_pipe = 0;                  // runs that stored to the pipe
    std::map<uint32_t, size_t> faults;  // wild accesses, by the address's top byte
    std::ofstream times;  // --times: a line for each run that agrees: function, trial, guest instructions, the best of the ticks of thp_reps runs of the lifted code
    if (!time_path.empty()) times.open(time_path, std::ios::binary);
    size_t compared = 0, tested = 0, failures = 0, runs = 0, traps = 0;
    for (const uint32_t start : lifted) {
        if (only && start != only) continue;
        const auto entry = std::lower_bound(gen::kFunctions, gen::kFunctions + gen::kFunctionCount, start,
                                            [](const gen::FunctionEntry& f, uint32_t a) { return f.address < a; });
        if (entry == gen::kFunctions + gen::kFunctionCount || entry->address != start) {
            std::println(stderr, "game difftest: fn_{:08X} is missing from the lifted table", start);
            return 1;
        }
        if (!entry->fn) continue;  // (kAbsent)
        const ArgHints& hint = hints.at(start);
        bool any = false;
        for (unsigned trial = 0; trial < trials; ++trial, ++runs) {
            std::mt19937 rng(seed ^ (start * 2654435761u) ^ (trial * 40503u));
            rt::Cpu c;
            // Arguments: what the function first does with each register decides (three trials in
            // four); otherwise mostly objects, in a mix that changes with the trial.
            const unsigned pointers = 40 + 15 * (trial % 5);
            for (unsigned r = 0; r < 32; ++r) {
                const unsigned k = rng() % 100;
                const Use use = trial % 4 == 3 ? Use::Unknown : hint.use[r];
                if (use == Use::Pointer) c.r[r] = k < 80 ? object(rng) : k < 90 ? global(rng) : k < 97 ? heap_pointer(rng) : 0;
                else if (use == Use::Index) c.r[r] = (rng() % 16) * (k < 50 ? 4 : 1);
                else if (use == Use::Number) c.r[r] = k < 90 ? rng() % (hint.bound[r] + 2) : static_cast<uint32_t>(rng());
                else c.r[r] = k < pointers ? object(rng) : k < pointers + 15 ? rng() % 64 : k < pointers + 20 ? 0 : soup(rng);
            }
            c.r[1] = kStackTop - 0x800 - (rng() % 256) * 16;
            c.r[2] = sda[0];
            c.r[13] = sda[1];
            c.cr = static_cast<uint32_t>(rng());
            c.set_xer(static_cast<uint32_t>(rng()) & 0x2000007Fu);  // (CA and the count: the lift takes SO and OV as always 0, as this game leaves them)
            c.lr = kReturn;
            c.ctr = rng() % 4 ? rng() % 8 : static_cast<uint32_t>(rng());
            // GQR0 is the SDK's: floats. The others: any valid type and scale.
            for (unsigned g = 1; g < 8; ++g) {
                static const unsigned types[] = {0, 4, 5, 6, 7};
                c.gqr[g] = (static_cast<uint32_t>(rng()) & 0x3F003F00u) | types[rng() % 5] | (types[rng() % 5] << 16);
            }
            // Every other trial every FPR half is a single-precision value: single mode's entry check passes.
            uint64_t f0[32], f1[32];
            for (unsigned n = 0; n < 32; ++n)
                for (uint64_t* h : {&f0[n], &f1[n]}) {
                    const unsigned k = rng() % 16;
                    const double ordinary = std::ldexp(static_cast<double>(rng()) / 4294967296.0 - 0.5, static_cast<int>(rng() % 16) - 4);
                    if (trial % 2) *h = rt::fp::bits(rt::fp::load_single(k == 0 ? static_cast<uint32_t>(rng()) : std::bit_cast<uint32_t>(static_cast<float>(ordinary))));
                    else *h = k == 0 ? (uint64_t{static_cast<uint32_t>(rng())} << 32 | static_cast<uint32_t>(rng())) : k == 1 ? 0 : std::bit_cast<uint64_t>(ordinary);
                }
            for (unsigned n = 0; n < 32; ++n) c.ps0[n] = std::bit_cast<double>(f0[n]), c.ps1[n] = std::bit_cast<double>(f1[n]);

            ref::State s;
            std::memcpy(s.gpr, c.r, sizeof s.gpr);
            s.cr = c.cr;
            s.xer = c.xer();
            s.lr = c.lr;
            s.ctr = c.ctr;
            std::memcpy(s.gqr, c.gqr, sizeof s.gqr);
            std::memcpy(s.ps0, f0, sizeof f0);
            std::memcpy(s.ps1, f1, sizeof f1);
            s.mem = ref_memory.base();
            s.lo = kLo;
            s.hi = kHi;
            s.low = kLow;
            s.dirty = dirty.data();
            std::vector<uint8_t> ref_pipe;
            s.pipe = &ref_pipe;
            executed.clear();
            const Outcome ref_end = interpret(s, p, start, max_steps, executed);
            auto restore = [&](bool lifted_too) {
                for (size_t page = 0; page < dirty.size(); ++page)
                    if (dirty[page]) {
                        const bool low = page >= kSize / kPage;
                        const size_t at = low ? (page - kSize / kPage) * kPage : page * kPage;
                        const uint8_t* from = (low ? pristine_low.data() : pristine.data()) + at;
                        std::memcpy((low ? ref_memory.base() : rm) + at, from, kPage);
                        if (lifted_too) std::memcpy((low ? lifted_memory.base() : lm) + at, from, kPage);
                        dirty[page] = 0;
                    }
            };
            if (ref_end.end == End::Broken) {
                std::println(stderr, "FAIL fn_{:08X}: {} at {:08X}", start, ref_end.why, ref_end.pc);
                ++failures;
                restore(false);
                break;
            }
            if (ref_end.end == End::Skipped) {
                ++skipped[ref_end.why];
                if (s.fault) ++faults[s.fault_at >> 24];
                restore(false);
                continue;
            }

            c.mem = lifted_memory.base();
            c.hooks = &kHooks;
            const rt::Cpu before = c;
            g_current = start;
            g_trial = trial;
            g_rooms.open(trial);
            rt::g_pipe_write = pipe_write_rooms;
            bool trapped = false;
            uint32_t trap_pc = 0;
            std::vector<std::string> diffs;
            try {
                entry->fn(c);
            } catch (const Trapped& t) {
                trapped = true;
                trap_pc = t.pc;
            } catch (const Astray& a) {
                diffs.push_back("the lifted code " + a.what);
            }
            const bool ref_trapped = ref_end.end == End::Trap;
            if (trapped != ref_trapped) diffs.push_back(std::format("trap {} vs {} (at {:08X})", trapped, ref_trapped, trapped ? trap_pc : ref_end.pc));
            // (A tw's trap names its address on both sides; psq with a bad GQR can't happen here.)
            else if (trapped && trap_pc != ref_end.pc) diffs.push_back(std::format("trap at {:08X} vs {:08X}", trap_pc, ref_end.pc));
            // (After a trap nothing is read again: the memory alone counts.)
            const Regs read = trapped ? Regs{} : liveness.exit(start);
            const auto live = [&read](unsigned bit) { return (read.g >> bit & 1) != 0; };
            for (unsigned r = 0; r < 32; ++r)
                if (live(r) && c.r[r] != s.gpr[r]) diffs.push_back(std::format("r{} {:08X} vs {:08X}", r, c.r[r], s.gpr[r]));
            uint32_t fields = 0;  // CR's
            for (unsigned n = 0; n < 8; ++n) fields |= live(32 + n) ? 0xF0000000u >> (4 * n) : 0u;
            if ((c.cr ^ s.cr) & fields) diffs.push_back(std::format("cr {:08X} vs {:08X}", c.cr, s.cr));
            if ((c.xer() ^ s.xer) & (live(44) ? 0xE000007Fu : 0xC000007Fu)) diffs.push_back(std::format("xer {:08X} vs {:08X}", c.xer(), s.xer & 0xE000007Fu));
            if (live(40) && c.lr != s.lr) diffs.push_back(std::format("lr {:08X} vs {:08X}", c.lr, s.lr));
            if (live(41) && c.ctr != s.ctr) diffs.push_back(std::format("ctr {:08X} vs {:08X}", c.ctr, s.ctr));
            for (unsigned n = 0; n < 32; ++n) {
                const uint64_t x0 = std::bit_cast<uint64_t>(c.ps0[n]), x1 = std::bit_cast<uint64_t>(c.ps1[n]);
                if ((read.f >> n & 1) && x0 != s.ps0[n]) diffs.push_back(std::format("f{}.ps0 {:016X} vs {:016X}", n, x0, s.ps0[n]));
                if ((read.f >> (32 + n) & 1) && x1 != s.ps1[n]) diffs.push_back(std::format("f{}.ps1 {:016X} vs {:016X}", n, x1, s.ps1[n]));
            }
            for (unsigned g = 0; g < 8; ++g)
                if (c.gqr[g] != s.gqr[g]) diffs.push_back(std::format("gqr{} {:08X} vs {:08X}", g, c.gqr[g], s.gqr[g]));
            if (static_cast<bool>(c.reserve) != s.reserve || (s.reserve && c.reserved != s.reserve_addr)) diffs.push_back("reservation differs");
            g_rooms.take();
            if (g_rooms.taken != ref_pipe) {
                const auto [l, r] = std::ranges::mismatch(g_rooms.taken, ref_pipe);
                diffs.push_back(std::format("the pipe got {} bytes vs {}, the first other one at {}", g_rooms.taken.size(), ref_pipe.size(), l - g_rooms.taken.begin()));
            }
            to_pipe += !ref_pipe.empty();
            bool memory_differs = false;
            for (const auto& [l, r, size, base] : {std::tuple{lm, rm, kSize, kLo}, std::tuple{lifted_memory.base(), ref_memory.base(), kLow, 0u}})
                if (std::memcmp(l, r, size) != 0) {
                    size_t i = 0;
                    while (l[i] == r[i]) ++i;
                    diffs.push_back(std::format("memory at {:08X}: {:02X} vs {:02X}", base + static_cast<uint32_t>(i), l[i], r[i]));
                    memory_differs = true;
                }
            if (memory_differs || !diffs.empty()) {
                std::memcpy(lm, pristine.data(), kSize);
                std::memcpy(lifted_memory.base(), pristine_low.data(), kLow);
            }
            if (times.is_open() && diffs.empty() && !trapped) {
                uint64_t best = ~uint64_t{0};
                for (unsigned rep = 0; rep < thp_reps; ++rep) {
                    g_rooms.open(0);
                    for (size_t page = 0; page < dirty.size(); ++page)  // (as the run found it; `dirty` stays for restore)
                        if (dirty[page]) {
                            const bool low = page >= kSize / kPage;
                            const size_t at = low ? (page - kSize / kPage) * kPage : page * kPage;
                            std::memcpy((low ? lifted_memory.base() : lm) + at, (low ? pristine_low.data() : pristine.data()) + at, kPage);
                        }
                    c = before;
                    const uint64_t from = ticks();
                    entry->fn(c);
                    best = std::min(best, ticks() - from);
                }
                times << std::format("{:08X} {} {} {}\n", start, trial, executed.size(), best);
            }
            restore(true);
            ++compared;
            traps += ref_trapped;
            any = true;
            for (uint32_t i : executed) covered[i] = 1;
            if (!diffs.empty()) {
                if (++failures <= 30) {
                    std::println(stderr, "FAIL fn_{:08X} trial {} (--only {:08X} --seed {}), {} instructions run:", start, trial, start, seed, executed.size());
                    for (size_t d = 0; d < diffs.size() && d < 12; ++d) std::println(stderr, "    {} (lifted vs reference)", diffs[d]);
                }
                break;  // one report per function
            }
        }
        tested += any;
    }
    size_t covered_insns = 0;
    for (uint8_t b : covered) covered_insns += b;
    std::println("game difftest: {} lifted functions, {} runs: {} compared ({} of them trap), in {} functions; "
                 "{} of {} lifted instructions run in compared runs ({}); {} functions differ",
                 only ? 1 : lifted.size(), runs, compared, traps, tested, covered_insns, lifted_insns, percent(covered_insns, lifted_insns, 1), failures);
    std::vector<std::pair<size_t, std::string>> by;
    for (const auto& [why, n] : skipped) by.emplace_back(n, why);
    std::ranges::sort(by, std::greater{});
    for (const auto& [n, why] : by) std::println("  {:7} runs skipped: {}", n, why);
    std::string where;
    for (const auto& [top, n] : faults)
        if (n * 50 >= runs) where += std::format(" {:02X}xxxxxx {},", top, n);
    std::println("  {} runs stored to the write-gather pipe", to_pipe);
    if (!where.empty()) std::println("  wild accesses by address:{}", where.substr(0, where.size() - 1));
    return failures ? 1 : 0;
}
