// The guest's memory asked for ahead of its use, by what the last frame did.
//
// A race's frame walks lists and trees of objects that lie all over the guest's memory: models, joints,
// materials, packets, shapes. The game's thread has slept since the last one and the renderer has used the
// processor's caches meanwhile, so every first look at an object waits for memory, some hundred steps of
// work each time, and the processor can't look further ahead than the pointer it waits for. But the walks
// are the same, or nearly, from view to view and from frame to frame. So the lifted code tells the trail
// the addresses of the loads known to come first to such memory (recomp/src/cold_loads.hpp), and the trail
// asks for the lines that came some steps after this one the last time.
//
// Only hints: a guess that is wrong fetches a line for nothing. Nothing the game computes depends on it.
#pragma once

#include <cstdint>

#include "qilin/rt/cpu.hpp"
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace qilin::rt {

namespace native {
// (`a` may be anything: the hint for an address with nothing there does nothing.)
QILIN_INLINE void fetch(Mem m, uint32_t a) {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(m.base + a);
#elif defined(_M_X64)
    _mm_prefetch(reinterpret_cast<const char*>(m.base + a), _MM_HINT_T0);
#else
    static_cast<void>(m), static_cast<void>(a);
#endif
}
}  // namespace native

// The addresses in the order they came, in a ring; `at_` is where in it, about a frame back, the walk is again.
// (One thread at a time, as the game's run.)
class Trail {
public:
    QILIN_INLINE void visit(Mem m, uint32_t a) {
        const bool known = lines_[at_ % kSize] == a;  // (looked at first: this entry isn't its own past)
        lines_[now_ % kSize] = a;
        ++now_;
        if (known) [[likely]] ++at_;
        else find(a);
        native::fetch(m, lines_[(at_ + kAhead) % kSize]);
    }

private:
    static constexpr uint32_t kSize = 1u << 15, kAhead = 20, kNear = 16, kPlaces = 1024;
    // Lost: something new, or something left out. A little further on, or where this address stood when it was
    // last noted; else on from here, as for a visit that is new.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::noinline]]
#endif
    void find(uint32_t a) {
        for (uint32_t k = 1; k <= kNear; ++k)
            if (lines_[(at_ + k) % kSize] == a && now_ - (at_ + k) > kAhead) {
                at_ += k + 1;
                return;
            }
        uint32_t& place = places_[(a * 0x9E3779B1u) >> 22];
        const uint32_t before = place;
        place = now_;
        if (++lost_ % 4 == 0 && before && lines_[(before - 1) % kSize] == a) at_ = before;
    }

    alignas(64) uint32_t lines_[kSize] = {};
    uint32_t places_[kPlaces] = {};
    uint32_t now_ = 0, at_ = 0, lost_ = 0;
};
inline Trail g_trail;

}  // namespace qilin::rt
