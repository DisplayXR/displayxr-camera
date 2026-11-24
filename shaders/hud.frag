// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The debug HUD, drawn at the same place in both eyes: zero disparity, on the glass.
#version 450
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D hud;
layout(push_constant) uniform Push {
    vec4 rect;
    vec4 uvMax;
    ivec4 flags;
} pc;
vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}
void main() {
    vec4 c = texture(hud, vUV);
    if (pc.flags.x != 0) {
        c.rgb = srgbToLinear(c.rgb);
    }
    outColor = c;
}
