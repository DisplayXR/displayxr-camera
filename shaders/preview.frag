// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// One displayed eye of the viewfinder. The tile UV goes through the eye's affine
// map (src/view_math.h: fill crop, convergence shift, selfie mirror, the turn that
// makes the frame upright) to the eye's own UV in the RECTIFIED eye; outside 0..1
// is the uncovered edge (black), and so is a tile point further from the clip's
// centre (clipC.xy: the picture's area's centre) than the eye's clip (rowS.w,
// rowT.w: the common window and the picture's area, the same in both eyes). A RAW pair (flags.x == 2) is rectified here, as
// it is sampled (shaders/rectify_map.glsl): one resample from the lens pixels to
// the screen. Then into the eye's rectangle of its images, and NV12 or RGBA to RGB.
// A RAW pair in hardware buffers (flags.x == 4, XR_DXR_stereo_camera spec v9 §5.10)
// is rectified the same way, then the published-eye point goes into the eye's own
// buffer (rowU / rowV: eyeRect + eyeRotation) and is read through the Y'CbCr
// sampler, which converts with the colour the runtime states (src/ahb_import.h).
//
// Colour: NV12 is BT.601 full range (XR_DXR_stereo_camera §5.3): chroma zero is
// 128/255, not 0.5. Chroma siting assumed CENTRED (JPEG / JFIF: each CbCr sample
// sits at the centre of its 2x2 luma block), which is what sampling the half-size
// plane at the same normalised coordinate as luma implements; a camera that
// co-sites chroma (MPEG-2 "left") would be off by a quarter chroma texel.
#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D plane0; // Y (NV12) or RGBA
layout(binding = 1) uniform sampler2D plane1; // interleaved CbCr (NV12)

layout(push_constant) uniform Push {
    vec4 rowS;    // half_s = dot(rowS.xyz, vec3(x, y, 1)); .w = clip: black where |x - clipC.x| > it
    vec4 rowT;    // half_t = dot(rowT.xyz, vec3(x, y, 1)); .w = clip: black where |y - clipC.y| > it
    vec4 rect;    // .xy = the eye's offset in its images, .zw = its scale
    ivec4 flags;  // .x = 0 NV12 / 1 RGBA / 2 RAW NV12 (rectified here) / 3 clip NV12 (BT.709 limited)
                  //      / 4 RAW hardware buffer (rectified here, then rowU/rowV), .y = 1 when the target is _SRGB,
                  // .z = how much darker the picture is drawn, 0 (as it is) .. 1024 (black): a camera switch's held frame and the fade back in,
                  // .w = the eye (flags.x == 4)
    vec4 clipC;   // .xy = the clip's centre in tile UV (0.5, 0.5 unless the picture has an area of the canvas)
    vec4 rowU;    // flags.x == 4: buffer u = dot(rowU.xyz, vec3(x, y, 1)) of the published eye's (x, y)
    vec4 rowV;    //               buffer v = dot(rowV.xyz, ...); pc.rect = the clamp box (lo.xy, hi.zw)
} pc;

struct Eye {
    vec4 k, model, d0, d1, rt0, rt1, rt2;
};
layout(std140, binding = 2) uniform Rect {
    vec4 rect; // f, cx, cy, eye width
    vec4 size; // eye height, 1/(2W), 1/H, 0
    Eye eye[2];
} u;

#include "rectify_map.glsl"

vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

void main() {
    vec3 p = vec3(vUV, 1.0);
    vec2 h = vec2(dot(pc.rowS.xyz, p), dot(pc.rowT.xyz, p));
    if (any(lessThan(h, vec2(0.0))) || any(greaterThan(h, vec2(1.0))) ||
        any(greaterThan(abs(vUV - pc.clipC.xy), vec2(pc.rowS.w, pc.rowT.w)))) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    if (pc.flags.x == 2 || pc.flags.x == 4) {
        // h is a position in the RECTIFIED eye: its pixel centre, then the raw one.
        int e = pc.flags.x == 4 ? pc.flags.w : (pc.rect.x > 0.25 ? 1 : 0);
        Eye E = u.eye[e];
        vec3 r = dxr_rect_to_raw(u.rect, E.k, E.model, E.d0, E.d1, E.rt0, E.rt1, E.rt2,
                                 h.x * u.rect.w - 0.5, h.y * u.size.x - 0.5);
        if (r.z < 0.5) {
            outColor = vec4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        h = vec2((r.x + 0.5) / u.rect.w, (r.y + 0.5) / u.size.x);
    }
    vec3 rgb;
    if (pc.flags.x == 4) {
        // The published eye's point in its own buffer, kept inside the eye's crop.
        vec3 q = vec3(h, 1.0);
        vec2 bu = clamp(vec2(dot(pc.rowU.xyz, q), dot(pc.rowV.xyz, q)), pc.rect.xy, pc.rect.zw);
        rgb = texture(plane0, bu).rgb;
    } else {
        vec2 uv = pc.rect.xy + h * pc.rect.zw;
        // Each eye only ever samples its own rectangle: clamp half a texel inside
        // it, per plane (the CbCr plane has half the texels), so the bilinear
        // filter never reaches across the seam into the other eye.
        vec2 lo = pc.rect.xy, hi = pc.rect.xy + pc.rect.zw;
        vec2 t0 = 0.5 / vec2(textureSize(plane0, 0));
        vec2 uv0 = clamp(uv, lo + t0, hi - t0);
        if (pc.flags.x != 1) {
            vec2 t1 = 0.5 / vec2(textureSize(plane1, 0));
            vec2 uv1 = clamp(uv, lo + t1, hi - t1);
            float y = texture(plane0, uv0).r;
            vec2 cbcr = texture(plane1, uv1).rg - vec2(128.0 / 255.0);
            if (pc.flags.x == 3) {
                // A decoded clip (Review): BT.709, limited range (FORMAT.md §3.1).
                y = (y - 16.0 / 255.0) * (255.0 / 219.0);
                cbcr *= 255.0 / 224.0;
                rgb = vec3(y + 1.5748 * cbcr.y,
                           y - 0.187324 * cbcr.x - 0.468124 * cbcr.y,
                           y + 1.8556 * cbcr.x);
            } else {
                rgb = vec3(y + 1.402 * cbcr.y,
                           y - 0.344136 * cbcr.x - 0.714136 * cbcr.y,
                           y + 1.772 * cbcr.x);
            }
        } else {
            rgb = texture(plane0, uv0).rgb;
        }
    }
    rgb = clamp(rgb, 0.0, 1.0) * (1.0 - float(pc.flags.z) / 1024.0); // display-referred, as a veil over it would be
    if (pc.flags.y != 0) {
        rgb = srgbToLinear(rgb); // the _SRGB attachment encodes on store
    }
    outColor = vec4(rgb, 1.0);
}
