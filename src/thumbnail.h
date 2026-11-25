// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The last-capture thumbnail: the stored LEFT eye, small, computed on
 *         the CPU from the frame the capture used (NV12, side by side) through
 *         the same rectification (rect_to_raw), upright. Also a box
 *         downscale of an RGBA eye. Pure; host-tested.
 */

#pragma once

#include "capture_geometry.h"
#include "stereo_rectify.h"

#include <cstdint>
#include <vector>

namespace dxrcam {

struct Nv12Image
{
	const uint8_t *y = nullptr;  //!< side-by-side luma, 2 * eye_w wide
	const uint8_t *uv = nullptr; //!< interleaved CbCr, eye_w x eye_h / 2 per eye
	uint32_t y_pitch = 0, uv_pitch = 0;
	uint32_t eye_w = 0, eye_h = 0;
};

/*!
 * @param rect the rectification of these pixels (null: already rectified)
 * @param turn180 the stored pair is the frame turned upright by a half turn
 *        (stored left = the right lens, turned)
 * @param out_w thumbnail width; its height keeps the eye's aspect
 * Writes RGBA8 (sRGB-encoded, BT.601 full range like the shaders), 2 x 2
 * samples per pixel.
 */
bool
make_thumbnail(const Nv12Image &img,
               const Rectification *rect,
               bool turn180,
               uint32_t out_w,
               std::vector<uint8_t> *rgba,
               uint32_t *out_h);

/*!
 * The capture pass (shaders/capture.frag) on the CPU, for a still whose GPU
 * work cannot run (the app left the foreground, a GPU allocation failed):
 * both stored eyes side by side into @p out (RGBA8, 2 * win.out_w x
 * win.out_h, @p stride bytes per row), each stored pixel through
 * stored_eye_map -> rect_to_raw -> bilinear Y and CbCr -> BT.601 full range.
 * Slower than the GPU (seconds for a full-resolution pair) but the same map.
 * @p threads > 1 splits the rows.
 */
bool
rectify_to_rgba(const Nv12Image &img,
                const Rectification &rect,
                const StoredWindow &win,
                bool turn180,
                uint8_t *out,
                uint32_t stride,
                uint32_t threads);

//! Box-filter downscale of RGBA8 (@p w x @p h, @p pitch bytes) to @p out_w wide.
void
downscale_rgba(const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch, uint32_t out_w,
               std::vector<uint8_t> *out, uint32_t *out_h);

} // namespace dxrcam
