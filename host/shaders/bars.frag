#version 450
// The bars beside a picture that doesn't fill the window (or above and below it): the picture itself over the whole
// window, far out of focus and dark, so a 4:3 menu on a wide screen isn't framed in black. The picture is drawn over
// its own part after.
#extension GL_GOOGLE_include_directive : require
#include "present.glsl"

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 colour;

void main() {
    // 64 taps evenly over a disc (the golden angle from one to the next), the middle ones heavier.
    const vec2 size = vec2(textureSize(frame, 0));
    const vec2 reach = 0.13 * vec2(size.y / size.x, 1.0);
    vec3 sum = vec3(0.0);
    float all = 0.0;
    for (int i = 0; i < 64; ++i) {
        const float out_ = sqrt((float(i) + 0.5) / 64.0), turn = 2.39996323 * float(i);
        const float weight = 1.0 - 0.8 * out_ * out_;
        sum += weight * textureLod(frame, uv + reach * out_ * vec2(cos(turn), sin(turn)), 0.0).rgb;
        all += weight;
    }
    colour = shown(0.35 * sum / all);
}
