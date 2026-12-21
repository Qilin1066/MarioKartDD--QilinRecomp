// The devices' delayed work (later.cpp), on the device harness's clock: each piece runs as an
// interrupt once its time has come, in the order the times come due and, for equal times, in the
// order asked; work queued from work runs after it. The memory card, ARAM and the controllers'
// resets all finish through this, and their tests take the order for granted.
#include <string>
#include <vector>

#include "device_harness.hpp"
#include "later.hpp"
#include "qilin/rt/report.hpp"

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
    check(mkdd::ticks_from_us(604'800'000'001) == 24'494'400'000'040,
          "a representable week of microseconds converts without wrapping");
    check(mkdd::ticks_from_us(UINT64_MAX) == UINT64_MAX,
          "an unrepresentable tick duration saturates");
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

    order.clear();
    now = UINT64_MAX - 50;
    mkdd::run_after(UINT64_MAX, note('b'));
    mkdd::run_after(25, note('a'));
    advance(cpu, 25);
    check(order == "a" && next_deadline() == UINT64_MAX - 1,
          "a delay beyond the clock range cannot wrap ahead of earlier work");
    advance(cpu, 24);
    check(order == "ab" && at.back() == UINT64_MAX - 1 && next_deadline() == UINT64_MAX,
          "overflowing work finishes at the last usable tick");

    const char* watches = "C0100100:1,80100000>4>-4:2,80100010>80100100:1,C17FFFFF:2";
#if defined(_WIN32)
    if (_putenv_s("MKDD_WATCH", watches)) return 2;
#else
    if (setenv("MKDD_WATCH", watches, 1)) return 2;
#endif
    rt::poke32(0x80100000u, 0xC0100020u);
    rt::poke32(0x80100024u, 0x80100104u);
    rt::poke32(0x80100100u, 0xA1B2C3D4u);
    std::FILE* log = std::tmpfile();
    if (!log) return 2;
    rt::set_log_file(log);
    mkdd::watch_guest_values();
    rt::poke32(0x80100100u, 0xE1F2C3D4u);
    mkdd::watch_guest_values();
    rt::set_log_file(nullptr);
    std::rewind(log);
    char bytes[1024];
    const std::string log_text(bytes, std::fread(bytes, 1, sizeof bytes, log));
    std::fclose(log);

    check(log_text.contains("[C0100100:1] = 000000A1") && log_text.contains("[C0100100:1] = 000000E1"),
          "a watched byte in the uncached RAM mirror reports initial values and changes");
    check(log_text.contains("[80100000>4>-4:2] = 0000A1B2") && log_text.contains("[80100000>4>-4:2] = 0000E1F2"),
          "a watch follows uncached intermediate pointers and handles negative offsets");
    check(log_text.contains("[80100010>80100100:1] = DEAD0000") && !log_text.contains("[80100010>80100100:1] = 000000A1"),
          "a null pointer cannot become a live watch address after applying an offset");
    check(log_text.contains("[C17FFFFF:2] = DEAD0000"),
          "a watch extending beyond the last uncached RAM byte is rejected");
    return failures ? 1 : 0;
}
