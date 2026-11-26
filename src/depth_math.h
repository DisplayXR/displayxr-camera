// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Metric depth from the rectified pair: disparity <-> distance <->
 *         dioptres, the depth guide's "step back" distance, the rectified
 *         calibration in docs/FORMAT.md's units, the exposure readout, and the
 *         sharpness metric the focus refinement uses. Pure; host-tested.
 *
 * Disparity is the file sign (docs/FORMAT.md §0): d = x_left - x_right as a
 * fraction of one eye's width, >= 0 on a parallel rig, 0 at infinity. On a
 * rectified pair Z = f B / (d W) (f in pixels, W the eye width in pixels).
 */

#pragma once

#include "camera_types.h"

#include <cstdint>
#include <string>

namespace dxrcam {

//! 1 / Z (dioptres, 1/m) of a disparity; 0 for d <= 0 (infinity) or no calibration.
float
dioptres_from_disparity(float d, const RectifiedCalibration &c);

//! The disparity of a distance given in dioptres (0 = infinity).
float
disparity_from_dioptres(float dioptres, const RectifiedCalibration &c);

//! Metres; INFINITY for <= 0 dioptres.
float
metres_from_dioptres(float dioptres);

//! Dioptres; 0 for an infinite or non-positive distance.
float
dioptres_from_metres(float m);

/*!
 * The depth guide's "Step back to about X m": the distance from the camera at
 * which the scene's nearest content stops being too near. The screen plane
 * can go at most to the far end plus the behind bound (finite behind), and
 * not past @p cap (eye widths, <= 0 = none), nor stay nearer than @p c (where
 * it is now); the nearest content is comfortable at that plane plus @p front,
 * i.e. at Z = f B / (d_ok W). When that plane would already fit the nearest
 * content (the convergence is still on its way), the current plane is used:
 * d_ok = c + front. @p max_near_d (> 0) caps d_ok: the convergence can only
 * follow content its rule measures (kRuleSearchFrac), so nearer than that
 * nothing fits however the plane is set. 0 when unknown.
 */
float
step_back_distance_m(float near_d,
                     float far_d,
                     float c,
                     float front,
                     float behind,
                     float cap,
                     const RectifiedCalibration &k,
                     float max_near_d = 0.0f);

//! The rectified calibration as docs/FORMAT.md §1.3 writes it.
struct FormatCalibration
{
	float focal_frac = 0;   //!< dxr:FocalFrac   = fx / eye width
	float focal_y_frac = 0; //!< dxr:FocalYFrac  = fy / eye width
	float cx_frac = 0;      //!< dxr:CxFrac      = (cx + 0.5) / eye width   (from the left EDGE: 0.5 = centre)
	float cy_frac = 0;      //!< dxr:CyFrac      = (cy + 0.5) / eye height
	float baseline_mm = 0;  //!< dxr:BaselineMm
};
FormatCalibration
format_calibration(const RectifiedCalibration &c);

/*!
 * Where a subject seen at (@p u, @p v) of the UPRIGHT left eye (view_math.h,
 * content UV) with disparity @p d lies in each SOURCE eye of the stream
 * (eye 0 = the left half), in that eye's pixels: through @p rect for RAW
 * frames (the raw lens pixel), or as is for frames already rectified (rect
 * null). Upright turns 0 and 180 only (a quarter turn has no stereo pair).
 */
struct SubjectPoints
{
	bool valid = false;
	float x[2] = {0, 0}, y[2] = {0, 0};
};
SubjectPoints
subject_points(float u, float v, uint32_t rotation_cw, float d, uint32_t eye_w, uint32_t eye_h, const Rectification *rect);

//! "1/30 s · ISO 725" (either half alone when the other is unknown; "" when neither).
std::string
format_exposure(int64_t exposure_ns, uint32_t iso);

/*!
 * Gradient energy of an 8-bit luma window: the mean of (dI/dx)^2 + (dI/dy)^2
 * over [x0, x0+w) x [y0, y0+h), clipped to the plane. Higher = sharper. It
 * scales with the square of exposure: @p mean_out (the window's mean luma)
 * lets the focus controller normalise it (normalized_sharpness).
 */
float
gradient_energy(const uint8_t *luma,
                uint32_t pitch,
                uint32_t plane_w,
                uint32_t plane_h,
                int x0,
                int y0,
                int w,
                int h,
                float *mean_out = nullptr);

} // namespace dxrcam
