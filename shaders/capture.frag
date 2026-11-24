// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// What the capture stage STORES: one eye of the rectified, UNCONVERGED pair,
// drawn into its viewport of the output (a still's eye, or one half of a
// video frame), through the same map as the preview (rectify_map.glsl). The
// stored pixel (relative to the viewport) goes to a rectified pixel of source
// eye src.z by the affine map (scale to the output size, and the half turn
// that makes the pair upright: src/capture_geometry.h EyeMap); no convergence
// shift, no mirror, no crop. Colour as rectify.frag: BT.601 full range in,
// sRGB-encoded RGB out (the JPEG / encoder input).
#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D planeY;  // R8, side by side
layout(binding = 1) uniform sampler2D planeUV; // R8G8, side by side

struct Eye {
    vec4 k, model, d0, d1, rt0, rt1, rt2;
};
layout(std140, binding = 2) uniform Rect {
    vec4 rect; // f, cx, cy, W
    vec4 size; // H, 1/(2W), 1/H, 0
    Eye eye[2];
} u;

layout(push_constant) uniform Push {
    vec4 map; // ax, bx, ay, by: rectified = a * stored + b
    vec4 src; // viewport origin x, y (target pixels), source eye, 0
} pc;

#include "rectify_map.glsl"

void main() {
    vec2 p = gl_FragCoord.xy - vec2(0.5) - pc.src.xy;
    float ru = pc.map.x * p.x + pc.map.y;
    float rv = pc.map.z * p.y + pc.map.w;
    int e = pc.src.z > 0.5 ? 1 : 0;
    Eye E = u.eye[e];
    vec3 r = dxr_rect_to_raw(u.rect, E.k, E.model, E.d0, E.d1, E.rt0, E.rt1, E.rt2, ru, rv);
    if (r.z < 0.5) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    float W = u.rect.w;
    vec2 uv = vec2((float(e) * W + r.x + 0.5) * u.size.y, (r.y + 0.5) * u.size.z);
    vec2 lo = vec2(0.5 * float(e), 0.0), hi = lo + vec2(0.5, 1.0);
    vec2 t0 = 0.5 / vec2(textureSize(planeY, 0));
    vec2 t1 = 0.5 / vec2(textureSize(planeUV, 0));
    float Y = texture(planeY, clamp(uv, lo + t0, hi - t0)).r;
    vec2 cbcr = texture(planeUV, clamp(uv, lo + t1, hi - t1)).rg - vec2(128.0 / 255.0);
    vec3 rgb = vec3(Y + 1.402 * cbcr.y,
                    Y - 0.344136 * cbcr.x - 0.714136 * cbcr.y,
                    Y + 1.772 * cbcr.x);
    outColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
