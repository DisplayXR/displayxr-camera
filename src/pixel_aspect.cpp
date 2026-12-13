// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Square pixels for a half side-by-side camera, see pixel_aspect.h.
 */

#include "pixel_aspect.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

namespace {

//! One eye's row, twice as wide. @p n = samples in, @p step = bytes between
//! samples of one channel (1 for Y, 2 for CbCr).
void
stretch_row(const uint8_t *in, uint32_t n, uint32_t step, uint8_t *out)
{
	// Output sample 2i sits at i - 1/4 and 2i + 1 at i + 1/4: the Catmull-Rom
	// weights at t = 3/4 and t = 1/4, x 128.
	auto at = [&](int64_t i) { return (int)in[(size_t)std::min<int64_t>(std::max<int64_t>(i, 0), (int64_t)n - 1) * step]; };
	auto put = [&](size_t o, int v) { out[o * step] = (uint8_t)std::min(255, std::max(0, (v + 64) >> 7)); };
	for (uint32_t i = 0; i < n; i++) {
		int a, b, c, d, e;
		if (i >= 2 && i + 2 < n) {
			const uint8_t *p = in + (size_t)i * step;
			a = p[-2 * (int)step], b = p[-(int)step], c = p[0], d = p[step], e = p[2 * step];
		} else {
			a = at((int64_t)i - 2), b = at((int64_t)i - 1), c = at(i), d = at((int64_t)i + 1), e = at((int64_t)i + 2);
		}
		put((size_t)i * 2, -3 * a + 29 * b + 111 * c - 9 * d);
		put((size_t)i * 2 + 1, -9 * b + 111 * c + 29 * d - 3 * e);
	}
}

} // namespace

std::shared_ptr<CpuStereoFrame>
square_pixels(const CpuStereoFrame &f)
{
	if (std::fabs(f.pixel_aspect - 2.0f) > 1e-3f || f.gpu || f.data.size() == 0 || f.width < 4 || f.height < 2 ||
	    f.width % 4 != 0) {
		return nullptr;
	}
	auto o = std::make_shared<CpuStereoFrame>();
	const uint32_t eye = f.width / 2, rows_uv = (f.height + 1) / 2;
	o->width = f.width * 2;
	o->height = f.height;
	o->y_pitch = o->uv_pitch = o->width;
	o->uv_offset = (size_t)o->y_pitch * o->height;
	o->data.resize_uninit(o->uv_offset + (size_t)o->uv_pitch * rows_uv);
	for (uint32_t y = 0; y < f.height; y++) {
		const uint8_t *in = f.data.data() + (size_t)y * f.y_pitch;
		uint8_t *out = o->data.data() + (size_t)y * o->y_pitch;
		stretch_row(in, eye, 1, out);
		stretch_row(in + eye, eye, 1, out + (size_t)eye * 2);
	}
	for (uint32_t y = 0; y < rows_uv; y++) {
		const uint8_t *in = f.data.data() + f.uv_offset + (size_t)y * f.uv_pitch;
		uint8_t *out = o->data.data() + o->uv_offset + (size_t)y * o->uv_pitch;
		for (uint32_t e = 0; e < 2; e++) { // eye/2 CbCr pairs per eye = eye bytes
			for (uint32_t ch = 0; ch < 2; ch++) {
				stretch_row(in + (size_t)e * eye + ch, eye / 2, 2, out + (size_t)e * eye * 2 + ch);
			}
		}
	}
	o->pixel_aspect = 1.0f;
	o->rectified = f.rectified;
	o->calib_generation = f.calib_generation;
	o->stream_generation = f.stream_generation;
	o->id = f.id;
	o->calib = f.calib;
	o->time = f.time;
	o->result = f.result;
	o->external = f.external;
	return o;
}

} // namespace dxrcam
