// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Square pixels for a HALF side-by-side camera.
 *
 * A half side-by-side camera squeezes each eye's picture to half its width, so
 * a stored pixel is twice as wide as it is tall (CpuStereoFrame::pixel_aspect
 * = 2). The preview only has to draw the eye twice as wide. A FILE cannot: the
 * format has no pixel aspect and every viewer assumes square pixels, so a
 * still of such a camera is stretched to twice its width. That keeps every row
 * the camera gave (1920x2160 becomes 3840x2160 per eye) instead of throwing
 * half of them away (1920x1080).
 *
 * Disparities are fractions of the eye's width everywhere in the app: the
 * stretch does not change one of them.
 */

#pragma once

#include "camera_feed.h"

#include <memory>

namespace dxrcam {

/*!
 * @p f with each eye twice as wide (pixel_aspect 2 -> 1), or null when the
 * frame is not a 2:1 one, or holds no pixels. Each row is interpolated with a
 * 4-tap cubic, each eye on its own: no pixel of one eye reaches the other's.
 */
std::shared_ptr<CpuStereoFrame>
square_pixels(const CpuStereoFrame &f);

} // namespace dxrcam
