// What is chosen for a weak phone: the steps its GPU's load takes back and gives again
// (gpu_load.hpp), and which cores the game's threads and the background ones run on (priority.hpp).
#include "gpu_load.hpp"
#include "priority.hpp"

#include <cstdio>
#include <vector>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++g_failures;
}
using mkdd::GpuLoad;
using Change = GpuLoad::Change;
// `n` seconds alike: the first change, and how many seconds it took.
Change run(GpuLoad& g, unsigned n, unsigned frames, double gpu_ms, bool between, bool wide, unsigned* took = nullptr, double hz = 60) {
    for (unsigned i = 1; i <= n; ++i) {
        GpuLoad::Second s;
        s.frames = frames, s.gpu_ms = gpu_ms, s.field_hz = 60, s.picture_hz = hz;
        s.between = between && !g.between_off(), s.wide = wide && !g.columns_off();
        if (const Change c = g.second(s); c != Change::none) {
            if (took) *took = i;
            return c;
        }
    }
    return Change::none;
}
}  // namespace

int main() {
    {
        GpuLoad g;
        check(run(g, 600, 60, 15.0, true, true) == Change::none, "a GPU that keeps up loses nothing");
        check(run(g, 600, 40, 9.0, true, true) == Change::none, "a game slowed by the processor loses no picture");
        check(run(g, 600, 30, 20.0, true, true) == Change::none, "a race of four, which runs at 30, loses nothing on a GPU that manages 30");
        check(run(g, 600, 0, 0.0, true, true) == Change::none, "a second without a frame (a load, a pause) counts for nothing");
        check(run(g, 9, 35, 25.0, true, true) == Change::none, "a short slow stretch changes nothing");
    }
    {
        GpuLoad g;
        unsigned took = 0;
        check(run(g, 60, 35, 25.0, true, true, &took) == Change::drop_between && took == 10 && !g.columns_off(), "first the pictures between frames, after ten seconds");
        check(run(g, 60, 35, 25.0, true, true, &took) == Change::drop_columns && took == 10, "then the doubled columns");
        check(run(g, 600, 35, 25.0, true, true) == Change::none, "then there is nothing more to give up");
        check(run(g, 600, 60, 8.0, true, true) == Change::none, "no taking back what would only just fit");
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_columns && took == 30, "with room, the columns first");
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_between && !g.between_off(), "then the pictures between frames");
        run(g, 60, 35, 25.0, true, true), run(g, 60, 35, 25.0, true, true);
        check(g.between_off() && g.columns_off() && run(g, 600, 60, 3.0, true, true) == Change::none, "given up again, they stay so: no switching to and fro");
        g.reset();
        check(!g.between_off() && !g.columns_off(), "a setting chosen starts afresh");
    }
    {
        GpuLoad g;
        check(run(g, 60, 35, 25.0, false, false) == Change::none, "a 4:3 picture at the game's rate has nothing to give up");
    }
    const std::vector<unsigned long> redmi{1700000, 1700000, 1700000, 1700000, 1700000, 1700000, 2000000, 2000000};
    check(mkdd::faster_cores(redmi) == 0xC0 && mkdd::slower_cores(redmi) == 0x3F, "six slow cores and two fast (Helio G81)");
    const std::vector<unsigned long> three{1800000, 1800000, 1800000, 1800000, 2400000, 2400000, 2400000, 3000000};
    check(mkdd::faster_cores(three) == 0xF0 && mkdd::slower_cores(three) == 0x7F, "three kinds of core: the game on all but the slowest");
    const std::vector<unsigned long> alike(4, 1500000), one{1500000, 1500000, 1500000, 2000000}, unknown{0, 0, 2000000, 2000000};
    check(mkdd::faster_cores(alike) == 0 && mkdd::slower_cores(alike) == 0, "cores all alike: left alone");
    check(mkdd::faster_cores(one) == 0, "a single fast core isn't made to hold the game's threads");
    check(mkdd::faster_cores(unknown) == 0 && mkdd::faster_cores({}) == 0, "clocks that can't be read: left alone");
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
