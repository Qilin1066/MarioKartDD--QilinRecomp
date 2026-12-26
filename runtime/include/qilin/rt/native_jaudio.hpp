// JAudio's per-channel sums, natively: what a playing channel's DSP block is given as its volume,
// pan, effect and dolby, several times a video frame for every voice.
//
// The arithmetic is the lifted code's own (cpu.hpp's fp), operation for operation, so the results
// are the same to the bit; what goes is what stood around it: twenty-two registers' halves saved to
// the guest's stack and read back, four calls and the registers written back for each. Registers and
// memory are left as the original leaves them, but for the stack below r1, which nothing may read.
#pragma once

#include <cstdint>

#include "qilin/rt/cpu.hpp"

namespace qilin::rt {

// JASChannel::updateEffectorParam(JASDsp::TChannel*, unsigned short*, const OscillatorState&), for a
// channel the DSP mixes by itself, with the LFO's getValue, updateAutoMixer and setAutoMixer in it.
inline bool try_native_update_effector(Cpu& c) {
    const Mem m{c.mem, c};
    const uint32_t channel = c.r[3], dsp = c.r[4], state = c.r[6], small2 = c.r[2], small13 = c.r[13];
    if (is_slow_n(channel, 208) || is_slow_n(dsp, 96) || is_slow_n(state, 28) || is_slow(c.r[1]) || c.gqr[0] != 0) return false;
    if (read16_plain(m, channel + 140) != 0xFFFF) return false;  // mixed by hand: as lifted
    const auto number = [&](uint32_t a) { return fp::ffrom(get32(m, a)); };
    // An unsigned integer as a float, as CodeWarrior makes one: under the exponent of 2^52, less 2^52.
    const uint32_t bias = small2 - 30296u;
    const double base = fp::from_bits(read64(m, bias));
    const auto from_integer = [&](uint32_t v) { return fp::single_to_f(fp::sub(fp::from_bits((uint64_t{0x43300000u} << 32) | v), base)); };

    const float half = number(small2 - 30328u), zero = number(small2 - 30332u), one = number(small2 - 30336u);
    const float pan = number(channel + 168), pan_by = number(channel + 192), state_pan = number(state + 8);
    // By the output mode: 0 mono, 1 stereo, 2 surround.
    const auto mode = static_cast<int32_t>(get32(m, small13 - 32468u));
    float panned = half, dolby = zero;
    if (mode == 1 || mode == 2) panned = fp::add_s(fp::sub_s(pan, half), fp::add_s(fp::add_s(half, fp::sub_s(pan_by, half)), fp::sub_s(state_pan, half)));
    if (mode == 2) dolby = fp::add_s(number(channel + 176), fp::add_s(number(channel + 196), number(state + 16)));
    const float effect = fp::add_s(number(channel + 172), fp::add_s(number(channel + 184), number(state + 12)));

    // The velocity's part, squared.
    float volume = fp::div_s(from_integer(read16_plain(m, channel + 202)), number(small2 - 30304u));
    volume = fp::mul_s(volume, volume);

    // JASLfo::getValue: nothing while it waits or at no depth, else a sine of its phase.
    float wave = number(small2 - 30224u);
    if (const float depth = number(channel + 128); read16_plain(m, channel + 138) == 0 && !(fp::compare_s(wave, depth) & 2u)) {
        const float phase = number(channel + 124);
        const bool negative = (fp::compare_s(phase, wave) & 8u) != 0;
        const double index = fp::to_int(fp::to_d(fp::mul_s(number(small2 - (negative ? 30216u : 30212u)), phase)), true);
        const float sine = number(0x803A4F00u + ((static_cast<uint32_t>(fp::bits(index)) & 0x7FFu) << 3));
        wave = fp::mul_s(depth, negative ? fp::neg_s(sine) : sine);
    }
    const float swing = number(state + 24);
    const float tremolo = fp::madd_s(swing, wave, one, false);
    volume = fp::mul_s(volume, fp::mul_s(fp::mul_s(number(channel + 156), fp::mul_s(number(channel + 180), number(state))), tremolo));
    if (fp::compare_s(volume, zero) & 8u) volume = zero;

    // updateAutoMixer: each held to 0 and 1, in 128ths (the volume in the output's own steps). (A NaN
    // passes, as there.)
    const auto held = [&](float v) { return (fp::compare_s(v, zero) & 10u) ? zero : (fp::compare_s(v, one) & 6u) ? one : v; };
    const float steps = number(small2 - 30272u);
    const float a = fp::mul_s(steps, held(panned)), b = fp::mul_s(steps, held(dolby)), e = fp::mul_s(steps, held(effect));
    const uint32_t low = fp::compare_s(volume, zero), high = fp::compare_s(volume, one);
    const bool under = (low & 10u) != 0;
    const float level = fp::mul_s(under ? zero : (high & 6u) ? one : volume, from_integer(read16_plain(m, small13 - 32472u)));
    const double a_word = fp::to_int(fp::to_d(a), true), b_word = fp::to_int(fp::to_d(b), true);
    const double e_word = fp::to_int(fp::to_d(e), true), level_word = fp::to_int(fp::to_d(level), true);
    const auto word = [](double d) { return static_cast<uint32_t>(fp::bits(d)); };

    // JASDsp::TChannel::setAutoMixer.
    const uint32_t wide = word(e_word) & 0xFFu, places = ((word(a_word) & 0xFFu) << 8) | (word(b_word) & 0xFFu);
    write16_plain(m, dsp + 80, places);
    write16_plain(m, dsp + 82, (wide << 8) | (wide << 1));
    write16_plain(m, dsp + 86, word(level_word));
    write16_plain(m, dsp + 88, 1);

    c.r[0] = c.lr;
    c.r[3] = dsp, c.r[4] = word(level_word), c.r[5] = (wide << 8) | (wide << 1), c.r[6] = places, c.r[7] = wide, c.r[8] = 0;
    // (CR0: the last comparison, its equal bit made "less or equal", or "greater or equal".)
    const uint32_t last = under ? low : high, met = under ? (low >> 3 | low >> 1) & 1u : (high >> 2 | high >> 1) & 1u;
    c.cr = (c.cr & 0x0FFFFFFFu) | (((last & 13u) | met << 1) << 28);
    c.ps0[0] = e_word, c.ps0[1] = b_word, c.ps0[2] = level_word, c.ps0[3] = fp::to_d(level), c.ps0[4] = base, c.ps0[5] = fp::to_d(swing);
    c.ps1[0] = fp::to_d(e), c.ps1[1] = fp::to_d(b), c.ps1[2] = fp::to_d(a), c.ps1[3] = fp::to_d(level);
    c.ps1[4] = fp::to_d((fp::compare_s(dolby, zero) & 10u) ? zero : one), c.ps1[5] = fp::to_d(swing);
    // The saved registers' second halves went through the stack as singles.
    for (unsigned i = 21; i < 32; ++i) c.ps1[i] = fp::load_single(fp::store_single_ftz(c.ps1[i]));
    return true;
}

}  // namespace qilin::rt
