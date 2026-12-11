// FSR 3's motion vectors (renderer.cpp, "FSR 3"): a draw of the 3D scene
// drawn again into the motion image, placed by this frame's position matrices
// and projection exactly as gx.vert places it (so it meets its own depth),
// and by last frame's (the matrices paired with this frame's, interp.hpp's
// Blender at phase 0: the camera's motion and the object's alike). Both clip
// positions go to fsr3_object_motion.frag. Compiled to SPIR-V by
// tools/gen/fsr3_motion_spirv.sh.
#version 450
#extension GL_GOOGLE_include_directive : require
#include "state.glsl"

layout(std430, set = 1, binding = 0) readonly buffer Before {
    State before[];
};

layout(location = 0) in vec3 a_pos;
layout(location = 14) in uvec3 a_mtx;

layout(location = 0) out vec4 now;
layout(location = 1) out vec4 then;

// The same maths as gx.vert's, for the same depth.
invariant gl_Position;

void main() {
    vec4 rawpos = vec4(a_pos, 1.0);
    uint posidx = a_mtx[0] & 0xFFu;
    vec4 P0 = S.posmtx[posidx], P1 = S.posmtx[posidx + 1u], P2 = S.posmtx[posidx + 2u];
    vec4 pos = vec4(dot(P0, rawpos), dot(P1, rawpos), dot(P2, rawpos), 1.0);
    vec4 o_pos = vec4(dot(S.projection[0], pos), dot(S.projection[1], pos), dot(S.projection[2], pos), dot(S.projection[3], pos));
    o_pos.z = o_pos.w * S.pixel_center.w - o_pos.z * S.pixel_center.z;
    o_pos.xy *= sign(S.pixel_center.xy * vec2(1.0, -1.0));
    o_pos.xy = o_pos.xy - o_pos.w * S.pixel_center.xy;
    gl_Position = vec4(o_pos.x, -o_pos.y, o_pos.z, o_pos.w);
    now = gl_Position;
    // Last frame's place (its matrices read where they are: a State is 5 KB).
    #define B before[pc.state]
    pos = vec4(dot(B.posmtx[posidx], rawpos), dot(B.posmtx[posidx + 1u], rawpos), dot(B.posmtx[posidx + 2u], rawpos), 1.0);
    vec4 p = vec4(dot(B.projection[0], pos), dot(B.projection[1], pos), dot(B.projection[2], pos), dot(B.projection[3], pos));
    p.z = p.w * B.pixel_center.w - p.z * B.pixel_center.z;
    p.xy *= sign(B.pixel_center.xy * vec2(1.0, -1.0));
    p.xy = p.xy - p.w * B.pixel_center.xy;
    then = vec4(p.x, -p.y, p.z, p.w);
}
