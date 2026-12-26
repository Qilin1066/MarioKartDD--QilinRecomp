// The native versions of guest routines (native_math.hpp, native_jsystem.hpp, native_thp.hpp) give the
// same bits on every processor. On x86 they are held against the reference interpreter running the
// game's own code (qilin_game_difftest --natives), which needs the game; their NEON half could never
// be run by anyone without an ARM machine and a disc. Here each runs on made-up arguments, and a sum over
// all registers and the memory it may write is compared with the one the SSE and AVX code gave
// (numbers below; --print shows this build's: to be put here from an x86 one when a native is changed on
// purpose, after the comparison with the game).
//
// Also what each promises when it says no: the registers as they were, and the memory too but for the
// two that begin to write (the original then writes all of it again).
#include "qilin/rt/memory.hpp"
#include "qilin/rt/native_jsystem.hpp"
#include "qilin/rt/native_math.hpp"
#include "qilin/rt/native_thp.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string_view>
#include <vector>

#if defined(QILIN_NATIVE_VEC)
namespace {
using namespace qilin::rt;

constexpr uint32_t kArea = 0x80010000u, kSize = 0x2000u;  // what the arguments point into, and the stack
constexpr uint32_t kShape = 0x80020000u, kShapeSize = 0x18000u;  // a deformed shape's vertices
constexpr uint32_t kUnit = kArea + 0x1F08u;               // PSMTXConcat's (0, 1)
constexpr unsigned kRounds = 3000;

uint64_t sum(uint64_t h, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3u;
    return h;
}

struct Random {
    std::mt19937 engine;
    uint32_t below(uint32_t n) { return static_cast<uint32_t>(engine()) % n; }
    // Mostly numbers as a game has them; now and then (`odd` in a thousand) one that takes the careful way.
    float number(uint32_t odd) {
        if (below(1000) < odd) {
            static constexpr uint32_t kOdd[] = {0x00000000u, 0x80000000u, 0x00000001u, 0x807FFFFFu, 0x00800000u, 0x7F7FFFFFu,
                                                0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 0x01000000u, 0x7E800000u};
            return fp::ffrom(kOdd[below(12)]);
        }
        const auto bits = static_cast<uint32_t>(engine());
        return fp::ffrom((bits & 0x807FFFFFu) | (120u + below(16)) << 23);
    }
};

struct Case {
    const char* name;
    uint64_t want;       // over kRounds rounds, by the x86 code
    bool may_write;      // memory before it says no
    bool (*run)(Cpu&);
    void (*arrange)(Cpu&, Random&, Mem);  // its arguments, over random memory and registers
};

void halves(Mem m, uint32_t a, uint32_t v) { m.base[a] = static_cast<uint8_t>(v >> 8), m.base[a + 1] = static_cast<uint8_t>(v); }
void matrices(Cpu& c, Random& r, Mem) {  // (now and then the result over an argument)
    c.r[3] = kArea + 4 * r.below(8), c.r[4] = kArea + 0x100 + 4 * r.below(8), c.r[5] = r.below(8) == 0 ? c.r[3 + r.below(2)] : kArea + 0x200;
}
void two(Cpu& c, Random& r, Mem) { c.r[3] = kArea + 4 * r.below(8), c.r[4] = r.below(8) == 0 ? c.r[3] : kArea + 0x100; }
void two_and_numbers(Cpu& c, Random& r, Mem m) {
    two(c, r, m);
    for (unsigned f = 1; f < 4; ++f) c.ps0[f] = static_cast<double>(r.number(4));
}
void vector(Cpu& c, Random& r, Mem m) {
    matrices(c, r, m);
    c.ps1[6] = static_cast<double>(r.number(4)), c.ps1[12] = static_cast<double>(r.number(4));
}
void array(Cpu& c, Random& r, Mem) { c.r[3] = kArea, c.r[4] = kArea + 0x40, c.r[5] = kArea + 0x800, c.r[6] = 1 + r.below(12); }
void key_frame(Cpu& c, Random& r, Mem m) {
    const uint32_t n = 2 + r.below(20), more = r.below(2), halves_each = 3 + more;
    c.r[3] = kArea, c.r[4] = kArea + 0x100, c.gqr[5] = 0x00070007u;
    halves(m, kArea, n), halves(m, kArea + 4, more);
    int32_t at = static_cast<int32_t>(r.below(20)) - 10;
    const int32_t from = at;
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t key = c.r[4] + 2 * halves_each * k;
        halves(m, key, static_cast<uint32_t>(at) & 0xFFFFu);
        for (uint32_t i = 1; i < halves_each; ++i) halves(m, key + 2 * i, r.below(20) ? static_cast<uint32_t>(r.engine()) & 0xFFFFu : 0u);
        at += 1 + static_cast<int32_t>(r.below(30));
    }
    c.ps0[1] = static_cast<double>(static_cast<float>(from) + static_cast<float>(r.below(4000)) * static_cast<float>(at - from) / 4000.0f);
}
void interleave(Cpu& c, Random& r, Mem) { c.r[3] = kArea + 2 * r.below(8), c.r[4] = kArea + 0x400 + 2 * r.below(8), c.r[5] = kArea + 0x800, c.r[6] = r.below(200); }
void deform(Cpu& c, Random& r, Mem m) {
    const uint32_t cluster = kArea + 0x40, keys = kArea + 0x100, weights = kArea + 0x200, shapes = kArea + 0x80, lists = kArea + 0x400;
    const uint32_t n = 1 + r.below(24), count = 1 + r.below(4);
    c.r[3] = kArea, c.r[4] = kArea + 0x10, c.r[5] = cluster, c.r[6] = keys, c.r[7] = weights;
    c.r[2] = kArea + 0x1E00 + 31188;
    put32(m, kArea, shapes), put32(m, kArea + 0x14, kArea + 0x1000), put32(m, shapes + 24, kShape);
    halves(m, cluster + 16, count), halves(m, cluster + 18, n), put32(m, cluster + 24, lists);
    put32(m, kArea + 0x1E00, 0x3F800000u), put32(m, kArea + 0x1E04, 0xBF800000u), put32(m, kArea + 0x1E08, 0);
    for (uint32_t i = 0; i < n; ++i) halves(m, lists + 2 * i, r.below(100));
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t list = lists + 0x80 * (k + 1);
        put32(m, keys + 12 * k + 4, list);
        for (uint32_t i = 0; i < n; ++i) halves(m, list + 2 * i, static_cast<uint32_t>(r.engine()) & 0xE0FFu);
    }
}

constexpr Case kCases[] = {
    {"PSMTXCopy", 0x8509744CB83F4075ull, false, [](Cpu& c) { return try_native_mtx_copy(c); }, two},
    {"PSMTXConcat", 0xFE843FB1C3F33AF9ull, false, [](Cpu& c) { return try_native_mtx_concat(c, kUnit); }, matrices},
    {"J3DPSMtxArrayConcat", 0xA2746C91AD368052ull, true, [](Cpu& c) { return try_native_mtx_array_concat(c, kUnit); }, array},
    {"PSMTXScaleApply", 0xEEC4C008067BF09Dull, false, [](Cpu& c) { return try_native_mtx_scale_apply(c); }, two_and_numbers},
    {"PSMTXTransApply", 0xE5B8DAA740074CC9ull, false, [](Cpu& c) { return try_native_mtx_trans_apply(c); }, two_and_numbers},
    {"PSMTXInverse", 0x70B42F3FA16E2805ull, false, [](Cpu& c) { return try_native_mtx_inverse(c); }, two},
    {"J3DPSCalcInverseTranspose", 0x08390E099AAD1900ull, false, [](Cpu& c) { return try_native_inverse_transpose(c); }, two},
    {"PSMTXMultVec", 0x5C80E488422EED1Dull, false, [](Cpu& c) { return try_native_mtx_mult_vec(c); }, vector},
    {"PSMTXMultVecSR", 0xD4A75CB4C8D8758Cull, false, [](Cpu& c) { return try_native_mtx_mult_vec_sr(c); }, vector},
    {"PSVECCrossProduct", 0x5FCC4CFC2A89FC57ull, false, [](Cpu& c) { return try_native_vec_cross(c); }, matrices},
    {"J3DGetKeyFrameInterpolation<s>", 0xF3DF9892AAD209AFull, false, [](Cpu& c) { return try_native_key_frame_s16(c); }, key_frame},
    {"JASCalc::imixcopy", 0x577CB9E4607EAD4Eull, false, [](Cpu& c) { return try_native_interleave(c); }, interleave},
    {"J3DDeformer::deform_VtxPosF32", 0xC63FC3348665DBDFull, true, [](Cpu& c) { return try_native_deform_positions(c); }, deform},
};
constexpr uint64_t kTransform = 0xEC9EEEA46541C4E4ull;  // the movie decoder's blocks

uint64_t registers(const Cpu& c) {
    uint64_t h = sum(0xCBF29CE484222325u, c.r, sizeof c.r);
    h = sum(h, c.ps0, sizeof c.ps0), h = sum(h, c.ps1, sizeof c.ps1), h = sum(h, c.gqr, sizeof c.gqr);
    const uint32_t rest[] = {c.cr, c.lr, c.ctr, c.xer_so, c.xer_ov, c.xer_ca, c.xer_bc};
    return sum(h, rest, sizeof rest);
}
// (A sum over bytes as they lie in memory: every host this is built for is little-endian.)

int run(const Case& t, uint8_t* mem, bool print) {
    static const CpuHooks hooks{};
    uint64_t h = 0xCBF29CE484222325u;
    unsigned taken = 0;
    int bad = 0;
    Random r{std::mt19937(7)};
    std::vector<uint8_t> before(kSize);
    for (unsigned round = 0; round < kRounds; ++round) {
        Cpu c{};
        c.mem = mem, c.hooks = &hooks;
        const Mem m{mem, c};
        const uint32_t odd = round % 4 == 0 ? 5 : 0;
        for (uint32_t a = kArea; a < kArea + kSize; a += 4) put32(m, a, fp::fbits(r.number(odd)));
        for (uint32_t& g : c.r) g = static_cast<uint32_t>(r.engine());
        for (unsigned f = 0; f < 32; ++f) c.ps0[f] = static_cast<double>(r.number(0)), c.ps1[f] = static_cast<double>(r.number(0));
        c.cr = static_cast<uint32_t>(r.engine()), c.xer_so = r.below(2), c.xer_ca = r.below(2);
        c.r[1] = kArea + 0x1D00u;
        put32(m, kUnit, 0), put32(m, kUnit + 4, 0x3F800000u);
        t.arrange(c, r, m);
        const uint64_t held = registers(c);
        std::memcpy(before.data(), mem + kArea, kSize);
        const bool did = t.run(c);
        taken += did;
        if (!did && (registers(c) != held || (!t.may_write && std::memcmp(before.data(), mem + kArea, kSize) != 0))) {
            if (!bad++) std::printf("FAIL %s: said no in round %u with something changed\n", t.name, round);
        }
        h = sum(h, &did, 1);
        if (did) {
            const uint64_t after = registers(c);
            h = sum(h, &after, sizeof after), h = sum(h, mem + kArea, kSize);
        }
    }
    if (print) std::printf("%-32s 0x%016llXull, taken %u of %u\n", t.name, static_cast<unsigned long long>(h), taken, kRounds);
    // (A test in which a routine is never taken would test nothing.)
    if (taken < kRounds / 2) std::printf("FAIL %s: taken only %u times\n", t.name, taken), ++bad;
    if (!print && h != t.want) std::printf("FAIL %s: 0x%016llX, not 0x%016llX\n", t.name, static_cast<unsigned long long>(h), static_cast<unsigned long long>(t.want)), ++bad;
    return bad;
}

int transforms(bool print) {
    using namespace native_thp_detail;
    Random r{std::mt19937(11)};
    const Constants k{1.41421354f, 1.84775901f, 1.08239222f, 2.61312580f, 1024.0f};
    uint64_t h = 0xCBF29CE484222325u;
    for (unsigned round = 0; round < 20000; ++round) {
        alignas(32) float q[64];
        for (float& f : q) f = static_cast<float>(1 + r.below(200)) / 8.0f;
        Block b{};
        b.c[0] = static_cast<int16_t>(static_cast<int32_t>(r.below(800)) - 400);
        // As many coefficients as leave rows of every kind: none, up to 1, up to 3, up to 7.
        for (uint32_t left = r.below(3) == 0 ? r.below(40) : r.below(5); left; --left) {
            const uint32_t place = 1 + r.below(63);
            b.c[place] = static_cast<int16_t>(static_cast<int32_t>(r.below(61)) - 30);
            if (b.c[place]) b.set |= uint64_t{1} << place;
        }
        uint8_t pixels[64];
        transform(b, q, k, pixels, 32);
        h = sum(h, pixels, sizeof pixels);
    }
    if (print) return std::printf("%-32s 0x%016llXull\n", "THP blocks", static_cast<unsigned long long>(h)), 0;
    if (h != kTransform) return std::printf("FAIL THP blocks: 0x%016llX, not 0x%016llX\n", static_cast<unsigned long long>(h), static_cast<unsigned long long>(kTransform)), 1;
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    const bool print = argc > 1 && std::string_view(argv[1]) == "--print";
    if (!native::fused_here()) return std::puts("natives: this processor has no fused multiply-add, so none is used"), 0;
    GuestMemory memory;
    if (!memory.reserve() || !memory.commit(kArea, kSize) || !memory.commit(kShape, kShapeSize)) return std::puts("no memory"), 2;
    {
        Cpu c{};
        c.mem = memory.base();
        Random r{std::mt19937(3)};
        for (uint32_t a = 0; a < kShapeSize; a += 4) put32(Mem{c.mem, c}, kShape + a, fp::fbits(r.number(0)));
    }
    int bad = 0;
    for (const Case& t : kCases) bad += run(t, memory.base(), print);
    bad += transforms(print);
    std::puts(bad ? "natives: FAILED" : "natives: all tests passed");
    return bad ? 1 : 0;
}
#else
int main() {
    std::puts("natives: this build has none");
    return 0;
}
#endif
