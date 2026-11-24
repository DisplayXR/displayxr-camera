// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// THE rectification map, written ONCE: this file is compiled as GLSL (included
// by shaders/preview.frag and shaders/rectify.frag) AND as C++ (included by
// src/stereo_rectify.cpp through a tiny GLSL shim, as shader_reference_map(),
// which the host tests check against the double-precision map). Keep it to
// the common subset: float / vec3 / vec4, component access .x .y .z .w,
// scalar arithmetic, sqrt, atan, int(), if / return, literals with an f.
//
// Rectified pixel (ru, rv) of one eye (pixel centres at integers) -> the raw
// pixel it samples: normalised ray -> the raw lens' frame (raw_from_rect rows
// rt0..rt2) -> its distortion model -> pixel. .z = 1 valid, 0 behind the lens.
//   rect  = (f, cx, cy, eye width)      k  = raw (fx, fy, cx, cy)
//   model.x = 0 none, 1 radtan5, 2 radtan8, 3 kb4; model.y, model.z = the
//   vertical refinement (spec §5.9): output row y samples y * model.y + model.z
//   (1, 0 = none; src/stereo_rectify.h VerticalCorrection)
//   d0 = k1 k2 p1 p2 (KB4: k1 k2 k3 k4), d1 = k3 k4 k5 k6
vec3 dxr_rect_to_raw(vec4 rect, vec4 k, vec4 model, vec4 d0, vec4 d1, vec4 rt0, vec4 rt1, vec4 rt2,
                     float ru, float rv)
{
    float px = (ru - rect.y) / rect.x;
    float py = ((rv - rect.z) / rect.x) * model.y + model.z;
    float qx = rt0.x * px + rt0.y * py + rt0.z;
    float qy = rt1.x * px + rt1.y * py + rt1.z;
    float qz = rt2.x * px + rt2.y * py + rt2.z;
    if (!(qz > 1e-6f)) {
        return vec3(0.0f, 0.0f, 0.0f);
    }
    float x = qx / qz;
    float y = qy / qz;
    int m = int(model.x + 0.5f);
    float xd = x;
    float yd = y;
    if (m == 1 || m == 2) {
        float r2 = x * x + y * y;
        float r4 = r2 * r2;
        float r6 = r4 * r2;
        float radial = 1.0f + d0.x * r2 + d0.y * r4 + d1.x * r6;
        if (m == 2) {
            radial = radial / (1.0f + d1.y * r2 + d1.z * r4 + d1.w * r6);
        }
        xd = x * radial + 2.0f * d0.z * x * y + d0.w * (r2 + 2.0f * x * x);
        yd = y * radial + d0.z * (r2 + 2.0f * y * y) + 2.0f * d0.w * x * y;
    } else if (m == 3) {
        float r = sqrt(x * x + y * y);
        if (r > 1e-8f) {
            float th = atan(r);
            float t2 = th * th;
            float t4 = t2 * t2;
            float thd = th * (1.0f + d0.x * t2 + d0.y * t4 + d0.z * t4 * t2 + d0.w * t4 * t4);
            xd = x * thd / r;
            yd = y * thd / r;
        }
    }
    return vec3(k.x * xd + k.z, k.y * yd + k.w, 1.0f);
}
