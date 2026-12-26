// What the GX shaders (gx.vert, gx.frag) and FSR 3's motion pass (fsr3_object_motion.vert) share: a
// draw's push constants, its state's uniform blocks, and the arithmetic of a vertex's position.
//
// First the project's part, the layout: it is the C++'s (renderer.cpp's Push, and gx.hpp's State).
// From "the position" on it is the console's arithmetic, and the same for any project.

// A draw's state comes in seven parts, each a uniform block at an offset of its own in the frame's buffer
// (renderer.cpp's pack_states: a part that is the state before's isn't written again). A uniform block, not
// a storage buffer indexed by the draw: what lies at a place known as the shader is compiled is then a
// constant to the GPU, not a load from memory for every vertex and pixel.
#ifdef PIXEL_STATE
layout(set = 0, binding = 5, std140) uniform Pixel {
    uvec4 last_bp[9];        // the BP registers from 0xDC on, four to a vector
    ivec4 sizes[8];          // map i's size in xy, coordinate i's scale in zw
    ivec4 tev[4];            // PREV, C0, C1, C2
    ivec4 konst[4];
    ivec4 indirect[6];       // 3 matrices of 2 rows
    ivec4 fog_b;
    uvec4 fog_color;
    uvec4 unused[2];
    vec4 fog;
    vec4 unused_too;
    vec4 fog_range[3];
} registers;
const uint FIRST_LAST_BP = 55u;
layout(set = 0, binding = 6, std140) uniform Registers {
    uvec4 other[9];          // (the transform's)
    uvec4 bp[55];            // the BP registers before 0xDC
} first_registers;
uint first_bp(uint reg) { return first_registers.bp[reg >> 2u][reg & 3u]; }
#ifdef STAGES
// (All that is read where the draw's shape is known. The others aren't there for such a draw, but where the
// shader adds the LOD bias: renderer.cpp's needs_registers.)
uint bp(uint reg) { return registers.last_bp[(reg >> 2u) - FIRST_LAST_BP][reg & 3u]; }
#else
uvec4 bp_vector(uint i) { return i < FIRST_LAST_BP ? first_registers.bp[i] : registers.last_bp[i - FIRST_LAST_BP]; }
// BP register `reg` of the draw.
uint bp(uint reg) { return bp_vector(reg >> 2u)[reg & 3u]; }
#endif
#else
layout(set = 0, binding = 0, std140) uniform Matrices {
    vec4 rows[64];           // positions and texture coordinates
} matrices;
#ifndef LAST_FRAME
layout(set = 0, binding = 2, std140) uniform Normals { vec4 rows[32]; } normals;
layout(set = 0, binding = 3, std140) uniform DualMatrices { vec4 rows[64]; } dual_matrices;
layout(set = 0, binding = 4, std140) uniform Lights {
    vec4 vectors[40];        // 8 lights of 5: colour, cosine and distance attenuation, position, direction
} lights;
#endif
layout(set = 0, binding = 1, std140) uniform Transform {
    vec4 last_lights[8];     // (the lights')
    vec4 projection[4];
    vec4 clip;
    ivec4 materials[4];      // ambient 0 and 1, material 0 and 1
    uvec4 xf[8];             // XF registers
} transform;
#endif

layout(push_constant) uniform Draw {
    uint has;         // the vertex's attributes (HAS_)
    uint flags;       // (FLAG_)
    float scale_y;    // target pixels a console pixel, down and across
    float point_size;
    float scale_x;
} draw;

const uint HAS_NORMAL = 0x2u, HAS_TANGENT = 0x4u, HAS_BINORMAL = 0x8u, HAS_COLOR0 = 0x10u, HAS_TEXCOORD0 = 0x40u;
// (The flags' third byte is gx.frag's OUT_ bits, the fourth the constant alpha.)
const uint FLAG_BLENDS_BY_ALPHA = 0x1u, FLAG_TRUE_COLOR = 0x100u, FLAG_DUAL_SOURCE = 0x200u;
const uint LOD_BIAS_AT = 11u;  // five bits: the player's LOD bias in quarters, 8 more (gx.frag's ADD_LOD_BIAS alone reads it)

#ifndef PIXEL_STATE
#ifdef LAST_FRAME
// The motion pass alone: the same states once more, with last frame's matrices.
layout(set = 1, binding = 0, std140) uniform LastMatrices { vec4 rows[64]; } last_matrices;
layout(set = 1, binding = 1, std140) uniform LastTransform { vec4 last_lights[8]; vec4 projection[4]; vec4 clip; } last_transform;
#endif

// `last`, a constant of the caller's, asks for last frame's (LAST_FRAME).
vec4 matrix_row(const bool last, uint row) {
#ifdef LAST_FRAME
    if (last) return last_matrices.rows[row & 63u];
#endif
    return matrices.rows[row & 63u];
}
vec4 projection_row(const bool last, uint row) {
#ifdef LAST_FRAME
    if (last) return last_transform.projection[row];
#endif
    return transform.projection[row];
}
vec4 clip_terms(const bool last) {
#ifdef LAST_FRAME
    if (last) return last_transform.clip;
#endif
    return transform.clip;
}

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
    p.x = times_point(projection_row(last, 0u), eye);
    p.y = times_point(projection_row(last, 1u), eye);
    vec4 depth_row = projection_row(last, 2u);
    p.z = times_point(depth_row, eye);
    p.w = times_point(projection_row(last, 3u), eye);
    // To Vulkan's clip space. GX's depth runs from -w (near) to 0 (far); z and w of `clip` turn that
    // into w to 0, or into a part of it where the viewport can't. The signs of its x and y are those of
    // the viewport's half sizes (Vulkan is given positive ones): a negative one mirrors the picture.
    // Their sizes then move it, right and down to left and up, to where the console samples a pixel.
    // That is a place on the screen, the same whichever way round the picture is: after the mirroring,
    // and never turned round with it. Vulkan's y points down, as the console's screen does.
    vec4 clip = clip_terms(last);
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
#endif
