// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Side-by-side NV12 from a camera of any kind -> the CpuStereoFrame the
 *         shared preview, convergence and photo code take (left | right, BT.601
 *         full range). Pure; tests/test_sbs_frame.cpp.
 */

#pragma once

#include "camera_feed.h"

#include <cstdint>
#include <string>

namespace dxrcam {

//! How the two eyes lie in the camera's frame (the picker's values).
enum class EyeLayout : int
{
	Auto = 0,
	Half = 1, //!< each eye squeezed to half its width
	Full = 2,
};

//! The layout in force (never Auto). Auto goes by the frame's shape: a frame
//! shaped like ONE picture (16:9, 16:10, 4:3) holds two squeezed ones, one at
//! least 2.4 times as wide as high holds two whole ones.
EyeLayout
resolve_layout(EyeLayout wanted, uint32_t frame_w, uint32_t frame_h);

struct Nv12View
{
	const uint8_t *y = nullptr, *uv = nullptr;
	size_t y_pitch = 0, uv_pitch = 0;
	uint32_t w = 0, h = 0; //!< the whole side-by-side frame
	bool full_range = true;
	bool bt709 = false;
};

/*!
 * Copy @p in into @p out: the eyes exchanged when @p swap_eyes, the levels and
 * the matrix turned into BT.601 full range when they are another, the size, the
 * pitches and pixel_aspect set (the identity, time and the rest are the
 * caller's). The width is cut to a multiple of 4 and the height to an even
 * number, so each eye has whole chroma samples. false: nothing usable.
 */
bool
fill_sbs_frame(const Nv12View &in, EyeLayout layout, bool swap_eyes, CpuStereoFrame *out);

} // namespace dxrcam
