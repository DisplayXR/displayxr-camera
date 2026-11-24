// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// One displayed eye of the viewfinder. The tile UV goes through the eye's affine
// map (src/view_math.h: fill crop, convergence shift, selfie mirror, the turn that
// makes the frame upright) to the eye's own UV; outside 0..1 is the uncovered
// edge (black). Then into the eye's rectangle of its images, and NV12 (BT.601
// full range, XR_DXR_stereo_camera §5.3) or RGBA to RGB.
#version 450
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D plane0; // Y (NV12) or RGBA
layout(binding = 1) uniform sampler2D plane1; // interleaved CbCr (NV12)

layout(push_constant) uniform Push {
    vec4 rowS;    // half_s = dot(rowS.xyz, vec3(x, y, 1))
    vec4 rowT;    // half_t = dot(rowT.xyz, vec3(x, y, 1))
    vec4 rect;    // .xy = the eye's offset in its images, .zw = its scale
    ivec4 flags;  // .x = 0 NV12 / 1 RGBA, .y = 1 when the target is _SRGB
} pc;

vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

void main() {
    vec3 p = vec3(vUV, 1.0);
    vec2 h = vec2(dot(pc.rowS.xyz, p), dot(pc.rowT.xyz, p));
    if (any(lessThan(h, vec2(0.0))) || any(greaterThan(h, vec2(1.0)))) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 uv = pc.rect.xy + h * pc.rect.zw;
    // Each eye only ever samples its own rectangle: clamp half a texel inside
    // it, per plane (the CbCr plane has half the texels), so the bilinear
    // filter never reaches across the seam into the other eye.
    vec2 lo = pc.rect.xy, hi = pc.rect.xy + pc.rect.zw;
    vec2 t0 = 0.5 / vec2(textureSize(plane0, 0));
    vec2 uv0 = clamp(uv, lo + t0, hi - t0);
    vec3 rgb;
    if (pc.flags.x == 0) {
        vec2 t1 = 0.5 / vec2(textureSize(plane1, 0));
        vec2 uv1 = clamp(uv, lo + t1, hi - t1);
        float y = texture(plane0, uv0).r;
        vec2 cbcr = texture(plane1, uv1).rg - vec2(0.5);
        rgb = vec3(y + 1.402 * cbcr.y,
                   y - 0.344136 * cbcr.x - 0.714136 * cbcr.y,
                   y + 1.772 * cbcr.x);
    } else {
        rgb = texture(plane0, uv0).rgb;
    }
    rgb = clamp(rgb, 0.0, 1.0);
    if (pc.flags.y != 0) {
        rgb = srgbToLinear(rgb); // the _SRGB attachment encodes on store
    }
    outColor = vec4(rgb, 1.0);
}
