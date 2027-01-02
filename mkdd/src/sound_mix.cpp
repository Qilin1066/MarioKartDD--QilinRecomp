#include "sound_mix.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <vector>

#include "build.hpp"

namespace mkdd::sound_mix {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {
std::atomic<uint32_t> g_volumes{100u | 100u << 8 | 100u << 16};  // music, effects, voices

// Where each manager keeps its JASSoundParams, whose first float is the volume (read from the mixers' own code:
// 8008D040, 8008F61C and 8008B27C).
constexpr uint32_t kSequences = 20, kStreams = 4, kEffects = 28, kEffectsApart = 108;

void turned(Cpu& c, rt::GuestFn original, uint32_t first, unsigned count, uint32_t apart, unsigned usual, unsigned voices) {
    if (first < 0x80000000u || first > 0x81800000u - count * apart - 4) return original(c);
    std::array<uint32_t, kCategories> was;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t at = first + i * apart;
        was[i] = rt::peek32(at);
        const unsigned percent = i == kVoices ? voices : usual;
        if (percent != 100) rt::poke32(at, std::bit_cast<uint32_t>(std::bit_cast<float>(was[i]) * (float(percent) / 100.0f)));
    }
    original(c);
    for (unsigned i = 0; i < count; ++i) rt::poke32(first + i * apart, was[i]);
}

void sequences(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("mixOut__9JAISeqMgrFv"));
    mixed_at(c, original, c.r[3] + kSequences, 1, 0);
}
void streams(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("mixOut__12JAIStreamMgrFv"));
    mixed_at(c, original, c.r[3] + kStreams, 1, 0);
}
void effects(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("mixOut__8JAISeMgrFv"));
    mixed_at(c, original, c.r[3] + kEffects, kCategories, kEffectsApart);
}
const build::Native kWrappers[] = {
    {"mixOut__9JAISeqMgrFv", sequences, "JAISeqMgr::mixOut"},
    {"mixOut__12JAIStreamMgrFv", streams, "JAIStreamMgr::mixOut"},
    {"mixOut__8JAISeMgrFv", effects, "JAISeMgr::mixOut"},
};
}  // namespace

void set_volumes(unsigned music, unsigned effects, unsigned voices) {
    g_volumes.store(std::min(music, 100u) | std::min(effects, 100u) << 8 | std::min(voices, 100u) << 16, std::memory_order_relaxed);
}

void mixed_at(Cpu& c, rt::GuestFn original, uint32_t first, unsigned count, uint32_t apart) {
    const uint32_t v = g_volumes.load(std::memory_order_relaxed);
    const unsigned music = v & 0xFF, effects = v >> 8 & 0xFF, voices = v >> 16;
    count = std::clamp(count, 1u, kCategories);
    if (count == 1 ? music == 100 : effects == 100 && voices == 100) return original(c);
    turned(c, original, first, count, apart, count == 1 ? music : effects, voices);
}

std::span<const rt::Provided> wrappers() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kWrappers, at);
}

}  // namespace mkdd::sound_mix
