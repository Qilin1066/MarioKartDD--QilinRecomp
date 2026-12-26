// What the GX shaders (gx.vert, gx.frag) and FSR 3's motion pass (fsr3_object_motion.vert) share: a
// draw's push constants, its state in the states' buffer, and the arithmetic of a vertex's position.
//
// First the project's part, the layout: it is the C++'s (renderer.cpp's Push, and gx.hpp's State).
// From "the position" on it is the console's arithmetic, and the same for any project.

// A state is 312 vectors of 16 bytes, and a frame's states lie one after another. The vectors where
// its members start:
const uint STATE_VECTORS = 312u;
const uint AT_MATRICES = 0u;          // 64 rows: positions and texture coordinates
const uint AT_NORMAL_MATRICES = 64u;  // 32 rows
const uint AT_DUAL_MATRICES = 96u;    // 64 rows
const uint AT_LIGHTS = 160u;          // 8 lights of 5: colour, cosine and distance attenuation, position, direction
const uint AT_PROJECTION = 200u;      // 4 rows
const uint AT_CLIP = 204u;
const uint AT_MATERIALS = 205u;       // ambient 0 and 1, material 0 and 1
const uint AT_XF = 209u;              // 8 vectors of XF registers
const uint AT_BP = 217u;              // the 256 BP registers, four to a vector
const uint AT_SIZES = 281u;           // map i's size in xy, coordinate i's scale in zw
const uint AT_TEV = 289u;             // PREV, C0, C1, C2
const uint AT_KONST = 293u;
const uint AT_INDIRECT = 297u;        // 3 matrices of 2 rows
const uint AT_FOG_B = 303u;
const uint AT_FOG_COLOR = 304u;
const uint AT_FOG = 307u;
const uint AT_FOG_RANGE = 309u;

layout(set = 0, binding = 0, std430) readonly buffer States { uvec4 at[]; } states;

layout(push_constant) uniform Draw {
    uint number;      // the state's, in the buffer
    uint has;         // the vertex's attributes (HAS_)
    uint flags;       // (FLAG_)
    float scale_y;    // target pixels a console pixel, down and across
    float point_size;
    float scale_x;
} draw;

const uint HAS_NORMAL = 0x2u, HAS_TANGENT = 0x4u, HAS_BINORMAL = 0x8u, HAS_COLOR0 = 0x10u, HAS_TEXCOORD0 = 0x40u;
const uint FLAG_BLENDS_BY_ALPHA = 0x1u, FLAG_TRUE_COLOR = 0x100u, FLAG_DUAL_SOURCE = 0x200u;
const uint FLAG_LOD_BIAS = 0x400u, LOD_BIAS_AT = 11u;  // the samplers have no LOD bias (Metal): added here, with the player's

#ifdef LAST_FRAME
// The motion pass alone: the same states once more, with last frame's matrices.
layout(set = 1, binding = 0, std430) readonly buffer LastStates { uvec4 at[]; } last_states;
#endif

// Vector v of the draw's state; `last`, a constant of the caller's, asks for last frame's (LAST_FRAME).
uvec4 state_in(const bool last, uint v) {
#ifdef LAST_FRAME
    if (last) return last_states.at[STATE_VECTORS * draw.number + v];
#endif
    return states.at[STATE_VECTORS * draw.number + v];
}
uvec4 state(uint v) { return state_in(false, v); }

// BP register `reg` of the draw.
uint bp(uint reg) { return state(AT_BP + (reg >> 2u))[reg & 3u]; }

vec4 matrix_row(const bool last, uint row) { return uintBitsToFloat(state_in(last, AT_MATRICES + (row & 63u))); }

// ---- the position
//
// gx.vert and the motion pass have to agree to the last bit: the second is tested against the first's
// depth. Both come here, everything is `precise` (no sum may be fused in one shader and not in the
// other), and the sums are written out, a dot product's order being the driver's to choose.
float times_point(vec4 row, vec3 p) {
    precise float sum = row.x * p.x + row.y * p.y + row.z * p.z + row.w;
    return sum;
}
// The sizes of what it adds up, which its rounding goes by.
float size_of_terms(vec4 row, vec3 p) {
    precise float sum = abs(row.x * p.x) + abs(row.y * p.y) + abs(row.z * p.z) + abs(row.w);
    return sum;
}
vec3 eye_position(const bool last, vec3 position, uint row) {
    precise vec3 eye = vec3(times_point(matrix_row(last, row), position), times_point(matrix_row(last, row + 1u), position),
                            times_point(matrix_row(last, row + 2u), position));
    return eye;
}
vec4 clip_position(const bool last, vec3 eye) {
    precise vec4 p;
    p.x = times_point(uintBitsToFloat(state_in(last, AT_PROJECTION)), eye);
    p.y = times_point(uintBitsToFloat(state_in(last, AT_PROJECTION + 1u)), eye);
    vec4 depth_row = uintBitsToFloat(state_in(last, AT_PROJECTION + 2u));
    p.z = times_point(depth_row, eye);
    p.w = times_point(uintBitsToFloat(state_in(last, AT_PROJECTION + 3u)), eye);
    // To Vulkan's clip space. GX's depth runs from -w (near) to 0 (far); z and w of `clip` turn that
    // into w to 0, or into a part of it where the viewport can't. The signs of its x and y are those of
    // the viewport's half sizes (Vulkan is given positive ones): a negative one mirrors the picture.
    // Their sizes then move it, right and down to left and up, to where the console samples a pixel.
    // That is a place on the screen, the same whichever way round the picture is: after the mirroring,
    // and never turned round with it. Vulkan's y points down, as the console's screen does.
    vec4 clip = uintBitsToFloat(state_in(last, AT_CLIP));
    precise vec4 q;
    q.x = (clip.x < 0.0 ? -p.x : p.x) - p.w * abs(clip.x);
    q.y = (clip.y < 0.0 ? -p.y : p.y) - p.w * abs(clip.y);
    q.z = p.w * clip.w - p.z * clip.z;
    q.w = p.w;
    // A depth outside by no more than rounding is on the plane: a flat picture drawn at the near or the
    // far plane, a ten-millionth in front of it once transformed, would else be cut away whole.
    // With a projection's two terms, z is rounded four times above (a product, a sum, and the same
    // for `clip`), each by at most 2^-24 of the terms' size: 2^-22 in all. The terms are the measure,
    // not w: far away in perspective they are much the smaller, and a share of w would let in what lies
    // well past the far plane.
    precise float slack = (size_of_terms(depth_row, eye) * abs(clip.z) + abs(p.w * clip.w)) * (1.0 / 4194304.0);
    precise float past_near = q.z - q.w;
    if (q.w > 0.0) {
        if (past_near > 0.0 && past_near <= slack) q.z = q.w;
        else if (q.z < 0.0 && -q.z <= slack) q.z = 0.0;
    }
    return q;
}
