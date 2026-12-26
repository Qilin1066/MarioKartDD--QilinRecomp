#version 450
// The frame at its own size or larger, scaled by the sampler alone: plain.frag without the area
// filter, for when the display knows no window pixel holds more than one of the frame's. (There it
// asked the frame's size and took two derivatives at every pixel, only to find that out.)
#extension GL_GOOGLE_include_directive : require
#include "present.glsl"

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 colour;

void main() { colour = shown(textureLod(frame, uv, 0.0).rgb); }
