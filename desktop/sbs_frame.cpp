// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Side-by-side frames, see sbs_frame.h.
 */

#include "sbs_frame.h"

#include "nv12_rows.h"

#include <cmath>
#include <cstring>

namespace dxrcam {

namespace {

//! To BT.601 full range. The 709 -> 601 part moves luma by the chroma (the two
//! matrices weigh the primaries differently).
Nv12Matrix
matrix_to_bt601(bool full, bool bt709)
{
	const float ky = full ? 1.0f : 255.0f / 219.0f, kc = full ? 1.0f : 255.0f / 224.0f;
	const auto fx = [](float v) { return (int32_t)std::lround(v * 65536.0f); };
	Nv12Matrix m;
	m.yy = fx(ky);
	m.yu = bt709 ? fx(0.101579f * kc) : 0;
	m.yv = bt709 ? fx(0.196076f * kc) : 0;
	m.uu = bt709 ? fx(0.989854f * kc) : fx(kc);
	m.uv = bt709 ? fx(-0.110653f * kc) : 0;
	m.vu = bt709 ? fx(-0.072453f * kc) : 0;
	m.vv = bt709 ? fx(0.983398f * kc) : fx(kc);
	m.luma0 = 32768 - (full ? 0 : 16) * m.yy;
	m.chroma0 = 128 * 65536 + 32768;
	return m;
}

} // namespace

EyeLayout
resolve_layout(EyeLayout wanted, uint32_t frame_w, uint32_t frame_h)
{
	if (wanted != EyeLayout::Auto) {
		return wanted;
	}
	return (float)frame_w >= 2.4f * (float)frame_h ? EyeLayout::Full : EyeLayout::Half;
}

bool
fill_sbs_frame(const Nv12View &in, EyeLayout layout, bool swap_eyes, CpuStereoFrame *out)
{
	const uint32_t w = in.w & ~3u, h = in.h & ~1u;
	if (in.y == nullptr || in.uv == nullptr || w == 0 || h == 0 || in.y_pitch < in.w || in.uv_pitch < w) {
		return false;
	}
	out->width = w;
	out->height = h;
	out->y_pitch = out->uv_pitch = w;
	out->uv_offset = (size_t)w * h;
	out->data.resize_uninit((size_t)w * h * 3 / 2);
	out->pixel_aspect = resolve_layout(layout, w, h) == EyeLayout::Half ? 2.0f : 1.0f;
	const uint32_t half = w / 2;
	uint8_t *y = out->data.data(), *uv = y + out->uv_offset;
	const bool convert = !in.full_range || in.bt709;
	const Nv12Matrix m = matrix_to_bt601(in.full_range, in.bt709);
	// Each row in one or two parts: whole, or the right eye to the left and the left one to the right.
	struct Part
	{
		uint32_t from, to, bytes;
	};
	const Part parts[2] = {{swap_eyes ? half : 0, 0, swap_eyes ? half : w}, {0, half, half}};
	const uint32_t n = swap_eyes ? 2 : 1;
	for (uint32_t r = 0; r < h / 2; r++) {
		const uint8_t *const y0 = in.y + (size_t)(2 * r) * in.y_pitch, *const c = in.uv + (size_t)r * in.uv_pitch;
		uint8_t *const o0 = y + (size_t)(2 * r) * w, *const oc = uv + (size_t)r * w;
		for (uint32_t p = 0; p < n; p++) {
			const Part &a = parts[p];
			const uint8_t *const from[2] = {y0 + a.from, y0 + in.y_pitch + a.from};
			uint8_t *const to[2] = {o0 + a.to, o0 + w + a.to};
			if (convert) {
				convert_row_pair(m, from, c + a.from, to, oc + a.to, a.bytes);
			} else {
				std::memcpy(to[0], from[0], a.bytes);
				std::memcpy(to[1], from[1], a.bytes);
				std::memcpy(oc + a.to, c + a.from, a.bytes);
			}
		}
	}
	return true;
}

} // namespace dxrcam
