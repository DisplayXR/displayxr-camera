// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// A screen-aligned quad (triangle strip, 4 vertices) at a rect given in NDC.
#version 450
layout(location = 0) out vec2 vUV;
layout(push_constant) uniform Push {
    vec4 rect;   // x0, y0, x1, y1 (NDC, y down)
    vec4 uvMax;  // .xy = the used part of the texture
    ivec4 flags; // .x = 1 when the target is _SRGB
} pc;
void main() {
    vec2 c = vec2(gl_VertexIndex & 1, (gl_VertexIndex >> 1) & 1);
    vUV = c * pc.uvMax.xy;
    gl_Position = vec4(mix(pc.rect.xy, pc.rect.zw, c), 0.0, 1.0);
}
