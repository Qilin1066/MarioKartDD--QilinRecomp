// Where the GPU's command stream goes on after a byte that is no command: a primitive sized by
// the wrong vertex format, or a piece of the stream the game wrote over, leaves the decoder in
// the middle of data. The console's GPU would hang; the game here goes on at the next place that
// reads as commands, and leaves out what lies between (gpu.cpp, command_scan_test.cpp).
#pragma once

#include "command_scan.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>

namespace mkdd {

enum class Reads : uint8_t { no, yes, cut_off };  // (cut_off: nothing wrong as far as the bytes go)

// The BP registers the hardware has.
constexpr bool bp_register_known(uint8_t reg) {
    return reg < 0x5A || (reg >= 0x60 && reg < 0x6A) || (reg >= 0x80 && reg < 0xF9) || reg == 0xFE;
}
constexpr bool cp_register_known(uint8_t reg) { return (reg >= 0x30 && reg < 0x98) || (reg >= 0xA0 && reg < 0xC0); }

// GXDrawDone's write, which ends every frame and which the game waits for: it must never be passed over.
inline bool is_draw_done(const uint8_t* p, size_t n) {
    return n >= 5 && p[0] == 0x61 && p[1] == 0x45 && p[2] == 0 && p[3] == 0 && p[4] == 2;
}

// Whether commands begin at p: four whole ones in a row that the SDK could have written, or fewer up
// to a draw-done. `vertex(format)` is a vertex's size as the formats are now; `in_memory(address,
// bytes)` whether a display list may lie there.
template <class Vertex, class InMemory>
Reads reads_as_commands(const uint8_t* p, size_t n, const Vertex& vertex, const InMemory& in_memory) {
    if (n != 0 && p[0] == 0x00) return Reads::no;  // (padding, or zeros among the vertices: nothing is lost by passing it)
    size_t at = 0;
    for (unsigned commands = 0; commands < 4;) {
        if (at >= n) return Reads::cut_off;
        const uint8_t* c = p + at;
        const size_t left = n - at;
        if (c[0] == 0x00) {
            ++at;
            continue;
        }
        if (is_draw_done(c, left)) return Reads::yes;
        const unsigned head = head_size(c[0]);
        if (head == 0) return Reads::no;
        if (c[0] == 0x61 && left >= 2 && !bp_register_known(c[1])) return Reads::no;
        if (c[0] == 0x08 && left >= 2 && !cp_register_known(c[1])) return Reads::no;
        if (left < head) return Reads::cut_off;
        size_t size = head;
        if (c[0] == 0x10) {
            const uint32_t h = command_be32(c + 1), words = (h >> 16) + 1, address = h & 0xFFFF;
            if (words > 16 || !((address < 0x800 && address + words <= 0x800) || (address >= 0x1000 && address + words <= 0x1058))) return Reads::no;
            size += 4 * size_t{words};
        } else if (c[0] == 0x40) {
            const uint32_t address = command_be32(c + 1), bytes = command_be32(c + 5);
            if ((bytes & 31) != 0 || bytes == 0 || !in_memory(address & 0x03FFFFFFu, bytes)) return Reads::no;
        } else if (c[0] >= 0x80) {
            // (As many vertices as the kind takes: quads, quads, triangles, strip, fan, lines, line strip, points.)
            static constexpr uint8_t kOf[8] = {4, 4, 3, 1, 1, 2, 1, 1}, kLeast[8] = {4, 4, 3, 3, 3, 2, 2, 1};
            const unsigned kind = (c[0] >> 3) & 7, count = unsigned(c[1]) << 8 | c[2];
            if (count < kLeast[kind] || count % kOf[kind] != 0) return Reads::no;
            const size_t each = vertex(c[0] & 7u);
            if (each == 0) return Reads::no;
            size += count * each;
        }
        if (left < size) return Reads::cut_off;
        at += size, ++commands;
    }
    return Reads::yes;
}

// The next place in the stream's bytes that reads as commands. Without one yet, `pass` is what can
// be let go already: the rest may be commands still on their way. No more than kSeekKept bytes wait.
struct Seek {
    size_t pass;
    bool found;
};
constexpr size_t kSeekKept = 8192;
template <class Vertex, class InMemory>
Seek seek_commands(const uint8_t* p, size_t n, const Vertex& vertex, const InMemory& in_memory) {
    size_t first_cut = n;
    for (size_t i = 0; i < n; ++i) {
        const Reads r = reads_as_commands(p + i, n - i, vertex, in_memory);
        if (r == Reads::yes) return {i, true};
        if (r == Reads::cut_off && first_cut == n) first_cut = i;
    }
    return {n - first_cut > kSeekKept ? n - kSeekKept : first_cut, false};
}

}  // namespace mkdd
