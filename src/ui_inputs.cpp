// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The viewfinder's state for the UI, see ui_inputs.h.
 */

#include "ui_inputs.h"

#include "depth_math.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dxrcam {

namespace {

float
clamp01(float v)
{
	return std::min(1.0f, std::max(0.0f, v));
}

//! Comfort bounds usable for the bar: a far bound of "infinity" is drawn at the front bound's scale.
void
bar_bounds(float front, float behind, float *f, float *b)
{
	*f = front > 0 ? front : 0.03f;
	*b = (behind > 0 && behind < 1.0f) ? behind : *f;
}

} // namespace

float
meter_fraction(float x, float front, float behind)
{
	float f, b;
	bar_bounds(front, behind, &f, &b);
	if (x <= f) {
		const float lo = -1.5f * b;
		return clamp01(kMeterBoxEnd * (x - lo) / (f - lo));
	}
	return clamp01(kMeterBoxEnd + (1.0f - kMeterBoxEnd) * (x - f) / ((kMeterNearPeg - 1.0f) * f));
}

UiInputs
build_ui_inputs(const UiSources &s)
{
	UiInputs u;
	const CameraStats &cs = s.camera;
	const ConvStatus &cv = s.conv;
	const Facing named = s.shown.valid ? s.shown.facing : cs.facing;
	u.camera_name = named == Facing::Front ? "Front camera" : "Rear camera";
	u.can_flip = cs.can_flip;
	// The size the stream runs at (its mode, spec v8), else the camera's own;
	// while the picture on screen is from ANOTHER stream than the camera's
	// state describes (a switch in progress), that picture's size.
	const bool other = s.shown.valid && s.shown_w > 0 && s.shown.generation != cs.stream_generation;
	const uint32_t sw = other ? s.shown_w : (cs.mode.w > 0 ? cs.mode.w : cs.camera.eye_w);
	const uint32_t sh = other ? s.shown_h : (cs.mode.w > 0 ? cs.mode.h : cs.camera.eye_h);
	if (sw > 0) {
		char b[64];
		std::snprintf(b, sizeof(b), "%u \xC3\x97 %u per eye", sw, sh);
		u.capture_text = b;
	}
	u.sizes.stream.w = sw;
	u.sizes.stream.h = sh;
	if (!other) {
		// The other sizes describe the open camera only (none mid-switch).
		u.sizes.full = cs.full_mode;
		u.sizes.smooth = cs.smooth_mode;
		u.sizes.still = cs.still_mode;
	}
	u.exposure_text = format_exposure(cs.result.has_exposure ? cs.result.exposure_ns : 0,
	                                  cs.result.has_iso ? cs.result.iso : 0);
	u.viewer_tracked = s.viewer_tracked;
	u.focus_held_elsewhere = s.focus.camera_focuses && s.focus.held_elsewhere;
	u.can_focus = s.focus.camera_focuses && !s.focus.held_elsewhere;
	u.focus_mode = s.focus.mode;
	u.focus_relative = s.focus.relative;
	u.has_focus_distance = u.can_focus && s.focus.has_distance && !s.focus.relative;
	u.focus_m = s.focus.distance_m;
	u.plane_clamped = s.focus.mode == FocusMode::Manual && cv.manual_clamped;
	u.has_ev = cs.caps.has_ev();
	u.ev_min = cs.caps.ev_min;
	u.ev_max = cs.caps.ev_max;
	switch (cs.phase) {
	case CameraPhase::Streaming: u.camera_status = UiCameraStatus::Live; break;
	case CameraPhase::Starting:
	case CameraPhase::Suspended:
	case CameraPhase::Stopped: u.camera_status = UiCameraStatus::Paused; break;
	case CameraPhase::WaitingForPermission: u.camera_status = UiCameraStatus::WaitingForPermission; break;
	case CameraPhase::WaitingForRuntime:
		// A permission card only while the runtime's dialog may come; a reopen
		// after an allowed start is just "starting".
		u.camera_status =
		    cs.consent_dialog_possible ? UiCameraStatus::WaitingForPermission : UiCameraStatus::Paused;
		break;
	case CameraPhase::Unavailable:
	case CameraPhase::Refused:
	case CameraPhase::NoSource: u.camera_status = UiCameraStatus::Unavailable; break;
	}
	u.camera_message = cs.card_message;
	u.camera_action = cs.card_action;
	u.camera_action_hidden = cs.card_action.empty();
	u.camera_busy = cs.busy && u.camera_status != UiCameraStatus::Live;
	u.status_detail = cs.status;
	u.convergence = s.applied_convergence;
	u.convergence_valid = s.convergence_valid;

	const float c = s.convergence_valid ? s.applied_convergence : 0.0f;
	const float px_per_frac = (float)(cs.calib.valid ? cs.calib.eye_w : cs.camera.eye_w);
	const float fx = cs.calib.valid ? cs.calib.fx : 0.0f;
	const float base_m = (cs.calib.valid ? cs.calib.baseline_mm : cs.camera.baseline_mm) / 1000.0f;
	auto distance_of = [&](float d) -> float {
		// Rectified parallel pair: Z = f * B / disparity (disparity in pixels).
		const float dpx = d * px_per_frac;
		return (fx > 0 && base_m > 0 && dpx > 0.5f) ? fx * base_m / dpx : 0.0f;
	};

	// Reticle: the tapped block, while converging on it.
	if (cv.mode != ConvMode::Auto) {
		u.reticle.visible = true;
		upright_left_to_canvas(s.view, cv.tap_u, cv.tap_v, &u.reticle.x, &u.reticle.y);
		u.reticle.x = clamp01(u.reticle.x);
		u.reticle.y = clamp01(u.reticle.y);
		u.reticle.distance_m = cv.mode == ConvMode::Tap ? distance_of(cv.screen_d) : 0.0f;
		// The same words as the meter's SCREEN label (one formatter).
		u.reticle.distance_text = cv.mode == ConvMode::Tap ? meter_distance_label(cv.screen_d, cs.calib) : std::string();
		if (u.can_focus && u.focus_mode == FocusMode::Manual && u.has_focus_distance) {
			// Manual focus: the plane follows the focus, the label says where it is.
			u.reticle.distance_m = std::isfinite(u.focus_m) ? u.focus_m : 0.0f;
			u.reticle.distance_text = meter_distance_label_m(u.focus_m, cs.calib);
		}
		u.reticle.serial = s.reticle_serial;
	}

	// Depth meter from the meter's range (the rule's estimate widened by the
	// wide near search, near end enveloped; convergence.h), on the on-screen
	// disparity d - c.
	const float front = cv.comfort_front, behind = cv.comfort_behind;
	if (cv.meter_valid) {
		u.meter.visible = true;
		u.meter.comfort_far = meter_fraction(-(behind < 1.0f ? behind : front), front, behind);
		u.meter.comfort_near = meter_fraction(front, front, behind);
		u.meter.scene_far = meter_fraction(cv.meter_far_d - c, front, behind);
		// Beyond the search the true value is unknown but at least this near: pegged.
		u.meter.scene_near = cv.near_saturated ? 1.0f : meter_fraction(cv.meter_near_d - c, front, behind);
		u.meter.screen = meter_fraction(0.0f, front, behind);
		// Distances from the camera at the scene's ends (the bar itself stays in
		// on-screen depth): the unconverged disparity through the calibration.
		u.meter.near_label = meter_distance_label(cv.meter_near_d, cs.calib, cv.near_saturated);
		u.meter.far_label = meter_distance_label(cv.meter_far_d, cs.calib);
		// The screen plane's distance: the APPLIED (smoothed) convergence, not
		// the target, so it moves with the picture; the host throttles its text.
		u.meter.screen_label = meter_screen_label(s.applied_convergence, s.convergence_valid, cs.calib);

		const float in_front = cv.meter_near_d - c;
		const float span = cv.meter_near_d - cv.meter_far_d;
		const float budget = front + (behind < 1.0f ? behind : 1e6f);
		if (cv.near_saturated || in_front > front * kTooNearMargin) {
			u.warning.kind = UiWarning::TooNear;
			// Back off until the nearest content fits in front of the best plane
			// the far end allows (depth_math.h), metres from the camera; never
			// nearer than the rule can still measure and converge on.
			u.warning.suggest_m = step_back_distance_m(cv.meter_near_d, cv.meter_far_d, c, front, behind, cv.cap,
			                                           cs.calib, kRuleSearchFrac);
			u.warning.offer_front_camera = cs.facing == Facing::Rear && cs.has_front;
		} else if (span > budget * 1.05f) {
			u.warning.kind = UiWarning::TooDeep;
		}
	}
	return u;
}

const std::string &
LabelThrottle::update(const std::string &next, double now_s)
{
	if (next == m_shown) {
		return m_shown;
	}
	if (m_shown.empty() || next.empty() || now_s - m_t >= m_min) {
		m_shown = next;
		m_t = now_s;
	}
	return m_shown;
}

} // namespace dxrcam
