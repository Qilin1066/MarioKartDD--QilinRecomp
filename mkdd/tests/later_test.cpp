// The devices' delayed work (later.cpp), on the device harness's clock: each piece runs as an
// interrupt once its time has come, in the order the times come due and, for equal times, in the
// order asked; work queued from work runs after it. The memory card, ARAM and the controllers'
// resets all finish through this, and their tests take the order for granted.
#include <string>
#include <vector>

#include "device_harness.hpp"
#include "later.hpp"

namespace rt = qilin::rt;
using namespace harness;

int main() {
    rt::init({{}, {}});
    auto cpu = rt::new_cpu();
    std::string order;
    std::vector<uint64_t> at;
    const auto note = [&](char what) {
        return [&order, &at, what](rt::Cpu&) {
            check(in_interrupt, "delayed work runs as an interrupt");
            order += what;
            at.push_back(now);
        };
    };

    check(mkdd::ticks_from_us(1000000) == mkdd::kTimerHz && mkdd::ticks_from_us(0) == 0 && mkdd::ticks_from_us(1) == 40,
          "microseconds in the guest's ticks (40.5 a microsecond, rounded down)");
    const uint64_t start = now;
    mkdd::run_after(ms(3), note('a'));
    mkdd::run_after(ms(1), note('b'));
    mkdd::run_after(ms(1), note('c'));
    check(sources.size() == 1 && next_deadline() == start + ms(1), "one timer source, due at the soonest time");
    advance(cpu, ms(1) - 1);
    check(order.empty(), "nothing runs before its time");
    advance(cpu, 1);
    check(order == "bc" && at.size() == 2 && at[0] == start + ms(1) && at[1] == start + ms(1),
          "equal times run together, in the order asked");
    check(next_deadline() == start + ms(3), "and the next time is the one left");
    advance(cpu, ms(5));
    check(order == "bca" && at.back() == start + ms(3), "a later time runs at its own time, after the sooner ones asked after it");
    check(next_deadline() == UINT64_MAX, "with nothing left, the source has no deadline");

    // Work that asks for more: the new work waits for its own time, even with none (it runs as the
    // next interrupt, not inside the one asking for it).
    order.clear();
    mkdd::run_after(ms(1), [&](rt::Cpu&) {
        order += 'x';
        mkdd::run_after(0, note('y'));
        mkdd::run_after(ms(2), note('z'));
        check(order == "x", "work asked for from work doesn't run inside it");
    });
    advance(cpu, ms(1));
    check(order == "xy", "work asked for with no delay runs next");
    advance(cpu, ms(2));
    check(order == "xyz", "and with a delay, at its time from when it was asked");
    check(sources.size() == 1, "still one timer source");
    return failures ? 1 : 0;
}
