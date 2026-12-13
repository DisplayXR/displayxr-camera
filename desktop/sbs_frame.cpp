// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Side-by-side frames, see sbs_frame.h.
 */

#include "sbs_frame.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dxrcam {

namespace {

inline uint8_t
clamp8(int v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/*!
 * One pair of luma rows and the chroma row between them, converted to BT.601
 * full range in 16.16 fixed point. The 709 -> 601 part moves luma by the
 * chroma (the two matrices weigh the primaries differently).
 */
void
convert_rows(uint8_t *y0, uint8_t *y1, uint8_t *uv, uint32_t w, bool full, bool bt709)
{
	const float ky = full ? 1.0f : 255.0f / 219.0f, kc = full ? 1.0f : 255.0f / 224.0f;
	const int off = full ? 0 : 16;
	const auto fx = [](float v) { return (int)std::lround(v * 65536.0f); };
	const int yy = fx(ky);
	const int ycb = bt709 ? fx(0.101579f * kc) : 0, ycr = bt709 ? fx(0.196076f * kc) : 0;
	const int bb = bt709 ? fx(0.989854f * kc) : fx(kc), br = bt709 ? fx(-0.110653f * kc) : 0;
	const int rb = bt709 ? fx(-0.072453f * kc) : 0, rr = bt709 ? fx(0.983398f * kc) : fx(kc);
	for (uint32_t x = 0; x < w; x += 2) {
		const int cb = uv[x] - 128, cr = uv[x + 1] - 128;
		const int add = ycb * cb + ycr * cr + 32768;
		y0[x] = clamp8(((y0[x] - off) * yy + add) >> 16);
		y0[x + 1] = clamp8(((y0[x + 1] - off) * yy + add) >> 16);
		y1[x] = clamp8(((y1[x] - off) * yy + add) >> 16);
		y1[x + 1] = clamp8(((y1[x + 1] - off) * yy + add) >> 16);
		uv[x] = clamp8(128 + ((bb * cb + br * cr + 32768) >> 16));
		uv[x + 1] = clamp8(128 + ((rb * cb + rr * cr + 32768) >> 16));
	}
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
	const auto copy_row = [&](uint8_t *dst, const uint8_t *src) {
		if (swap_eyes) {
			std::memcpy(dst, src + half, half);
			std::memcpy(dst + half, src, half);
		} else {
			std::memcpy(dst, src, w);
		}
	};
	uint8_t *y = out->data.data(), *uv = y + out->uv_offset;
	const bool convert = !in.full_range || in.bt709;
	for (uint32_t r = 0; r < h / 2; r++) {
		uint8_t *y0 = y + (size_t)(2 * r) * w, *y1 = y0 + w, *c = uv + (size_t)r * w;
		copy_row(y0, in.y + (size_t)(2 * r) * in.y_pitch);
		copy_row(y1, in.y + (size_t)(2 * r + 1) * in.y_pitch);
		copy_row(c, in.uv + (size_t)r * in.uv_pitch);
		if (convert) {
			convert_rows(y0, y1, c, w, in.full_range, in.bt709);
		}
	}
	return true;
}

} // namespace dxrcam
