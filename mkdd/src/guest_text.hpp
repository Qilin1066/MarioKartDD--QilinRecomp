// The game's own printf texts, expanded: what OSPanic (os.cpp) says as the game stops itself, with the numbers and names
// in it rather than "%s in %d". Arguments as the EABI passes them: integers in r6 to r10 and then on the stack, doubles
// in f1 to f8. What the text asks for that isn't there, or a pointer outside memory, is written as such: a wrong text
// must not hide the one thing the log has to say. Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "qilin/rt/cpu.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd {

// A text of the guest's, at most `most` letters of it; "(no text at ...)" for an address outside its memory.
inline std::string guest_text(uint32_t at, size_t most = 400) {
    constexpr uint32_t kFrom = 0x80000000u, kTo = 0x81800000u;
    if (at < kFrom || at >= kTo) {
        char none[32];
        std::snprintf(none, sizeof none, "(no text at %08X)", at);
        return none;
    }
    std::string out;
    for (; at < kTo && out.size() < most; ++at) {
        const char ch = static_cast<char>(*qilin::rt::guest_ptr(at));
        if (!ch) break;
        out += ch;
    }
    return out;
}

// `first`: the register of the first argument after the format (6 for OSPanic's).
inline std::string guest_format(const qilin::rt::Cpu& c, uint32_t format, unsigned first) {
    const std::string text = guest_text(format);
    uint32_t stack = c.r[1] + 8;
    unsigned real = 1;
    const auto word = [&]() -> uint32_t {
        if (first <= 10) return c.r[first++];
        const uint32_t at = stack;
        stack += 4;
        return at >= 0x80000000u && at < 0x817FFFFDu ? qilin::rt::peek32(at) : 0;
    };
    std::string out;
    for (size_t i = 0; i < text.size() && out.size() < 1000; ++i) {
        if (text[i] != '%') {
            out += text[i];
            continue;
        }
        const size_t from = i++;
        if (i < text.size() && text[i] == '%') {
            out += '%';
            continue;
        }
        std::string spec = "%";  // the flags, width and precision (a * filled in), for the host's own snprintf
        while (i < text.size() && std::strchr("-+ #0123456789.*", text[i])) {
            if (text[i] == '*') spec += std::to_string(static_cast<int32_t>(word()) % 200);
            else spec += text[i];
            ++i;
        }
        unsigned longs = 0;
        for (; i < text.size() && std::strchr("hlLqjzt", text[i]); ++i) longs += text[i] == 'l' ? 1 : text[i] == 'q' || text[i] == 'j' ? 2 : 0;
        const char kind = i < text.size() ? text[i] : '\0';
        if (!kind || spec.size() > 20) {  // (a text that ends in the middle of one, or a width that is none: as it stands)
            out += text.substr(from, i - from + 1);
            continue;
        }
        char piece[500];
        piece[0] = '\0';
        if (std::strchr("diuxXoc", kind)) {
            uint64_t value = 0;
            if (longs >= 2) {  // (a pair of registers from an odd one, or eight bytes of the stack at a multiple of eight)
                if (first <= 10 && !(first & 1)) ++first;
                if (first > 10) stack = (stack + 7) & ~7u;
                value = word();
                value = value << 32 | word();
            } else {
                value = word();
            }
            if (kind == 'c') {
                out += value ? static_cast<char>(value & 0xFF) : '?';
                continue;
            }
            spec += "ll";
            spec += kind;
            if (kind == 'd' || kind == 'i')
                std::snprintf(piece, sizeof piece, spec.c_str(), longs >= 2 ? static_cast<long long>(value) : static_cast<long long>(static_cast<int32_t>(value)));
            else
                std::snprintf(piece, sizeof piece, spec.c_str(), static_cast<unsigned long long>(value));
        } else if (kind == 'p') {
            std::snprintf(piece, sizeof piece, "%08X", word());
        } else if (kind == 's') {
            const uint32_t at = word();
            const std::string said = at ? guest_text(at) : std::string("(null)");
            spec += 's';
            std::snprintf(piece, sizeof piece, spec.c_str(), said.c_str());
        } else if (std::strchr("fFeEgG", kind)) {
            spec += kind;
            if (real <= 8) std::snprintf(piece, sizeof piece, spec.c_str(), c.ps0[real++]);
            else std::snprintf(piece, sizeof piece, "(?)");
        } else {
            out += text.substr(from, i - from + 1);
            continue;
        }
        out += piece;
    }
    return out;
}

}  // namespace mkdd
