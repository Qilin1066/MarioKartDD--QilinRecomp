#version 450
#extension GL_GOOGLE_include_directive : require
// Every GX draw's pixels: the texture environment (TEV) with its indirect textures, then what the
// console does with the result: Z texture, alpha test, fog, dither. In whole numbers wherever the
// console's are.
//
// One source, several modules (tools/build_shaders.py):
//   (nothing)      any draw: the registers are read, and the stages looped over, as it runs
//   STAGES=n       draws of n stages whose registers are specialization constants, so that what a draw
//                  doesn't use isn't there: the stages are written out and nothing depends on a register
//   ZTEX_DEPTH     also writes the depth, a Z texture's
//   COVERAGE       makes the alpha test for each sample (multisampling)
// The first and the last can be given the constants too (SHAPE_KNOWN).
//
// Sources: YAGCD 5.11.1 for the registers, US patents 7,034,828 (TEV), 7,002,591 (indirect
// textures), 6,580,430 (fog), 6,664,958 (Z textures) and 7,061,502 (alpha test), and libogc's gx.h
// and gx.c. What no source says is marked "observed": this renderer has always done so.
#define PIXEL_STATE
#include "state.glsl"

layout(location = 0) in vec4 lit0;
layout(location = 1) in vec4 lit1;
layout(location = 2) in vec3 coord[8];
layout(location = 0) out vec4 target;
layout(location = 1) out vec4 factor;  // the TEV's alpha in all four, to blend by (renderer.cpp may make it a second source)

layout(set = 1, binding = 0) uniform sampler2D maps[8];

// ---- the registers that shape the pixel: a draw's gx::ShapeWords, or read from its state

#define K(id, name) layout(constant_id = id) const uint name = 0u;
K(0, SHAPE_KNOWN)
K(1, K_COUNTS)
K(2, K_INDIRECT0) K(3, K_INDIRECT1) K(4, K_INDIRECT2) K(5, K_INDIRECT3)
K(6, K_INDIRECT4) K(7, K_INDIRECT5) K(8, K_INDIRECT6) K(9, K_INDIRECT7)
K(10, K_INDIRECT8) K(11, K_INDIRECT9) K(12, K_INDIRECT10) K(13, K_INDIRECT11)
K(14, K_INDIRECT12) K(15, K_INDIRECT13) K(16, K_INDIRECT14) K(17, K_INDIRECT15)
K(18, K_SHIFTS0) K(19, K_SHIFTS1) K(20, K_LOOKUPS)
K(21, K_ORDER0) K(22, K_ORDER1) K(23, K_ORDER2) K(24, K_ORDER3)
K(25, K_ORDER4) K(26, K_ORDER5) K(27, K_ORDER6) K(28, K_ORDER7)
K(29, K_COLOR0) K(30, K_ALPHA0) K(31, K_COLOR1) K(32, K_ALPHA1) K(33, K_COLOR2) K(34, K_ALPHA2) K(35, K_COLOR3) K(36, K_ALPHA3)
K(37, K_COLOR4) K(38, K_ALPHA4) K(39, K_COLOR5) K(40, K_ALPHA5) K(41, K_COLOR6) K(42, K_ALPHA6) K(43, K_COLOR7) K(44, K_ALPHA7)
K(45, K_COLOR8) K(46, K_ALPHA8) K(47, K_COLOR9) K(48, K_ALPHA9) K(49, K_COLOR10) K(50, K_ALPHA10) K(51, K_COLOR11) K(52, K_ALPHA11)
K(53, K_COLOR12) K(54, K_ALPHA12) K(55, K_COLOR13) K(56, K_ALPHA13) K(57, K_COLOR14) K(58, K_ALPHA14) K(59, K_COLOR15) K(60, K_ALPHA15)
K(61, K_ZTEXTURE)
K(62, K_SELECT0) K(63, K_SELECT1) K(64, K_SELECT2) K(65, K_SELECT3) K(66, K_SELECT4) K(67, K_SELECT5) K(68, K_SELECT6) K(69, K_SELECT7)
K(70, K_ALPHA_TEST)
#ifdef COVERAGE
layout(constant_id = 73) const uint SAMPLES = 4u;
#endif
#ifdef STAGES
// Draws into an EFB of eight bits a channel, with no logic op to help: 0x80 and the fog's bits of output_shape. What
// the draw hasn't is then left out, not asked for each pixel. 0: not known.
layout(constant_id = 74) const uint OUTPUT = 0u;
#else
const uint OUTPUT = 0u;
#endif
// 1: the device's samplers have no LOD bias (Metal's), and it is added here.
layout(constant_id = 75) const uint ADD_LOD_BIAS = 0u;

// What one stage reads of them.
struct Stage {
    uint color, alpha;  // the two combiners
    uint order;         // map, coordinate, rasterised colour (only the low 10 bits)
    uint konst;         // the konstants chosen: colour's, then alpha's, five bits each
    uint indirect;
};
#define EVEN(color, alpha, order, select, indirect) Stage(color, alpha, order, select >> 4u, indirect)
#define ODD(color, alpha, order, select, indirect) Stage(color, alpha, order >> 12u, select >> 14u, indirect)
#define STAGE_0 EVEN(K_COLOR0, K_ALPHA0, K_ORDER0, K_SELECT0, K_INDIRECT0)
#define STAGE_1 ODD(K_COLOR1, K_ALPHA1, K_ORDER0, K_SELECT0, K_INDIRECT1)
#define STAGE_2 EVEN(K_COLOR2, K_ALPHA2, K_ORDER1, K_SELECT1, K_INDIRECT2)
#define STAGE_3 ODD(K_COLOR3, K_ALPHA3, K_ORDER1, K_SELECT1, K_INDIRECT3)
#define STAGE_4 EVEN(K_COLOR4, K_ALPHA4, K_ORDER2, K_SELECT2, K_INDIRECT4)
#define STAGE_5 ODD(K_COLOR5, K_ALPHA5, K_ORDER2, K_SELECT2, K_INDIRECT5)
#define STAGE_6 EVEN(K_COLOR6, K_ALPHA6, K_ORDER3, K_SELECT3, K_INDIRECT6)
#define STAGE_7 ODD(K_COLOR7, K_ALPHA7, K_ORDER3, K_SELECT3, K_INDIRECT7)
#define STAGE_8 EVEN(K_COLOR8, K_ALPHA8, K_ORDER4, K_SELECT4, K_INDIRECT8)
#define STAGE_9 ODD(K_COLOR9, K_ALPHA9, K_ORDER4, K_SELECT4, K_INDIRECT9)
#define STAGE_10 EVEN(K_COLOR10, K_ALPHA10, K_ORDER5, K_SELECT5, K_INDIRECT10)
#define STAGE_11 ODD(K_COLOR11, K_ALPHA11, K_ORDER5, K_SELECT5, K_INDIRECT11)
#define STAGE_12 EVEN(K_COLOR12, K_ALPHA12, K_ORDER6, K_SELECT6, K_INDIRECT12)
#define STAGE_13 ODD(K_COLOR13, K_ALPHA13, K_ORDER6, K_SELECT6, K_INDIRECT13)
#define STAGE_14 EVEN(K_COLOR14, K_ALPHA14, K_ORDER7, K_SELECT7, K_INDIRECT14)
#define STAGE_15 ODD(K_COLOR15, K_ALPHA15, K_ORDER7, K_SELECT7, K_INDIRECT15)

// What becomes of the pixel, as output_shape has it: bits (0-3 are the fog's projection and curve).
const uint OUT_FOG_RANGE = 0x10u, OUT_RGBA6 = 0x20u, OUT_DITHER = 0x40u, OUT_ALPHA = 0x80u;

ivec4 sizes(uint i) { return registers.sizes[i]; }
vec4 konst(uint i) { return vec4(registers.konst[i]); }
uint alpha_references() { return bp(0xF3u); }
uint constant_alpha() { return draw.flags >> 24u; }
uint ztexture_bias() { return bp(0xF4u); }

// The console's numbers are whole ones, and are held here as floats: none is past 2^24, up to which a
// float has every one of them, and every sum, product and halving below is exact. A GPU multiplies and
// adds floats at its full rate; 32-bit integers it multiplies at a quarter of it, or in several steps.
float below(float x, float size) { return x - size * floor(x * (1.0 / size)); }  // x modulo a power of two
vec4 rounded(vec4 unit) { return floor(unit * 255.0 + 0.5); }                     // 0 to 1, in bytes

// Is the draw's shape known as the shader is compiled? Then a stage's shortcuts are choices the compiler
// makes; otherwise they would be work for each pixel, and the general sums are done.
#ifdef STAGES
const bool KNOWN = true;
#else
#define KNOWN (SHAPE_KNOWN != 0u)
#endif

// A register that shapes the pixel: a constant where the draw's shape is known.
#ifdef STAGES
uint shape(uint known, uint reg) { return known; }
#else
uint shape(uint known, uint reg) {
    if (SHAPE_KNOWN != 0u) return known;
    return bp(reg);
}
#endif
// (No part of the shape: worked out by the renderer, renderer.cpp's output_word, in the flags' third byte.)
uint output_shape() {
    uint word = (draw.flags >> 16u) & 0xFFu;
    return OUTPUT != 0u ? (word & OUT_ALPHA) | (OUTPUT & 0x1Fu) : word;
}
// The draw's flags. With a second output to blend by, the constant alpha can always be written.
uint output_flags() {
    uint flags = (draw.flags & FLAG_DUAL_SOURCE) != 0u ? draw.flags & ~FLAG_BLENDS_BY_ALPHA : draw.flags;
    return OUTPUT != 0u ? flags & FLAG_BLENDS_BY_ALPHA : flags;
}

#ifndef STAGES
Stage stage_of(uint n) {
    if (SHAPE_KNOWN != 0u) {
        switch (n) {  // (not an array: until the loop is unrolled it would be held in registers)
        case 0u: return STAGE_0;
        case 1u: return STAGE_1;
        case 2u: return STAGE_2;
        case 3u: return STAGE_3;
        case 4u: return STAGE_4;
        case 5u: return STAGE_5;
        case 6u: return STAGE_6;
        case 7u: return STAGE_7;
        case 8u: return STAGE_8;
        case 9u: return STAGE_9;
        case 10u: return STAGE_10;
        case 11u: return STAGE_11;
        case 12u: return STAGE_12;
        case 13u: return STAGE_13;
        case 14u: return STAGE_14;
        default: return STAGE_15;
        }
    }
    uvec4 combiners = bp_vector((0xC0u + 2u * n) >> 2u);
    uvec2 pair = (n & 1u) == 0u ? combiners.xy : combiners.zw;
    uint order = bp(0x28u + (n >> 1u)), select = bp(0xF6u + (n >> 1u)), indirect = bp(0x10u + n);
    return (n & 1u) == 0u ? EVEN(pair.x, pair.y, order, select, indirect) : ODD(pair.x, pair.y, order, select, indirect);
}

#endif

uint swap_table(uint n) {  // two bits a component, red's lowest
    uint red_green = n == 0u ? shape(K_SELECT0, 0xF6u) : n == 1u ? shape(K_SELECT2, 0xF8u) : n == 2u ? shape(K_SELECT4, 0xFAu) : shape(K_SELECT6, 0xFCu);
    uint blue_alpha = n == 0u ? shape(K_SELECT1, 0xF7u) : n == 1u ? shape(K_SELECT3, 0xF9u) : n == 2u ? shape(K_SELECT5, 0xFBu) : shape(K_SELECT7, 0xFDu);
    return (red_green & 0xFu) | ((blue_alpha & 0xFu) << 4u);
}
vec4 swapped(vec4 v, uint n) {
    uint t = swap_table(n);
    if (t == 0xE4u) return v;  // (each component itself)
    return vec4(v[t & 3u], v[(t >> 2u) & 3u], v[(t >> 4u) & 3u], v[t >> 6u]);
}

// ---- what stages hand on

vec4 prev, reg0, reg1, reg2;   // the four registers, eleven bits and a sign's worth a component
bvec4 color_byte = bvec4(false), alpha_byte = bvec4(false);  // which of them are known to hold bytes
vec4 combined;                 // what the last stage run put in its registers
bool byte_color = false, byte_alpha = false;                 // ... and whether those are bytes
ivec2 moved = ivec2(0);        // its texture coordinate
int bump = 0;                  // the last bump alpha an indirect texture gave
vec4 texel;                    // the texel it sampled, before its swap table

// ---- texture coordinates, in 1/128 texel

// Coordinate i, 0 to 1 across the texture.
vec2 coordinate(uint i) {
    vec3 c = coord[i];
    return c.z == 0.0 ? c.xy : c.xy / c.z;  // (no q, no division: observed)
}

const float FURTHEST = 1073741824.0;  // (what an int surely holds)
vec2 direct_coordinate(uint i) {
    return trunc(clamp(coordinate(i) * (128.0 * vec2(sizes(i).zw)), vec2(-FURTHEST), vec2(FURTHEST)));
}

// The LOD bias of a map, for ADD_LOD_BIAS: the game's, in 1/32 from BP 0x80-0x83 and 0xA0-0xA3, and the
// player's. Without mipmaps the sampler's range leaves level 0.
float lod_bias(uint map) {
    uint mode = first_bp((map < 4u ? 0x80u : 0x9Cu) + map);
    float players = (mode & 0x60u) != 0u ? (float((draw.flags >> LOD_BIAS_AT) & 31u) - 8.0) / 4.0 : 0.0;  // (with mipmaps)
    return float(bitfieldExtract(int(mode), 9, 8)) / 32.0 + players;
}

vec4 sampled(uint map, vec2 at) {
    // By the console's size of the map, which an enlarged copy's or a replacement's isn't.
    vec2 place = at / (128.0 * vec2(sizes(map).xy));
    if (ADD_LOD_BIAS != 0u) return rounded(texture(maps[map], place, lod_bias(map)));
    return rounded(texture(maps[map], place));
}
// The same, its level of detail that of coordinate i as the vertices have it (GXSetTevIndirect's
// utcLod): an indirect texture's jumps don't take the texel from a smaller level.
vec4 sampled_unmodified(uint map, vec2 at, uint i) {
    vec2 size = vec2(sizes(map).xy), plain = coordinate(i) * vec2(sizes(i).zw) / size;
    float wider = ADD_LOD_BIAS != 0u ? exp2(lod_bias(map)) : 1.0;
    return rounded(textureGrad(maps[map], at / (128.0 * size), dFdx(plain) * wider, dFdy(plain) * wider));
}

// The direct coordinate's low bits, down to a modulus of 256, 128 .. 16 texels.
int wrapped(int x, uint mode) { return mode == 0u ? x : mode < 6u ? x & ((0x10000 >> mode) - 1) : 0; }  // (7: observed)

// A stage's coordinate moved by an indirect texture.
ivec2 moved_coordinate(uint word, ivec2 direct) {
    uint source = word & 3u, format = (word >> 2u) & 3u, matrix = (word >> 9u) & 3u, kind = (word >> 11u) & 3u;
    bool there = source < ((shape(K_COUNTS, 0u) >> 16u) & 7u);

    ivec3 stu = ivec3(0);  // the texel's alpha, blue and green (observed)
    if (there) {
        uint lookup = shape(K_LOOKUPS, 0x27u) >> (6u * source);
        uint shifts = (source < 2u ? shape(K_SHIFTS0, 0x25u) : shape(K_SHIFTS1, 0x26u)) >> (8u * (source & 1u));
        stu = ivec3(sampled(lookup & 7u, vec2(ivec2(direct_coordinate((lookup >> 3u) & 7u)) >> ivec2(shifts & 15u, (shifts >> 4u) & 15u))).abg);
    }

    // The bump alpha is five bits at most, from the byte's low end but for the 8-bit format, at the top of a byte.
    uint which = (word >> 7u) & 3u;
    if (which != 0u) {
        int byte = which == 1u ? stu.x : which == 2u ? stu.y : stu.z;
        bump = format == 0u ? byte & 0xF8 : (byte << (format == 1u ? 5 : format == 2u ? 4 : 3)) & 0xFF;
    }

    // The offsets, from its high end.
    ivec2 offset = ivec2(0);
    if (there && matrix != 0u && kind != 3u) {  // (3: observed)
        if (format != 0u) stu >>= int(format) + 2;
        stu += ivec3((uvec3(word) >> uvec3(4u, 5u, 6u)) & 1u) * (format == 0u ? -128 : 1);
        ivec4 row = registers.indirect[2u * matrix - 2u];
        if (kind == 0u) {
            ivec3 second = registers.indirect[2u * matrix - 1u].xyz;
            offset = ivec2(row.x * stu.x + row.y * stu.y + row.z * stu.z, second.x * stu.x + second.y * stu.y + second.z * stu.z) >> 3;
        } else {
            offset = (direct * (kind == 1u ? stu.x : stu.y)) >> 8;
        }
        // By the matrix's scale, 2^-17 to 2^46. (From 2^24 on nothing is left in 24 bits; GLSL has no
        // shift by 32 and more.)
        offset = row.w >= 0 ? offset >> row.w : row.w > -24 ? offset << -row.w : ivec2(0);
    }

    ivec2 sum = ivec2(wrapped(direct.x, (word >> 13u) & 7u), wrapped(direct.y, (word >> 16u) & 7u)) + offset;
    if ((word & 0x100000u) != 0u) sum += moved;
    return (sum << 8) >> 8;  // 24 bits with a sign (observed)
}

// ---- a stage's inputs

vec4 rasterised(uint choice, uint table) {
    if (choice < 2u) return swapped(rounded(clamp(choice == 0u ? lit0 : lit1, 0.0, 1.0)), table);
    return vec4(choice == 5u ? bump : choice == 6u ? bump | (bump >> 5) : 0);
}

vec4 konstant(uint color, uint alpha) {
    vec4 v = vec4(0.0);  // (what no selection gives: observed)
    if (color < 8u) v.rgb = vec3((int(8u - color) * 255 + 4) >> 3);  // eighths, to the nearest (observed)
    else if (color >= 12u) {
        vec4 k = konst(color & 3u);
        v.rgb = color < 16u ? k.rgb : vec3(k[(color >> 2u) & 3u]);
    }
    if (alpha < 8u) v.a = float((int(8u - alpha) * 255 + 4) >> 3);
    else if (alpha >= 16u) v.a = konst(alpha & 3u)[(alpha >> 2u) & 3u];
    return v;
}

struct Inputs { vec4 tex, ras, konst; };

vec4 held(uint n) { return n == 0u ? prev : n == 1u ? reg0 : n == 2u ? reg1 : reg2; }
const uint C_ONE = 12u, C_ZERO = 15u, A_ZERO = 7u;
vec3 color_input(uint n, Inputs i) {
    if (n >= C_ONE) return n == C_ONE ? vec3(255.0) : n == 13u ? vec3(128.0) : n == 14u ? i.konst.rgb : vec3(0.0);
    vec4 v = n < 8u ? held(n >> 1u) : n < 10u ? i.tex : i.ras;
    return (n & 1u) == 0u ? v.rgb : v.aaa;
}
float alpha_input(uint n, Inputs i) {
    return n < 4u ? held(n).a : n == 4u ? i.tex.a : n == 5u ? i.ras.a : n == 6u ? i.konst.a : 0.0;
}
// Is the input surely a byte? (A register is once a stage has clamped what it wrote there.)
bool color_is_byte(uint n) { return KNOWN && (n >= 8u || ((n & 1u) == 0u ? color_byte : alpha_byte)[n >> 1u]); }
bool alpha_is_byte(uint n) { return KNOWN && (n >= 4u || alpha_byte[n]); }
// A, B and C are bytes, whatever the register holds; D is all of it.
vec3 color_low(uint n, Inputs i) {
    vec3 v = color_input(n, i);
    return color_is_byte(n) ? v : vec3(below(v.r, 256.0), below(v.g, 256.0), below(v.b, 256.0));
}
float alpha_low(uint n, Inputs i) {
    float v = alpha_input(n, i);
    return alpha_is_byte(n) ? v : below(v, 256.0);
}

// ---- a stage

// Compare mode: is A above (or equal to) B? The first three operations look at the colour's
// components as one number, of one, two or three bytes; the fourth at each by itself.
bool compared(uint word, vec3 a, vec3 b) {
    uint size = (word >> 20u) & 3u;
    vec3 place = vec3(1.0, size == 0u ? 0.0 : 256.0, size == 2u ? 65536.0 : 0.0);
    float x = dot(a, place), y = dot(b, place);
    return (word & 0x40000u) != 0u ? x == y : x > y;
}

// (d + bias +- lerp(a, b, c)) x scale, on whole numbers, and clamped: a stage's sum, for the colour's
// three components or for alpha (T is vec3 or float). `word` is the register; is_zero and is_one say
// which inputs are known to be nothing or, c alone, all; d_byte, that d is a byte. `byte`: is the result?
//
// 256ths: 255 is to count as one, so c is one more from 128 up. Taken to the nearest, but for a halved
// one, whose fraction is dropped (all observed).
#define SUM(NAME, T)                                                                                                    \
T NAME(uint word, T a, T b, T c, T d, bvec4 is_zero, bool is_one, bool d_byte, out bool byte) {                          \
    uint bias = (word >> 16u) & 3u, scale = (word >> 20u) & 3u;                                                          \
    bool minus = (word & 0x40000u) != 0u, halved = scale == 3u, clamped = (word & 0x80000u) != 0u;                       \
    float up = scale == 1u ? 2.0 : scale == 2u ? 4.0 : 1.0;                                                              \
    bool no_part = false;                                                                                                \
    T part;                                                                                                              \
    if (KNOWN && (is_zero.z || is_one)) {  /* one of the two as it is: no fraction */                                    \
        no_part = is_one ? is_zero.y : is_zero.x;                                                                        \
        part = (is_one ? b : a) * up;                                                                                    \
    } else {                                                                                                             \
        T share = c + step(T(128.0), c);                                                                                 \
        if (KNOWN && is_zero.x) no_part = is_zero.y, part = b * share;                                                   \
        else if (KNOWN && is_zero.y) part = a * (256.0 - share);                                                         \
        else part = a * 256.0 + (b - a) * share;                                                                         \
        part = floor(part * (up / 256.0) + (halved ? 0.0 : minus ? 127.0 / 256.0 : 0.5));                                \
    }                                                                                                                    \
    float more = bias == 1u ? 128.0 : bias == 2u ? -128.0 : 0.0;                                                         \
    bool no_base = KNOWN && is_zero.w && more == 0.0;                                                                    \
    T base = more == 0.0 ? d * up : (d + more) * up;                                                                     \
    T sum = no_base ? (minus ? -part : part) : KNOWN && no_part ? base : minus ? base - part : base + part;              \
    if (halved) sum = floor(sum * 0.5);                                                                                  \
    /* What can't be outside needn't be held inside. */                                                                  \
    bool above = KNOWN && (no_base || (d_byte && bias != 2u)) && (!minus || no_part);                                    \
    bool within = KNOWN && up == 1.0 && (no_base || (KNOWN && no_part && d_byte && more == 0.0));                        \
    byte = KNOWN && (clamped || (above && within));                                                                      \
    if (above && within) return sum;                                                                                     \
    if (clamped) return above ? min(sum, T(255.0)) : clamp(sum, T(0.0), T(255.0));                                       \
    return above && up == 1.0 ? sum : clamp(sum, T(-1024.0), T(1023.0));                                                 \
}
SUM(color_sum, vec3)
SUM(alpha_sum, float)

// The stage's alpha, from its inputs and the colour's A and B (which a comparison may look at).
float stage_alpha(Stage s, Inputs i, vec3 a, vec3 b, out bool byte) {
    uvec4 from = (uvec4(s.alpha) >> uvec4(13u, 10u, 7u, 4u)) & 7u;
    float aa = alpha_low(from.x, i), ab = alpha_low(from.y, i), ac = alpha_low(from.z, i), ad = alpha_input(from.w, i);
    if ((s.alpha & 0x30000u) != 0x30000u) return alpha_sum(s.alpha, aa, ab, ac, ad, equal(from, uvec4(A_ZERO)), false, alpha_is_byte(from.w), byte);
    bool met = (s.alpha & 0x300000u) != 0x300000u ? compared(s.alpha, a, b) : (s.alpha & 0x40000u) != 0u ? aa == ab : aa > ab;
    float r = ad + (met ? ac : 0.0);
    byte = KNOWN && (s.alpha & 0x80000u) != 0u;
    return (s.alpha & 0x80000u) != 0u ? clamp(r, 0.0, 255.0) : clamp(r, -1024.0, 1023.0);
}

#if defined(STAGES) && !defined(COVERAGE)
bool alpha_test(uint test, float alpha);
// The last stage's alpha is often there before its texel (full-screen effects: two depths compared, then the
// picture read where they say so). Where it fails the test in all four pixels of a two by two, they end here,
// without the read. Not one of them alone: the others take their level of detail from the differences.
void end_early(Stage s, Inputs i) {
    uvec4 from = (uvec4(s.alpha) >> uvec4(13u, 10u, 7u, 4u)) & 7u;
    uvec2 a_b = (uvec2(s.color) >> uvec2(12u, 8u)) & 15u;
    bool compares = (s.alpha & 0x30000u) == 0x30000u && (s.alpha & 0x300000u) != 0x300000u;
    uint test = K_ALPHA_TEST, join = (test >> 6u) & 3u;
    bool first = (test & 7u) == 7u, second = ((test >> 3u) & 7u) == 7u;  // (always passed)
    if ((s.order & 0x40u) == 0u || (join == 0u ? first && second : join == 1u && (first || second))) return;
    if (any(equal(from, uvec4(4u))) || (compares && any(equal(a_b >> 1u, uvec2(4u))))) return;  // (it does need the texel)
    bool byte;
    float alpha = stage_alpha(s, i, color_low(a_b.x, i), color_low(a_b.y, i), byte);
    float alive = alpha_test(test, byte ? alpha : below(alpha, 256.0)) ? 1.0 : 0.0;
    alive += abs(dFdxFine(alive));
    if (alive + abs(dFdyFine(alive)) == 0.0) discard;
}
#else
void end_early(Stage s, Inputs i) {}
#endif

void run(Stage s, bool last) {
    uint map = s.order & 7u, from = (s.order >> 3u) & 7u, choice = (s.order >> 7u) & 7u;
    vec2 at = direct_coordinate(from);
    if (s.indirect != 0u) {
        moved = moved_coordinate(s.indirect, ivec2(at));
        at = vec2(moved);
    } else {
        moved = ivec2(at);
    }

    Inputs i;
    i.tex = texel = vec4(255.0);  // (no texture: observed)
    i.ras = rasterised(choice, s.alpha & 3u);
    i.konst = konstant(s.konst & 31u, (s.konst >> 5u) & 31u);
    if (last && OUTPUT != 0u) end_early(s, i);  // (a sixth more to compile: only in the pipelines made for a busy GPU)
    if ((s.order & 0x40u) != 0u) {
        texel = (s.indirect & 0x80000u) != 0u ? sampled_unmodified(map, at, from) : sampled(map, at);
        i.tex = swapped(texel, (s.alpha >> 2u) & 3u);
    }

    uvec4 of_color = (uvec4(s.color) >> uvec4(12u, 8u, 4u, 0u)) & 15u;
    vec3 a = color_low(of_color.x, i), b = color_low(of_color.y, i), c = color_low(of_color.z, i), d = color_input(of_color.w, i);

    vec4 r;
    bool color_known, alpha_known;  // (to be bytes)
    if ((s.color & 0x30000u) == 0x30000u) {
        if ((s.color & 0x300000u) == 0x300000u) r.rgb = d + mix(vec3(0.0), c, (s.color & 0x40000u) != 0u ? equal(a, b) : greaterThan(a, b));
        else r.rgb = d + (compared(s.color, a, b) ? c : vec3(0.0));
        color_known = KNOWN && (s.color & 0x80000u) != 0u;
        r.rgb = (s.color & 0x80000u) != 0u ? clamp(r.rgb, 0.0, 255.0) : clamp(r.rgb, -1024.0, 1023.0);
    } else {
        r.rgb = color_sum(s.color, a, b, c, d, equal(of_color, uvec4(C_ZERO)), of_color.z == C_ONE, color_is_byte(of_color.w), color_known);
    }
    r.a = stage_alpha(s, i, a, b, alpha_known);

    uint color_to = (s.color >> 22u) & 3u, alpha_to = (s.alpha >> 22u) & 3u;
    if (color_to == 0u) prev.rgb = r.rgb;
    else if (color_to == 1u) reg0.rgb = r.rgb;
    else if (color_to == 2u) reg1.rgb = r.rgb;
    else reg2.rgb = r.rgb;
    if (alpha_to == 0u) prev.a = r.a;
    else if (alpha_to == 1u) reg0.a = r.a;
    else if (alpha_to == 2u) reg1.a = r.a;
    else reg2.a = r.a;
    color_byte[color_to] = color_known, alpha_byte[alpha_to] = alpha_known;
    byte_color = color_known, byte_alpha = alpha_known;
    combined = r;
}

// The pixel the stages make: where the last one wrote, cut to bytes.
vec4 combine() {
    prev = vec4(registers.tev[0]), reg0 = vec4(registers.tev[1]), reg1 = vec4(registers.tev[2]), reg2 = vec4(registers.tev[3]);
#ifdef STAGES
    run(STAGE_0, STAGES == 1);
#if STAGES > 1
    run(STAGE_1, STAGES == 2);
#endif
#if STAGES > 2
    run(STAGE_2, STAGES == 3);
#endif
#if STAGES > 3
    run(STAGE_3, STAGES == 4);
#endif
#if STAGES > 4
    run(STAGE_4, STAGES == 5);
#endif
#if STAGES > 5
    run(STAGE_5, STAGES == 6);
#endif
#if STAGES > 6
    run(STAGE_6, STAGES == 7);
#endif
#if STAGES > 7
    run(STAGE_7, STAGES == 8);
#endif
#if STAGES > 8
    run(STAGE_8, STAGES == 9);
#endif
#if STAGES > 9
    run(STAGE_9, STAGES == 10);
#endif
#if STAGES > 10
    run(STAGE_10, STAGES == 11);
#endif
#if STAGES > 11
    run(STAGE_11, STAGES == 12);
#endif
#if STAGES > 12
    run(STAGE_12, STAGES == 13);
#endif
#if STAGES > 13
    run(STAGE_13, STAGES == 14);
#endif
#if STAGES > 14
    run(STAGE_14, STAGES == 15);
#endif
#if STAGES > 15
    run(STAGE_15, STAGES == 16);
#endif
#else
    uint stages = ((shape(K_COUNTS, 0u) >> 10u) & 15u) + 1u;
    for (uint n = 0u; n < stages; ++n) run(stage_of(n), false);
#endif
    vec4 pixel = combined;
    if (!byte_color) pixel.rgb = vec3(below(pixel.r, 256.0), below(pixel.g, 256.0), below(pixel.b, 256.0));
    if (!byte_alpha) pixel.a = below(pixel.a, 256.0);
    return pixel;
}

// ---- the alpha test

// (Always and never first, so that a known one leaves nothing: a module that never discards keeps
// the GPU's early depth test.)
bool passes(uint how, float alpha, float reference) {
    if (how == 7u) return true;
    if (how == 0u) return false;
    if (KNOWN) {
        if (how == 1u) return alpha < reference;
        if (how == 2u) return alpha == reference;
        if (how == 3u) return alpha <= reference;
        if (how == 4u) return alpha > reference;
        return how == 5u ? alpha != reference : alpha >= reference;
    }
    uint is = alpha < reference ? 1u : alpha == reference ? 2u : 4u;  // the comparison's bits: less, equal, greater
    return (how & is) != 0u;
}
bool alpha_test(uint test, float alpha) {
    uint references = alpha_references();
    bool first = passes(test & 7u, alpha, float(references & 0xFFu)), second = passes((test >> 3u) & 7u, alpha, float((references >> 8u) & 0xFFu));
    uint join = (test >> 6u) & 3u;
    return join == 0u ? first && second : join == 1u ? first || second : join == 2u ? first != second : first == second;
}

#ifdef COVERAGE
// Vulkan's standard sample places, in sixteenths of a pixel, four bits a sample from the lowest.
ivec2 sample_place(uint i) {
    uint xs = SAMPLES == 2u ? 0x4Cu : SAMPLES == 4u ? 0xA2E6u : 0xFB135D79u;
    uint ys = SAMPLES == 2u ? 0x4Cu : SAMPLES == 4u ? 0xEA62u : 0x1F7D39B5u;
    return ivec2((xs >> (4u * i)) & 15u, (ys >> (4u * i)) & 15u);
}
// The samples whose own alpha passes.
int covered(uint test, float alpha) {
    vec2 slope = vec2(dFdx(alpha), dFdy(alpha));
    int mask = 0;
    for (uint i = 0u; i < SAMPLES; ++i) {
        float there = alpha + dot(slope, vec2(sample_place(i) - 8) / 16.0);
        if (alpha_test(test, clamp(roundEven(there), 0.0, 255.0))) mask |= 1 << i;
    }
    return mask;
}
#endif

// ---- depth and fog

const float DEPTHS = 16777216.0;  // 2^24
int pixel_depth() { return int(clamp(gl_FragCoord.z * DEPTHS, 0.0, DEPTHS - 1.0)); }

// The depth after a Z texture: the last stage's texel (US 6,664,958), as a number at the low end of 24
// bits, and a bias. (Before that stage's swap table: no source says which.)
int textured_depth(int depth) {
    uint word = shape(K_ZTEXTURE, 0xF5u), format = word & 3u, how = (word >> 2u) & 3u;
    if (how == 0u) return depth;
    // (Where the bytes are is this renderer's texture decoder's doing.)
    ivec4 t = ivec4(texel);
    int z = format == 0u ? t.a : format == 1u ? t.r | (t.a << 8) : (t.r << 16) | (t.g << 8) | t.b;
    return (z + int(ztexture_bias() & 0xFFFFFFu) + (how == 1u ? depth : 0)) & 0xFFFFFF;
}

// What the fog's range adjustment multiplies the eye's depth by (US 6,580,430; libogc's
// GX_InitFogAdjTable and GX_SetFogRangeAdj): ten factors, for a pixel 32, 64 .. 320 console pixels to
// either side of the centre column, where it is one; straight lines between them, and the last beyond.
// (The console works it out for two by two pixels at a time: libogc. Here it is each pixel's.)
float range_factor(uint i) { return i == 0u ? 1.0 : registers.fog_range[(i - 1u) >> 2u][(i - 1u) & 3u]; }
float range_adjustment(float centre) {
    float place = min(abs(gl_FragCoord.x / draw.scale_x - centre) / 32.0, 10.0);
    uint i = min(uint(place), 9u);
    return mix(range_factor(i), range_factor(i + 1u), place - float(i));
}

// How much of the fog's colour a pixel at this depth has, in 256ths.
float fog_density(uint word, int depth) {
    vec4 terms = registers.fog;  // A, C, and the range adjustment's centre
    float eye;
    if ((word & 1u) != 0u) {
        eye = terms.x * float(depth) / DEPTHS;
    } else {
        ivec2 b = registers.fog_b.xy;
        int below = b.x - (depth >> b.y);
        // (Nothing below the line: as far as can be. No source has it.)
        eye = below != 0 ? terms.x * DEPTHS / float(below) : sign(terms.x) * 1e30;
    }
    if ((word & OUT_FOG_RANGE) != 0u) eye *= range_adjustment(terms.z);
    float f = clamp(eye - terms.y, 0.0, 1.0);
    uint curve = (word >> 1u) & 7u;
    if (curve >= 4u) {
        bool backward = curve >= 6u;
        float t = backward ? 1.0 - f : f;
        if ((curve & 1u) != 0u) t *= t;
        t = exp2(-8.0 * t);
        f = backward ? t : 1.0 - t;
    }  // (else linear; 1 and 3 too: observed)
    return floor(f * 256.0 + 0.5);
}

void main() {
    vec4 pixel = combine();
    int depth = textured_depth(pixel_depth());

    uint test = shape(K_ALPHA_TEST, 0xF3u);
#ifndef STAGES
    if (SHAPE_KNOWN == 0u) test >>= 16u;  // (the constant is the register's bits from 16 up)
#endif
#ifdef COVERAGE
    int mask = covered(test, pixel.a);
    if (mask == 0) discard;
    gl_SampleMask[0] = mask;
#else
    if (!alpha_test(test, pixel.a)) discard;
#endif
    if (pixel.a == 1.0) pixel.a = 0.0;  // (observed; no source has it)

    uint word = output_shape(), flags = output_flags();
#ifdef ZTEX_DEPTH
    gl_FragDepth = float(depth) / DEPTHS;
#endif
    if ((word & 0xEu) != 0u) {
        float fog = fog_density(word, depth);
        pixel.rgb = floor((pixel.rgb * (256.0 - fog) + vec3(registers.fog_color.rgb) * fog) * (1.0 / 256.0));
    }

    // What the EFB keeps of it: eight bits a channel, or six. (An RGB565 EFB is drawn with eight.)
    bool six_bits = (flags & FLAG_TRUE_COLOR) == 0u && (word & OUT_RGBA6) != 0u;
    if (six_bits && (word & OUT_DITHER) != 0u) {
        // Dither, after the fog: less than one step of what is kept, by the console's pixels in twos
        // (observed; libogc speaks of a pattern of four by four, which no source gives). A colour's own
        // top bits come off first, so white stays white.
        ivec2 at = ivec2(gl_FragCoord.xy / vec2(draw.scale_x, draw.scale_y)) & 1;
        int part = 2 * (at.x ^ at.y) + at.y;
        pixel.rgb += float(part) - floor(pixel.rgb * (1.0 / 64.0));
    }

    float stored = (word & OUT_ALPHA) != 0u && (flags & FLAG_BLENDS_BY_ALPHA) == 0u ? float(constant_alpha()) : pixel.a;
    vec4 bytes = vec4(pixel.rgb, stored);
    target = six_bits ? floor(bytes * 0.25) / 63.0 : bytes / 255.0;
    factor = vec4(six_bits ? floor(pixel.a * 0.25) / 63.0 : pixel.a / 255.0);

    // Help for a logic op made by blending (renderer.cpp's kLogicBlend).
    uint help = (flags >> 4u) & 3u;
    if (help == 1u) target = vec4(0.0);
    else if (help == 2u) target = vec4(1.0);
    else if (help == 3u) target = 1.0 - target;
}
