// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's frame as a video frame, see clip_frame.h.
 */

#include "clip_frame.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

namespace {

//! @p rows_out rows from twice as many (@p rows_in of them exist).
void
halve_rows(const uint8_t *in, size_t pitch, uint32_t rows_in, uint32_t rows_out, uint32_t bytes, uint8_t *out)
{
	for (uint32_t o = 0; o < rows_out; o++) {
		// The output row lies between rows 2o and 2o + 1: Catmull-Rom at 1/4, 3/4, 5/4 and 7/4 of an output row.
		const uint8_t *r[8];
		for (int k = 0; k < 8; k++) {
			const int64_t i = (int64_t)o * 2 - 3 + k;
			r[k] = in + (size_t)std::min<int64_t>(std::max<int64_t>(i, 0), (int64_t)rows_in - 1) * pitch;
		}
		uint8_t *d = out + (size_t)o * bytes;
		for (uint32_t x = 0; x < bytes; x++) {
			const int v = 111 * (r[3][x] + r[4][x]) + 29 * (r[2][x] + r[5][x]) - 9 * (r[1][x] + r[6][x]) -
			              3 * (r[0][x] + r[7][x]);
			d[x] = (uint8_t)std::min(255, std::max(0, (v + 128) >> 8));
		}
	}
}

} // namespace

bool
clip_eye_size(const CpuStereoFrame &f, uint32_t *w, uint32_t *h)
{
	const bool half = std::fabs(f.pixel_aspect - 2.0f) < 1e-3f;
	if ((!half && std::fabs(f.pixel_aspect - 1.0f) > 1e-3f) || f.width < 4 || f.width % 4 != 0 || f.data.size() == 0) {
		return false;
	}
	*w = f.width / 2;
	*h = (half ? f.height / 2 : f.height) & ~1u;
	return *h >= 2;
}

bool
clip_planes(const CpuStereoFrame &f, std::vector<uint8_t> *buf, Nv12Planes *out)
{
	uint32_t ew, h;
	if (!clip_eye_size(f, &ew, &h)) {
		return false;
	}
	const uint8_t *y = f.data.data(), *uv = f.data.data() + f.uv_offset;
	if (f.pixel_aspect < 1.5f) {
		*out = {y, uv, f.y_pitch, f.uv_pitch};
		return true;
	}
	const uint32_t w = f.width;
	buf->resize((size_t)w * h * 3 / 2);
	halve_rows(y, f.y_pitch, f.height, h, w, buf->data());
	halve_rows(uv, f.uv_pitch, (f.height + 1) / 2, h / 2, w, buf->data() + (size_t)w * h);
	*out = {buf->data(), buf->data() + (size_t)w * h, w, w};
	return true;
}

} // namespace dxrcam
