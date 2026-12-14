// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's frame as a video frame. A half side-by-side camera gives
 *         each eye half its width (1920x2160 samples of a 16:9 picture) and a
 *         file holds square pixels only: a video halves the HEIGHT, 1920x1080
 *         per eye, with a filter. (A photo widens instead, src/pixel_aspect.h:
 *         four times the pixels, which a video cannot afford.)
 */

#pragma once

#include "camera_feed.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxrcam {

//! One eye's size in the clip. false: not a frame that can be recorded.
bool
clip_eye_size(const CpuStereoFrame &f, uint32_t *eye_w, uint32_t *eye_h);

struct Nv12Planes
{
	const uint8_t *y = nullptr, *uv = nullptr;
	size_t y_pitch = 0, uv_pitch = 0;
};

/*!
 * @p f in the size clip_eye_size() gives, for a still picture of it: the recorder
 * does the same itself (VideoFrame::half_sbs_rows), in one pass with the rest.
 * Square pixels already: its own planes, nothing copied. Else @p buffer holds the
 * reduced picture: two rows become one with an 8-tap low-pass (nv12_rows.h), luma
 * and chroma alike, which keeps fine patterns from turning into false ones.
 * Disparities are fractions of the width: unchanged.
 */
bool
clip_planes(const CpuStereoFrame &f, std::vector<uint8_t> *buffer, Nv12Planes *out);

} // namespace dxrcam
