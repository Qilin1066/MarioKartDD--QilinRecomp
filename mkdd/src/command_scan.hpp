// Following the GPU's command stream only as far as its commands' lengths, as it arrives in
// pieces (the pipe's 32-byte bursts): gpu.cpp's ListScan, which copies each display list as
// it is called, is one (a scan of the stream the GPU thread hasn't decoded yet).
//
// A command whose first bytes, enough to know its length, are all in the piece is taken
// from the piece where it lies; only one cut off at the piece's end is gathered a byte at a
// time. The order of what is reported (CP register writes, calls, vertex sizes asked for)
// and where in the stream is the same either way (command_scan_test.cpp feeds both ways).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mkdd {

// A command's first bytes, enough to know its length (0: an opcode the decoder doesn't know).
// The opcodes are the hardware's: NOP 0x00, CP register 0x08, XF 0x10, the indexed XF loads
// 0x20-0x38, display list call 0x40, cache invalidates 0x44 and 0x48, BP 0x61, primitives
// 0x80-0xBF.
constexpr std::array<uint8_t, 256> kCommandHead = [] {
    std::array<uint8_t, 256> t{};
    t[0x00] = t[0x44] = t[0x48] = 1;
    t[0x08] = 6;
    t[0x10] = t[0x20] = t[0x28] = t[0x30] = t[0x38] = t[0x61] = 5;
    t[0x40] = 9;
    for (unsigned op = 0x80; op <= 0xBF; ++op) t[op] = 3;
    return t;
}();
constexpr unsigned head_size(uint8_t op) { return kCommandHead[op]; }

// Of the commands that are nothing to a scan but their length: that, and for an XF load a mask for the
// bytes its count adds. 0: the others.
struct CommandLength {
    uint8_t fixed = 0, counted = 0;
};
constexpr std::array<CommandLength, 256> kCommandLength = [] {
    std::array<CommandLength, 256> t{};
    t[0x00] = t[0x44] = t[0x48] = {1, 0};
    t[0x20] = t[0x28] = t[0x30] = t[0x38] = t[0x61] = {5, 0};
    t[0x10] = {5, 0xFF};
    return t;
}();

inline uint32_t command_be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24;
}

// Scan is the class built on this one (CRTP), with
//   void set_cp(uint8_t written, uint32_t value)                       a CP register write (0x08)
//   unsigned vertex(unsigned vat)                                      the size of a vertex in that format
//   void called(uint64_t command_at, uint32_t address, uint32_t size)  a display list call (0x40)
// It may set `lost` (the decoder stops there, so this does too).
template <class Scan>
struct CommandScan {
    uint8_t head[9] = {};     // the first bytes of a command cut off at a piece's end
    unsigned have = 0, need = 0;
    uint64_t skip = 0;        // the rest of a command's bytes, still to pass
    uint64_t at = 0;          // the stream offset of the next byte
    uint64_t command_at = 0;  // and of the command being read
    bool lost = false;        // an unknown command

    // `all` false: a command cut off at the piece's end isn't gathered but left, and how many bytes were read is the
    // answer: the caller, which still has them, hands them over again with what follows. (Written a byte at a
    // time and read as words, a gathered command holds the processor up; and most pieces end in one.)
    size_t feed(const uint8_t* p, size_t n, bool all = true) {
        size_t i = 0;
        while (i < n && !lost) {
            if (skip) {
                const size_t k = static_cast<size_t>(std::min<uint64_t>(skip, n - i));
                skip -= k, i += k;
                continue;
            }
            if (have == 0) {
                i = pass_whole(p, i, n);
                if (i == n) break;
                command_at = at + i;
                const unsigned h = head_size(p[i]);
                if (h == 0) {
                    lost = true;
                    break;
                }
                if (h <= n - i) {  // the whole head is here
                    i += h;
                    take(p + i - h);
                    continue;
                }
                if (!all) {
                    at += i;
                    return i;
                }
                need = h;
            }
            head[have++] = p[i++];
            if (have < need) continue;
            have = 0;
            take(head);
        }
        at += n;
        return n;
    }

private:
    // Past the register writes that are whole in the piece, nine in ten of a race's commands: BP writes and XF loads
    // are nothing to this but their length. (Leaves at least a byte, but after a primitive that fills the piece.)
    // Which of them comes next can't be foretold, so their lengths come from a table, without a branch for each
    // kind; primitives, whose length is a count and the vertices' size, pass here as well.
    size_t pass_whole(const uint8_t* p, size_t i, size_t n) {
        Scan& s = static_cast<Scan&>(*this);
        while (n - i > 8) {  // (every head but a call's is whole then)
            const uint8_t op = p[i];
            const CommandLength l = kCommandLength[op];
            size_t length = l.fixed + (size_t{l.counted} & (4u * ((p[i + 2] & 0xFu) + 1)));
            if (l.fixed == 0) {
                if (op == 0x08) {
                    length = 6;
                    command_at = at + i;
                    s.set_cp(p[i + 1], command_be32(p + i + 2));
                } else if (op >= 0x80 && op <= 0xBF) {
                    command_at = at + i;
                    const size_t body = size_t{static_cast<uint32_t>(p[i + 1] << 8 | p[i + 2])} * s.vertex(op & 7u);
                    i += 3;
                    if (body >= n - i) {  // (the rest of the piece is its, and maybe some of the next)
                        skip = body - (n - i);
                        return n;
                    }
                    i += body;
                    continue;
                } else {
                    return i;
                }
            }
            if (n - i <= length) return i;
            i += length;
        }
        return i;
    }
    void take(const uint8_t* h) {
        Scan& s = static_cast<Scan&>(*this);
        const uint8_t op = h[0];
        if (op == 0x08) s.set_cp(h[1], command_be32(h + 2));
        else if (op == 0x10) skip = 4u * ((h[2] & 0xFu) + 1);
        else if (op == 0x40) s.called(command_at, command_be32(h + 1), command_be32(h + 5));
        else if (op >= 0x80) skip = uint64_t{static_cast<uint32_t>(h[1] << 8 | h[2])} * s.vertex(op & 7u);
    }
};

}  // namespace mkdd
