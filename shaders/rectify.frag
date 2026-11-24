// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The app's stereo rectification: ONE pass over the whole side-by-side output
// (2W x H), both eyes. Per output pixel, the inverse mapping of
// src/stereo_rectify.h: rectified pixel -> normalised ray -> the raw lens'
// frame (R^T) -> its distortion model -> raw pixel, then a bilinear sample of
// the RAW NV12 pair (BT.601 full range, XR_DXR_stereo_camera §5.3), clamped
// inside the eye's own half. Pixel centres at integer coordinates.
// src/stereo_rectify.cpp shader_reference_map() is this, line by line, in C++
// (host-tested against the double-precision map).
#version 450
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D planeY;  // R8, 2W x H
layout(binding = 1) uniform sampler2D planeUV; // R8G8, W x H/2

struct Eye {
    vec4 k;     // raw fx, fy, cx, cy
    vec4 model; // .x: 0 none, 1 radtan5, 2 radtan8, 3 kb4
    vec4 d0;    // k1 k2 p1 p2 (KB4: k1 k2 k3 k4)
    vec4 d1;    // k3 k4 k5 k6
    vec4 rt0, rt1, rt2; // raw_from_rect rows
};
layout(std140, binding = 2) uniform Rect {
    vec4 rect; // f, cx, cy, W
    vec4 size; // H, 1/(2W), 1/H, 0
    Eye eye[2];
} u;

void main() {
    float W = u.rect.w;
    vec2 p = gl_FragCoord.xy - vec2(0.5); // integer pixel centres
    int e = p.x >= W ? 1 : 0;
    float ru = p.x - float(e) * W;
    float rv = p.y;
    Eye E = u.eye[e];

    vec3 ray = vec3((ru - u.rect.y) / u.rect.x, (rv - u.rect.z) / u.rect.x, 1.0);
    vec3 q = vec3(dot(E.rt0.xyz, ray), dot(E.rt1.xyz, ray), dot(E.rt2.xyz, ray));
    if (q.z <= 1e-6) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    float x = q.x / q.z, y = q.y / q.z;
    int model = int(E.model.x + 0.5);
    float xd = x, yd = y;
    if (model == 1 || model == 2) {
        float r2 = x * x + y * y, r4 = r2 * r2, r6 = r4 * r2;
        float radial = 1.0 + E.d0.x * r2 + E.d0.y * r4 + E.d1.x * r6;
        if (model == 2) {
            radial /= 1.0 + E.d1.y * r2 + E.d1.z * r4 + E.d1.w * r6;
        }
        xd = x * radial + 2.0 * E.d0.z * x * y + E.d0.w * (r2 + 2.0 * x * x);
        yd = y * radial + E.d0.z * (r2 + 2.0 * y * y) + 2.0 * E.d0.w * x * y;
    } else if (model == 3) {
        float r = sqrt(x * x + y * y);
        if (r > 1e-8) {
            float th = atan(r), t2 = th * th, t4 = t2 * t2;
            float thd = th * (1.0 + E.d0.x * t2 + E.d0.y * t4 + E.d0.z * t4 * t2 + E.d0.w * t4 * t4);
            xd = x * thd / r;
            yd = y * thd / r;
        }
    }
    float rx = E.k.x * xd + E.k.z;
    float ry = E.k.y * yd + E.k.w;

    // Into the side-by-side textures; each eye only samples its own half.
    vec2 uv = vec2((float(e) * W + rx + 0.5) * u.size.y, (ry + 0.5) * u.size.z);
    vec2 lo = vec2(0.5 * float(e), 0.0), hi = lo + vec2(0.5, 1.0);
    vec2 t0 = 0.5 / vec2(textureSize(planeY, 0));
    vec2 t1 = 0.5 / vec2(textureSize(planeUV, 0));
    float Y = texture(planeY, clamp(uv, lo + t0, hi - t0)).r;
    vec2 cbcr = texture(planeUV, clamp(uv, lo + t1, hi - t1)).rg - vec2(0.5);
    vec3 rgb = vec3(Y + 1.402 * cbcr.y,
                    Y - 0.344136 * cbcr.x - 0.714136 * cbcr.y,
                    Y + 1.772 * cbcr.x);
    outColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
