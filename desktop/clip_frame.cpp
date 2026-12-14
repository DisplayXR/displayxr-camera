// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's frame as a video frame, see clip_frame.h.
 */

#include "clip_frame.h"

#include "nv12_rows.h"

#include <cmath>

namespace dxrcam {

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
	for (uint32_t r = 0; r < h; r++) {
		halved_row(y, f.y_pitch, f.height, r, w, buf->data() + (size_t)r * w);
	}
	for (uint32_t r = 0; r < h / 2; r++) {
		halved_row(uv, f.uv_pitch, (f.height + 1) / 2, r, w, buf->data() + (size_t)(h + r) * w);
	}
	*out = {buf->data(), buf->data() + (size_t)w * h, w, w};
	return true;
}

} // namespace dxrcam
