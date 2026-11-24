// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The app's stereo rectification into an intermediate pair: ONE pass over the
// whole side-by-side output (2W x H), both eyes, through the same map as the
// preview (shaders/rectify_map.glsl, also compiled into the C++ reference).
// The viewfinder does NOT use this pass (it rectifies as it samples, one
// resample); it serves the debug dump and is the seam for a pixel consumer
// (the encoder stage: rectify straight into its input with the same map, in
// its own format, rather than through an 8-bit RGBA copy). Colour: BT.601 full
// range, chroma zero 128/255, chroma assumed centred (see preview.frag).
#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D planeY;  // R8, 2W x H
layout(binding = 1) uniform sampler2D planeUV; // R8G8, W x H/2

struct Eye {
    vec4 k, model, d0, d1, rt0, rt1, rt2;
};
layout(std140, binding = 2) uniform Rect {
    vec4 rect; // f, cx, cy, W
    vec4 size; // H, 1/(2W), 1/H, 0
    Eye eye[2];
} u;

#include "rectify_map.glsl"

void main() {
    float W = u.rect.w;
    vec2 p = gl_FragCoord.xy - vec2(0.5); // integer pixel centres
    int e = p.x >= W ? 1 : 0;
    float ru = p.x - float(e) * W;
    float rv = p.y;
    Eye E = u.eye[e];

    vec3 r = dxr_rect_to_raw(u.rect, E.k, E.model, E.d0, E.d1, E.rt0, E.rt1, E.rt2, ru, rv);
    if (r.z < 0.5) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    float rx = r.x;
    float ry = r.y;

    // Into the side-by-side textures; each eye only samples its own half.
    vec2 uv = vec2((float(e) * W + rx + 0.5) * u.size.y, (ry + 0.5) * u.size.z);
    vec2 lo = vec2(0.5 * float(e), 0.0), hi = lo + vec2(0.5, 1.0);
    vec2 t0 = 0.5 / vec2(textureSize(planeY, 0));
    vec2 t1 = 0.5 / vec2(textureSize(planeUV, 0));
    float Y = texture(planeY, clamp(uv, lo + t0, hi - t0)).r;
    vec2 cbcr = texture(planeUV, clamp(uv, lo + t1, hi - t1)).rg - vec2(128.0 / 255.0); // BT.601 full range zero
    vec3 rgb = vec3(Y + 1.402 * cbcr.y,
                    Y - 0.344136 * cbcr.x - 0.714136 * cbcr.y,
                    Y + 1.772 * cbcr.x);
    outColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
