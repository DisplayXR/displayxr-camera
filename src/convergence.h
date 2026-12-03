// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Automatic convergence for the viewfinder: the wrapper around the
 *         runtime's rule (third_party/dxr_autoconv, vendored verbatim).
 *
 * THE ONE SIGN CONVERSION. The vendored files measure disparity as
 * x_right - x_left (positive = behind the screen) and express convergence as a
 * "shift" added to every disparity. This app and docs/FORMAT.md use
 * d = x_left - x_right (parallel rig: d >= 0, larger = nearer) and a
 * convergence c = the d that goes on the screen plane. Here:
 *
 *     d_file = -d_runtime            (every disparity crossing this file)
 *     c      = shift                 (shift adds to runtime disparities:
 *                                     d_rt + shift = -(d_file - c))
 *
 * Everything this class returns is in file sign, as a fraction of the upright
 * eye's width. Nothing else in the app includes the vendored headers.
 *
 * Pipeline, per probe (~10 Hz, off the render thread):
 *   luma of both upright eyes -> 256x24 grids -> u_stereo_auto_estimate
 *   -> screen plane (auto) or the tracked tap block's own disparity (tap)
 *   -> u_stereo_auto_target_shift (comfort bounds + cap)
 *   -> u_lift_autoconv_filter_measure (median of 3, dead band, cut ramp).
 * Alongside, for the depth meter only: near_probe_estimate on the same grids
 * (a wider, one-sided near search; near_probe.h) -> NearEnvelope. It never
 * moves the screen plane.
 * Per rendered frame: value() = u_lift_autoconv_filter_step (critically damped
 * follower). The filter works on 0..1, so c is mapped linearly from
 * [kConvMin, kConvMax] and its tunables are restated in that unit.
 *
 * Thread-safe: probe() and value() may run on different threads.
 */

#pragma once

#include <cstdint>
#include <mutex>

#include "near_probe.h"
#include "util/u_lift_autoconv.h"
#include "util/u_stereo_auto.h"

namespace dxrcam {

//! Range of the convergence the filter can deliver (file sign, eye widths).
constexpr float kConvMin = -0.05f;
constexpr float kConvMax = 0.30f;

//! The rule's disparity search, fraction of the eye width (the runtime's
//! default): content nearer than this is invisible to the screen-plane rule
//! (the meter's own search reaches kNearSearchMax).
constexpr float kRuleSearchFrac = 0.2f;
/*!
 * How far behind infinity (file sign: below 0) the scene's far end may read,
 * in eye widths (about 3.6 px on a 720 px eye): calibration residue, no more.
 * A parallel rig cannot see content behind infinity, so a farther reading is
 * a false match. Applied to the meter's far end and to the far end the
 * convergence rule's target shift is computed from.
 */
constexpr float kFarBehindInfinityTol = 0.005f;

//! The far end (file sign) with the clamp above applied.
inline float
far_end_clamped(float far_d)
{
	return far_d < -kFarBehindInfinityTol ? -kFarBehindInfinityTol : far_d;
}

//! Reduce one eye of an 8-bit luma plane to the U_STEREO_AUTO grid by area
//! averaging (the same partition as u_stereo_auto_grid_from_luma).
//! @p rotate180 samples the eye turned by half a turn.
void
grid_from_y8(const uint8_t *y, uint32_t pitch, uint32_t eye_w, uint32_t eye_h, bool rotate180, float *out);

/*!
 * The two UPRIGHT eyes' grids (view_math.h) from the source pair's luma:
 * the left half is lens 0. After a half turn the upright left eye is the
 * source's RIGHT half turned (the lenses swap), the upright right eye the left
 * half turned. A quarter turn has no stereo: returns false, nothing written.
 */
bool
upright_grids(const uint8_t *left_half,
              const uint8_t *right_half,
              uint32_t pitch,
              uint32_t eye_w,
              uint32_t eye_h,
              uint32_t rotation_cw,
              float *left_grid,
              float *right_grid);

enum class ConvMode : uint32_t
{
	Auto = 0,
	Tap = 1,     //!< following a tapped block
	TapLost = 2, //!< the tapped block could not be found: holding
};

struct ConvStatus
{
	ConvMode mode = ConvMode::Auto;
	bool measured = false;     //!< the last probe produced a confident estimate
	float near_d = 0;          //!< p95 nearness of the scene (file sign: the LARGEST d)
	float screen_d = 0;        //!< where the rule puts the screen plane (auto) or the tap block's d
	float far_d = 0;           //!< the farthest content (file sign: the SMALLEST d)
	float target = 0;          //!< convergence the last probe asked for, after comfort + cap
	bool clamped = false;      //!< the comfort bounds or the cap moved the target
	uint32_t blocks = 0;       //!< confident blocks in the last estimate
	float tap_u = 0, tap_v = 0; //!< tracked block centre, upright left eye UV
	uint64_t probes = 0;
	uint32_t cuts = 0;
	float comfort_front = 0, comfort_behind = 0, cap = 0;
	bool comfort_from_runtime = false;
	bool manual_clamped = false; //!< Manual focus: the focus distance's plane is outside the comfort bounds (clamped)
	// The depth meter's range (near_probe.h): the rule's estimate widened by the
	// meter's own near search, with the near end's attack / release. near_d /
	// far_d above stay the rule's (they go into the capture metadata).
	bool meter_valid = false;    //!< the meter has a range to show
	float meter_near_d = 0;      //!< nearest content, enveloped (file sign)
	float meter_far_d = 0;       //!< farthest content (file sign)
	bool near_saturated = false; //!< the nearest content is at or beyond the search's end (kNearSearchMax)
	float wide_near_d = 0;       //!< the last probe's wide near search, raw (HUD); 0 when none
	uint32_t wide_blocks = 0;    //!< its confident blocks
	float wide_ms = 0;           //!< its CPU cost in the last probe
};

class Convergence
{
public:
	Convergence();

	/*!
	 * Comfort bounds as fractions of the upright eye width: the nearest content
	 * may sit at most @p front in front of the screen, the farthest at most
	 * @p behind behind it. @p from_runtime says whether they came from
	 * XR_DXR_stereo_comfort (for the HUD only).
	 */
	void
	set_comfort(float front, float behind, bool from_runtime);

	//! Cap on |c| (eye widths).
	void
	set_cap(float cap);

	//! Converge on the block at upright-left-eye UV (u, v) and track it.
	void
	tap(float u, float v);

	//! Back to the automatic rule.
	void
	automatic();

	//! Depth plane "Hold": keep the convergence where it is now (the rule keeps
	//! measuring); releasing it ramps to the rule's value like a cut.
	void
	hold(bool on);
	bool
	held() const;

	/*!
	 * Manual focus: the screen plane follows the focus distance. While on,
	 * value() eases (first order, 95 % in 0.15 s) to @p c (file sign, eye
	 * widths) clamped to the comfort bounds and the cap, as the rule's own
	 * target is (ConvStatus::manual_clamped says when); the rule keeps
	 * measuring. A Hold still wins. Off: ramps back to the rule like a cut.
	 */
	void
	set_manual(bool on, float c = 0.0f);
	bool
	manual() const;

	/*!
	 * One probe on the two upright eyes' grids (U_STEREO_AUTO_CELLS floats,
	 * luma 0..255), taken at @p now_ns (any monotonic clock, the same one
	 * value() gets).
	 */
	void
	probe(const float *left_grid, const float *right_grid, uint64_t now_ns);

	//! The filtered convergence to apply now. False until a first measurement.
	bool
	value(uint64_t now_ns, float *c);

	ConvStatus
	status() const;

	//! Restart (a new camera, a new stream): the next measurement snaps.
	//! @p stream_generation = the stream the following probes measure.
	void
	reset(uint64_t stream_generation = 0);

	/*!
	 * value(), but only for a frame of @p stream_generation: false (apply no
	 * shift) while the rule still belongs to another stream, i.e. between a
	 * new stream's first frame and the worker's reset + first measurement on
	 * it. A new camera's picture never gets the old camera's convergence.
	 */
	bool
	value_for_stream(uint64_t stream_generation, uint64_t now_ns, float *c);

private:
	bool
	track_tap(const float *left, const float *right, float *d_file);
	void
	update_meter(const NearEstimate &wide, uint64_t now_ns); //!< under mutex_

	mutable std::mutex mutex_;
	struct u_legacy_stereo_auto cfg_;
	struct u_lift_autoconv_filter filter_;
	struct u_lift_autoconv_filter_params fparams_;
	ConvStatus st_;
	NearEnvelope near_env_; //!< the meter's near end
	// Tap tracking: the left-grid patch around the tapped cell.
	bool tap_pending_ = false;
	float tap_req_u_ = 0, tap_req_v_ = 0;
	float tap_cx_ = 0, tap_cy_ = 0; //!< tracked centre, grid cells
	float tmpl_[16 * 6];
	bool have_tmpl_ = false;
	uint32_t tap_misses_ = 0;
	uint64_t stream_gen_ = 0; //!< the stream the rule is measuring (reset())
	bool force_cut_ = false; //!< a tap / double tap: the next measurement is a confirmed cut
	bool held_ = false;      //!< depth plane Hold
	bool held_have_ = false;
	float held_value_ = 0.0f;
	float last_value_ = 0.0f; //!< the last filtered value (what Hold freezes)
	bool last_have_ = false;
	bool manual_ = false;     //!< manual focus: the plane follows manual_target_
	float manual_target_ = 0.0f;
	float manual_x_ = 0.0f;   //!< the eased value shown
	uint64_t manual_t_ = 0;
};

//! Map a convergence to the filter's 0..1 and back.
float
conv_to_unit(float c);
float
unit_to_conv(float x);

} // namespace dxrcam
