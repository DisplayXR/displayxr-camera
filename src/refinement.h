// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The service's online vertical refinement (XR_DXR_stereo_camera
 *         §5.9) as the app receives it, when it trusts it, and how a new
 *         estimate is eased in. Pure; host-tested. The maths of applying it is
 *         in stereo_rectify.h (VerticalCorrection).
 */

#pragma once

#include <cstdint>
#include <string>

namespace dxrcam {

//! XrStereoCameraVerticalRefinementDXR, as read with the RAW calibration.
struct RefinementReport
{
	bool present = false; //!< the runtime filled the struct (a runtime before 250a441cf leaves it untouched)
	bool valid = false;   //!< VALID_BIT
	//! PAUSED_BIT (spec v9 §5.9 point 5): the runtime cannot measure this camera now (its frames
	//! are in GPU-only buffers). Independent of valid.
	bool paused = false;
	//! Not what the runtime said now: the last VALID report this app read for the camera, used
	//! because the runtime's refinement is paused (choose_refinement).
	bool from_memory = false;
	float A = 0, B = 0;   //!< D(y) = A + B y, right minus left, normalised rectified units
	float rot[2][4] = {{0, 0, 0, 1}, {0, 0, 0, 1}}; //!< the service's rectifying rotations (x y z w)
	uint32_t measured_w = 0, measured_h = 0;
	float measured_f = 0;  //!< px: f * A is the offset in pixels there
	float residual_px = 0; //!< the latest window's signed median dy
	uint32_t matches = 0, windows = 0, updates = 0;
};

/*!
 * When the app applies it:
 *  - VALID (the service fitted at least one window);
 *  - enough evidence. The estimate is a median of row matches; with a
 *    per-match noise of ~1 px (block matching on 8-bit luma) its standard
 *    error is about 1.25 / sqrt(n) px: 0.18 px at the service's own minimum of
 *    50, 0.125 px at 100, both under the quarter pixel a viewer can see in a
 *    lenticular 3D picture. One window of >= min_matches (100) is enough; with
 *    fewer (a dark room gives the service 50-58), the app waits for a SECOND
 *    window whose residual (measured on frames already corrected) is within
 *    max_residual_px: two independent windows agreeing. On the tablet's rear
 *    pair in a dark room, 13 such windows put the offset at -0.63..-1.12 px
 *    (spread ~0.15 px) with residuals -0.08..+0.19 px;
 *  - |f A| within the service's own clamp (6 px at the measured f) plus a
 *    margin, |B| within its clamp (2 px per 100 px) plus a margin: anything
 *    beyond is not the service's estimator talking.
 */
struct RefinementPolicy
{
	uint32_t min_matches = 100;       //!< one window this rich is enough
	uint32_t min_matches_low = 50;    //!< the service's own fitting minimum ...
	uint32_t min_windows_low = 2;     //!< ... then only from the second window on
	float max_residual_px = 0.5f;     //!< ... whose residual confirms the first
	float max_offset_px = 8.0f; //!< at the measured focal length
	float max_slope = 0.03f;
};

bool
refinement_accepted(const RefinementReport &r, const RefinementPolicy &p, std::string *why);

/*!
 * Eases (A, B) from where the picture is to a new estimate over a few frames
 * so the rows do not jump: smoothstep over @p frames (10 = 1/3 s at 30 fps,
 * the cut ramp of the convergence filter's scale). Restarting mid-ramp starts
 * from the current value.
 */
class CorrectionRamp
{
public:
	void
	start(float from_a, float from_b, float to_a, float to_b, uint32_t frames = 10);
	//! The value for the next frame; false once the target has been reached
	//! (and the value is the target).
	bool
	step(float *a, float *b);
	bool
	active() const
	{
		return left_ > 0;
	}
	float
	target_a() const
	{
		return ta_;
	}
	float
	target_b() const
	{
		return tb_;
	}

private:
	float fa_ = 0, fb_ = 0, ta_ = 0, tb_ = 0, ca_ = 0, cb_ = 0;
	uint32_t n_ = 0, left_ = 0;
};

/*!
 * What the app uses when the runtime's refinement is paused (spec v9 §5.10.5:
 * GPU-only frames, nothing to measure from): the last VALID report it read for
 * the same camera, if any. A report that is VALID now is used as it is (and
 * remembered); one that is merely not valid (nothing fitted, refinement off)
 * is used as it is too: only PAUSED falls back to the memory. One per app run.
 */
class RefinementMemory
{
public:
	RefinementReport
	choose(uint64_t camera_id, const RefinementReport &now);
	void
	forget()
	{
		has_ = false;
	}

private:
	bool has_ = false;
	uint64_t camera_ = 0;
	RefinementReport last_;
};

//! One line for the log.
std::string
describe(const RefinementReport &r);

} // namespace dxrcam
