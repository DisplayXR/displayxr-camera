// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The measurement luma of a RAW pair delivered as hardware buffers
// (XR_DXR_stereo_camera spec v9 §5.10), where the CPU has no pixels to read:
//
//  rows [0, luma.y): the convergence pair, 2 * luma.x wide, left eye first. Pixel
//    (i, j) of eye e samples the full-resolution RECTIFIED pixel centre
//    ((i + 0.5) * sx - 0.5, (j + 0.5) * sy - 0.5) through the same map as the
//    preview (rectify_map.glsl); a point outside the raw eye is 0. This is the
//    CPU path's LumaRemap (src/stereo_rectify.cpp build_luma_remap), on the GPU.
//  rows [luma.y, ...): the focus windows, RAW eye pixels (not rectified), eye 0
//    at x [0, patch0.z), eye 1 right after it: (x0 + i, y0 + j) of the eye.
//
// luma.z == 1: the KEEP copy instead (gpu_pair_source.h): eye 0 RECTIFIED, as
//   R'G'B' as the sampler returns them, every pixel (i, j) the rectified pixel
//   centre ((i + 0.5) * sx - 0.5, (j + 0.5) * sy - 0.5), 0 outside the raw eye:
//   the frame on screen kept in the app's own texture while its stream closes.
//
// The value is Y' recovered from the Y'CbCr sampler's R'G'B' with the
// conversion's own weights: full range whatever the buffer's range.
#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D eye0;
layout(binding = 1) uniform sampler2D eye1;

struct Eye {
    vec4 k, model, d0, d1, rt0, rt1, rt2;
};
layout(std140, binding = 2) uniform Rect {
    vec4 rect; // f, cx, cy, eye width
    vec4 size; // eye height, 1/(2W), 1/H, 0
    Eye eye[2];
} u;

layout(std140, binding = 3) uniform Params {
    vec4 mapU[2];   // buffer u = dot(mapU[e].xyz, vec3(x, y, 1)) of the published eye's normalised (x, y)
    vec4 mapV[2];
    vec4 box[2];    // clamp box: lo.xy, hi.zw
    vec4 weights;   // Kr, Kg, Kb
    vec4 scale;     // sx, sy (rectified pixels per luma pixel), raw eye width, raw eye height
    ivec4 luma;     // luma eye width, luma height, mode (0 luma, 1 keep copy), 0
    ivec4 patch0;   // eye 0's focus window: x0, y0, width, height (0 = none)
    ivec4 patch1;
} p;

#include "rectify_map.glsl"

float lumaAt(int e, vec2 n) {
    vec3 q = vec3(n, 1.0);
    vec2 bu = clamp(vec2(dot(p.mapU[e].xyz, q), dot(p.mapV[e].xyz, q)), p.box[e].xy, p.box[e].zw);
    vec3 c = e == 0 ? texture(eye0, bu).rgb : texture(eye1, bu).rgb;
    return clamp(dot(c, p.weights.xyz), 0.0, 1.0);
}

vec3 colourAt(int e, vec2 n) {
    vec3 q = vec3(n, 1.0);
    vec2 bu = clamp(vec2(dot(p.mapU[e].xyz, q), dot(p.mapV[e].xyz, q)), p.box[e].xy, p.box[e].zw);
    return e == 0 ? texture(eye0, bu).rgb : texture(eye1, bu).rgb;
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    float W = p.scale.z, H = p.scale.w;
    if (p.luma.z == 1) {
        float ru = (float(px.x) + 0.5) * p.scale.x - 0.5;
        float rv = (float(px.y) + 0.5) * p.scale.y - 0.5;
        Eye E = u.eye[0];
        vec3 r = dxr_rect_to_raw(u.rect, E.k, E.model, E.d0, E.d1, E.rt0, E.rt1, E.rt2, ru, rv);
        vec3 c = vec3(0.0);
        if (r.z > 0.5 && r.x >= 0.0 && r.y >= 0.0 && r.x <= W - 1.0 && r.y <= H - 1.0) {
            c = clamp(colourAt(0, vec2((r.x + 0.5) / W, (r.y + 0.5) / H)), 0.0, 1.0);
        }
        outColor = vec4(c, 1.0);
        return;
    }
    float y = 0.0;
    if (px.y < p.luma.y) {
        int e = px.x >= p.luma.x ? 1 : 0;
        int i = px.x - e * p.luma.x;
        float ru = (float(i) + 0.5) * p.scale.x - 0.5;
        float rv = (float(px.y) + 0.5) * p.scale.y - 0.5;
        Eye E = u.eye[e];
        vec3 r = dxr_rect_to_raw(u.rect, E.k, E.model, E.d0, E.d1, E.rt0, E.rt1, E.rt2, ru, rv);
        if (r.z > 0.5 && r.x >= 0.0 && r.y >= 0.0 && r.x <= W - 1.0 && r.y <= H - 1.0) {
            y = lumaAt(e, vec2((r.x + 0.5) / W, (r.y + 0.5) / H));
        }
    } else {
        int j = px.y - p.luma.y;
        int e = -1, i = 0;
        ivec4 w = ivec4(0);
        if (px.x < p.patch0.z) {
            e = 0;
            i = px.x;
            w = p.patch0;
        } else if (px.x - p.patch0.z < p.patch1.z) {
            e = 1;
            i = px.x - p.patch0.z;
            w = p.patch1;
        }
        if (e >= 0 && j < w.w) {
            y = lumaAt(e, vec2((float(w.x + i) + 0.5) / W, (float(w.y + j) + 0.5) / H));
        }
    }
    outColor = vec4(y, 0.0, 0.0, 1.0);
}
