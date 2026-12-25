// What is chosen for a weak phone: the steps its GPU's load takes back and gives again
// (gpu_load.hpp), which cores the game's threads and the background ones run on (priority.hpp), and
// which GPUs start as low-end ones and the refresh asked of a phone's display (phone.hpp).
#include "gpu_load.hpp"
#include "phone.hpp"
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
    {
        GpuLoad g;
        g.start_given_up(false);
        check(g.between_off() && !g.columns_off(), "a low-end GPU at a render resolution of its own keeps its columns");
        g.start_given_up(true);
        check(g.between_off() && g.columns_off(), "a low-end GPU starts with both given up");
        check(run(g, 600, 60, 0.0, true, true) == Change::none && g.columns_off(), "and keeps them so where its GPU can't be timed");
        unsigned took = 0;
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_columns && took == 30, "but takes the columns back when its times show room");
        g.reset();
        check(!g.between_off() && !g.columns_off(), "a setting chosen starts afresh");
    }
    constexpr uint64_t kGiB = uint64_t{1} << 30;
    static_assert(mkdd::low_end_gpu("Mali-G52", 8 * kGiB), "Redmi 14C's GPU (Vulkan's name)");
    static_assert(mkdd::low_end_gpu("Mali-G52 MC2", 0) && mkdd::low_end_gpu("Mali-G57 MC2", 0) && mkdd::low_end_gpu("Mali-G31 MP2", 0), "Bifrost's small Malis");
    static_assert(mkdd::low_end_gpu("Mali-G68 MC2", 0) && !mkdd::low_end_gpu("Mali-G68 MC4", 0) && !mkdd::low_end_gpu("Mali-G76 MC10", 0), "a Mali by its cores");
    static_assert(!mkdd::low_end_gpu("Mali-G710", 0) && !mkdd::low_end_gpu("Mali-G615 MC6", 0) && !mkdd::low_end_gpu("Immortalis-G720", 0), "the faster Malis");
    static_assert(mkdd::low_end_gpu("Adreno (TM) 610", 0) && mkdd::low_end_gpu("Adreno (TM) 506", 0) && mkdd::low_end_gpu("Adreno (TM) 702", 0), "small Adrenos");
    static_assert(!mkdd::low_end_gpu("Adreno (TM) 618", 0) && !mkdd::low_end_gpu("Adreno (TM) 740", 0) && !mkdd::low_end_gpu("Adreno (TM) 710", 0), "the others");
    static_assert(mkdd::low_end_gpu("PowerVR Rogue GE8320", 0) && mkdd::low_end_gpu("PowerVR B-Series BXM-8-256", 0), "PowerVR");
    static_assert(mkdd::low_end_gpu("Adreno (TM) 740", 4 * kGiB) && !mkdd::low_end_gpu("Adreno (TM) 740", 6 * kGiB), "a phone with 4 GB of memory");
    static_assert(!mkdd::low_end_gpu("NVIDIA GeForce RTX 4070", 0) && !mkdd::low_end_gpu("AMD Radeon RX 6600", 0) &&
                  !mkdd::low_end_gpu("Intel(R) UHD Graphics 620", 0) && !mkdd::low_end_gpu("Samsung Xclipse 940", 0), "no desktop GPU, nor Samsung's");
    static_assert(mkdd::display_rate_to_ask(false, 0, 59.94) == 59.94f && mkdd::display_rate_to_ask(false, 90, 50) == 50.0f, "the game's own rate: its field rate");
    static_assert(mkdd::display_rate_to_ask(true, 0, 59.94) == 0.0f && mkdd::display_rate_to_ask(true, 90, 59.94) == 90.0f, "between frames: the rate chosen, or no wish");
    check(true, "low-end GPUs and the refresh asked (checked as the test compiled)");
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
