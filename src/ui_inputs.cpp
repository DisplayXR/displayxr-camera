// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The viewfinder's state for the UI, see ui_inputs.h.
 */

#include "ui_inputs.h"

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
bar_bounds(float front, float behind, float *lo, float *hi)
{
	const float f = front > 0 ? front : 0.03f;
	const float b = (behind > 0 && behind < 1.0f) ? behind : f;
	*lo = -1.5f * b;
	*hi = 1.5f * f;
}

} // namespace

float
meter_fraction(float on_screen_d, float front, float behind)
{
	float lo, hi;
	bar_bounds(front, behind, &lo, &hi);
	return clamp01((on_screen_d - lo) / (hi - lo));
}

UiInputs
build_ui_inputs(const UiSources &s)
{
	UiInputs u;
	const CameraStats &cs = s.camera;
	const ConvStatus &cv = s.conv;
	u.camera_name = cs.facing == Facing::Front ? "Front camera" : "Rear camera";
	if (cs.camera.eye_w > 0) {
		char b[64];
		std::snprintf(b, sizeof(b), "%u \xC3\x97 %u per eye", cs.camera.eye_w, cs.camera.eye_h);
		u.capture_text = b;
	}
	u.viewer_tracked = s.viewer_tracked;
	u.can_focus = false;
	switch (cs.phase) {
	case CameraPhase::Streaming: u.camera_status = UiCameraStatus::Live; break;
	case CameraPhase::Starting:
	case CameraPhase::Suspended:
	case CameraPhase::Stopped: u.camera_status = UiCameraStatus::Paused; break;
	case CameraPhase::WaitingForPermission:
	case CameraPhase::WaitingForRuntime: u.camera_status = UiCameraStatus::WaitingForPermission; break;
	case CameraPhase::Unavailable:
	case CameraPhase::Refused:
	case CameraPhase::NoSource: u.camera_status = UiCameraStatus::Unavailable; break;
	}
	u.camera_message = cs.card_message;
	u.camera_action = cs.card_action;
	u.camera_action_hidden = cs.card_action.empty();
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
		u.reticle.serial = s.reticle_serial;
	}

	// Depth meter from the scene estimate, on the on-screen disparity d - c.
	const float front = cv.comfort_front, behind = cv.comfort_behind;
	if (cv.measured) {
		u.meter.visible = true;
		u.meter.comfort_far = meter_fraction(-(behind < 1.0f ? behind : front), front, behind);
		u.meter.comfort_near = meter_fraction(front, front, behind);
		u.meter.scene_far = meter_fraction(cv.far_d - c, front, behind);
		u.meter.scene_near = meter_fraction(cv.near_d - c, front, behind);
		u.meter.screen = meter_fraction(0.0f, front, behind);

		const float in_front = cv.near_d - c;
		const float span = cv.near_d - cv.far_d;
		const float budget = front + (behind < 1.0f ? behind : 1e6f);
		if (in_front > front * 1.05f) {
			u.warning.kind = UiWarning::TooNear;
			// Back off until the nearest content's disparity is c + front.
			const float z_now = distance_of(cv.near_d);
			if (z_now > 0 && c + front > 0) {
				u.warning.suggest_m = z_now * cv.near_d / (c + front);
			}
			u.warning.offer_front_camera = cs.facing == Facing::Rear;
		} else if (span > budget * 1.05f) {
			u.warning.kind = UiWarning::TooDeep;
		}
	}
	return u;
}

} // namespace dxrcam
