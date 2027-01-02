// The player's own volumes for the music, the effects and the drivers' voices, turned where the game mixes them: once an
// audio frame its sound library gives each of its three managers' sounds a volume of the whole (JAudio2's JAISeqMgr and
// JAIStreamMgr: the music, sequenced and streamed; JAISeMgr: the effects, in sixteen categories, the voices one of them).
#pragma once

#include <cstdint>
#include <span>

#include "qilin/rt/system.hpp"

namespace mkdd::sound_mix {

// In percent of the game's own, 0 to 100; from any thread, taken up at the next audio frame.
void set_volumes(unsigned music, unsigned effects, unsigned voices);

// The effects' category with the drivers' voices: the group of their sounds' IDs (0003xxxx: CharacterSoundMgr::setVoice).
inline constexpr unsigned kVoices = 3, kCategories = 16;

// The managers' mixOut wrapped (the plan's wraps).
std::span<const qilin::rt::Provided> wrappers();

// What the wrappers do, apart from the running build: `original` called with the volumes at `first` (`count` of them,
// `apart` bytes from one to the next) turned, and put back after.
void mixed_at(qilin::rt::Cpu& c, qilin::rt::GuestFn original, uint32_t first, unsigned count, uint32_t apart);

}  // namespace mkdd::sound_mix
