#version 450
#extension GL_GOOGLE_include_directive : require
// Every GX draw's vertices: what the console's transform unit (XF) does with one. The position, the
// four colour channels with their lights, and up to eight texture coordinates, all from the XF
// registers and memory in the draw's state (state.glsl). Lines and points are Vulkan's own.
//
// Sources: YAGCD 5.11.3-5.11.4 for the registers, US patents 6,639,595 (lighting) and 7,307,640
// (emboss), and libogc's gx.h and gx.c. What no source says is marked "observed": this renderer has
// always done so.
#include "state.glsl"

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec3 tangent;
layout(location = 3) in vec3 binormal;
layout(location = 4) in vec4 color0;
layout(location = 5) in vec4 color1;
layout(location = 6) in vec2 texcoord[8];
layout(location = 14) in uvec3 matrix_rows;  // nine bytes: the position's row, then each texture coordinate's

layout(location = 0) out vec4 lit0;
layout(location = 1) out vec4 lit1;
layout(location = 2) out vec3 coord[8];  // s, t, q: divided by q for each pixel
invariant gl_Position;

// What the pixel shader takes of all this, where the draw's shape is known (renderer.cpp's
// vertex_needs): how many of the coordinates, counted from the first, and of the colours. The rest is
// left out: nobody sees it. (Outputs nobody reads were worked out for each vertex all the same.)
layout(constant_id = 80) const uint COORDINATES = 8u;
layout(constant_id = 81) const uint COLORS = 2u;

float dot_self(vec3 v) { return dot(v, v); }
// v at length one; a zero vector stays zero (no source says what the console makes of it).
vec3 unit(vec3 v) {
    float d = dot_self(v);
    return d > 0.0 ? v * inversesqrt(d) : vec3(0.0);
}

// ---- normals

struct Surface {
    vec3 at;        // the vertex in eye space
    vec3 normal;    // the unit normal there
    uint row;       // the position matrix's row
};

// One index selects both matrices: the normal matrix's rows are 32 to memory, and wrap (observed).
vec3 turned(uint row, vec3 v) {
    return vec3(dot(normals.rows[row & 31u].xyz, v),
                dot(normals.rows[(row + 1u) & 31u].xyz, v),
                dot(normals.rows[(row + 2u) & 31u].xyz, v));
}

// ---- lights

// A channel's control register.
const uint LIT = 0x2u, MATERIAL_VERTEX = 0x1u, AMBIENT_VERTEX = 0x40u;
const uint ATTENUATED = 0x200u, SPOT = 0x400u;
const uint LIGHT_BITS = 0x7FBCu;  // the lights and how they shine: all but the material's and ambient's sources
uint lights_of(uint control) { return ((control >> 2u) & 0xFu) | ((control >> 7u) & 0xF0u); }

vec4 light_vector(uint light, uint k) { return lights.vectors[5u * light + k]; }

// max(0, c0 + c1 x + c2 x^2) over a second polynomial, as a number whatever they are: a light's
// share is a small integer in the end, so a limit far above any that shows is no loss.
const float BRIGHTEST = 100000.0;
float falloff(vec3 above, float x, vec3 below, float y) {
    float top = max(0.0, above.x + x * (above.y + x * above.z));
    float bottom = below.x + y * (below.y + y * below.z);
    if (bottom == 0.0) return top > 0.0 ? BRIGHTEST : 0.0;
    return clamp(top / bottom, -BRIGHTEST, BRIGHTEST);
}

// What one light adds to a channel, RGBA in 1/255ths.
ivec4 shine(uint light, uint control, Surface s) {
    vec3 way = light_vector(light, 3u).xyz - s.at;
    float squared = min(dot_self(way), 3e38);  // (never infinite: lights that only have a direction are put very far away)
    bool attenuated = (control & ATTENUATED) != 0u;
    // From the vertex to the light. With the light in the vertex there is no direction: the normal
    // if nothing else asks for one (observed), else none.
    vec3 toward = squared > 0.0 ? way * inversesqrt(squared) : attenuated ? vec3(0.0) : s.normal;
    float facing = dot(s.normal, toward);

    uint diffuse = (control >> 7u) & 3u;
    float strength = diffuse == 0u ? 1.0 : diffuse == 1u ? facing : diffuse == 2u ? max(0.0, facing) : 0.0;  // (3: observed)

    if (attenuated) {
        vec3 cosine = light_vector(light, 1u).xyz, distances = light_vector(light, 2u).xyz;
        vec3 direction = light_vector(light, 4u).xyz;
        if ((control & SPOT) != 0u) {
            strength *= falloff(cosine, max(0.0, dot(toward, direction)), distances, sqrt(squared));
        } else {
            // Specular: `direction` is the half-angle vector, and both polynomials take the same cosine.
            // (The patent's "faces the light" is a cosine above zero.)
            float c = facing > 0.0 ? max(0.0, dot(s.normal, direction)) : 0.0;
            // Observed, and in no source: with a diffuse function too, which libogc never sets, the
            // second polynomial's coefficients are taken at length one.
            if (diffuse != 0u) distances = unit(distances);
            strength *= falloff(cosine, c, distances, c);
        }
    }
    return ivec4(roundEven(strength * light_vector(light, 0u)));  // (to the nearest: observed)
}

// a x b / 255 as the console has it (observed): b counts one more from 128 up, so 255 is one.
ivec4 scaled(ivec4 a, ivec4 b) { return (a * (b + (b >> 7))) >> 8; }

// The channels' colours, 0-255. Colour and alpha have a control register each, and mostly the same
// lights: then the sum found for the one serves the other.
void light_channels(Surface s, uvec4 controls, uint channels, out ivec4 result[2]) {
    uint summed = 0u;  // the light bits `sum` is for
    ivec4 sum = ivec4(0);
    for (uint n = 0u; n < 4u; ++n) {
        uint c = n >> 1u;
        bool alpha = (n & 1u) != 0u;
        if (c >= channels) {
            if (!alpha) result[c] = ivec4(0);
            continue;
        }
        uint control = controls[n];
        ivec4 vertex = ivec4(roundEven((c == 0u ? color0 : color1) * 255.0));
        ivec4 material = (control & MATERIAL_VERTEX) != 0u ? vertex : transform.materials[2u + c];
        ivec4 light = ivec4(255);
        if ((control & LIT) != 0u) {
            if ((control & LIGHT_BITS) != summed) {
                summed = control & LIGHT_BITS;
                sum = ivec4(0);
                uint on = lights_of(control);
                for (uint l = 0u; l < 8u; ++l)
                    if (((on >> l) & 1u) != 0u) sum += shine(l, control, s);
            }
            ivec4 ambient;
            if ((control & AMBIENT_VERTEX) != 0u) {
                ambient = vertex;
                // (Without a colour 0, location 4 holds colour 1: as an alpha it isn't asked for. Observed.)
                if (c == 0u && (draw.has & HAS_COLOR0) == 0u) ambient.a = 255;
            } else {
                ambient = transform.materials[c];
            }
            // Clamped once, at the end: lights that take away count.
            light = clamp(ambient + sum, ivec4(0), ivec4(255));
        }
        ivec4 shaded = scaled(material, light);
        if (alpha) result[c].a = shaded.a;
        else result[c] = shaded;
    }
}

// ---- texture coordinates

const uint TEXGEN_REGULAR = 0u, TEXGEN_EMBOSS = 1u, TEXGEN_COLOR0 = 2u, TEXGEN_COLOR1 = 3u;
uint texgen_kind(uint reg) { return (reg >> 4u) & 7u; }

float number(float x) { return (floatBitsToUint(x) & 0x7FFFFFFFu) > 0x7F800000u ? 1.0 : x; }  // a NaN is 1 (observed)

// A texgen's input, from the attribute as the vertex has it; (0, 0, 1) where it has none (observed).
vec3 texgen_input(uint reg) {
    uint source = (reg >> 7u) & 31u;
    vec3 v = vec3(0.0, 0.0, 1.0);
    if (source == 0u) v = position;
    else if (source == 1u) { if ((draw.has & HAS_NORMAL) != 0u) v = normal; }
    else if (source == 3u) { if ((draw.has & HAS_TANGENT) != 0u) v = tangent; }
    else if (source == 4u) { if ((draw.has & HAS_BINORMAL) != 0u) v = binormal; }
    else if (source >= 5u && source < 13u && (draw.has & (HAS_TEXCOORD0 << (source - 5u))) != 0u) v = vec3(texcoord[source - 5u], 1.0);
    if ((reg & 4u) == 0u) v.z = 1.0;
    return vec3(number(v.x), number(v.y), number(v.z));
}

void make_coordinates(Surface s, ivec4 lit[2]) {
    uint count = min(transform.xf[1].z, COORDINATES);
    bool dual = (transform.xf[1].y & 1u) != 0u;
    for (uint i = 0u; i < 8u; ++i) {
        if (i >= COORDINATES || i >= count) {
            coord[i] = vec3(0.0);
            continue;
        }
        uint reg = transform.xf[2u + (i >> 2u)][i & 3u];
        uint kind = texgen_kind(reg);
        vec3 c;
        if (kind == TEXGEN_EMBOSS) {
            // An earlier coordinate, moved along the surface towards the light.
            uint from = (reg >> 12u) & 7u;
            c = from < i ? coord[from] : vec3(0.0);  // (no earlier one: observed)
            vec3 toward = unit(light_vector((reg >> 15u) & 7u, 3u).xyz - s.at);
            // (Tangent and binormal keep the length the matrix gives them: it is the effect's strength.)
            c.xy += vec2(dot(toward, turned(s.row, tangent)), dot(toward, turned(s.row, binormal)));
        } else if (kind == TEXGEN_COLOR0 || kind == TEXGEN_COLOR1) {
            c = vec3(vec2(lit[kind - TEXGEN_COLOR0].rg) / 255.0, 1.0);
        } else {
            vec3 v = texgen_input(reg);
            uint row = matrix_rows[(i + 1u) >> 2u] >> (8u * ((i + 1u) & 3u));
            c = vec3(times_point(matrix_row(false, row), v), times_point(matrix_row(false, row + 1u), v), 1.0);
            if ((reg & 2u) != 0u) c.z = times_point(matrix_row(false, row + 2u), v);
        }
        if (dual) {
            uint second = transform.xf[4u + (i >> 2u)][i & 3u];
            if ((second & 0x100u) != 0u) c = unit(c);
            c = vec3(times_point(dual_matrices.rows[second & 63u], c),
                     times_point(dual_matrices.rows[(second + 1u) & 63u], c),
                     times_point(dual_matrices.rows[(second + 2u) & 63u], c));
        }
        // Observed: a transformed coordinate that ends with no q.
        if (kind == TEXGEN_REGULAR && c.z == 0.0) c.xy = clamp(c.xy * 0.5, vec2(-1.0), vec2(1.0));
        coord[i] = c;
    }
}

void main() {
    Surface s;
    s.row = matrix_rows.x & 0xFFu;
    s.at = eye_position(false, position, s.row);
    gl_Position = clip_position(false, s.at);

    uvec4 xf = transform.xf[0];
    // Colour 0, alpha 0, colour 1, alpha 1: their control registers.
    uvec4 controls = uvec4(xf.y, xf.w, xf.z, transform.xf[1].x);
    // A channel past those the game asks for is black, but a texture coordinate made from it isn't
    // (observed): it is worked out if one is.
    bvec4 low = equal(transform.xf[2] & 0x60u, uvec4(0x20u)), high = equal(transform.xf[3] & 0x60u, uvec4(0x20u));
    bool for_coordinates = COORDINATES != 0u && (any(low) || any(high));
    uint channels = for_coordinates ? 2u : min(xf.x, COLORS);
    // (The normal is for the lights alone.)
    s.normal = channels != 0u && ((controls.x | controls.y | controls.z | controls.w) & LIT) != 0u ? unit(turned(s.row, normal)) : vec3(0.0);

    ivec4 lit[2];
    light_channels(s, controls, channels, lit);
    lit0 = xf.x > 0u ? vec4(lit[0]) / 255.0 : vec4(0.0);
    lit1 = xf.x > 1u ? vec4(lit[1]) / 255.0 : vec4(0.0);

    make_coordinates(s, lit);
    gl_PointSize = draw.point_size;
}
