// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The UI state built from the camera, the convergence and the view: depth meter
// positions, warnings, reticle, status.
#include "check.h"
#include "ui_inputs.h"

using namespace dxrcam;

static UiSources
base()
{
	UiSources s;
	s.camera.facing = Facing::Rear;
	s.camera.phase = CameraPhase::Streaming;
	s.camera.camera.eye_w = 1280;
	s.camera.camera.eye_h = 720;
	s.camera.calib.valid = true;
	s.camera.calib.eye_w = 1280;
	s.camera.calib.fx = 1025.6f;
	s.camera.calib.baseline_mm = 45.15f;
	s.conv.comfort_front = 0.06f;
	s.conv.comfort_behind = 0.08f;
	s.view.eye_w = 1280;
	s.view.eye_h = 720;
	s.view.canvas_aspect = 1.6f;
	return s;
}

int
main()
{
	std::printf("names, sizes, status\n");
	{
		UiSources s = base();
		UiInputs u = build_ui_inputs(s);
		CHECK(u.camera_name == "Rear camera");
		CHECK(u.capture_text == "1280 \xC3\x97 720 per eye");
		CHECK(u.camera_status == UiCameraStatus::Live);
		CHECK(!u.meter.visible); // no estimate yet
		s.camera.phase = CameraPhase::WaitingForRuntime;
		s.camera.consent_dialog_possible = true; // first open: the runtime's dialog may come
		CHECK(build_ui_inputs(s).camera_status == UiCameraStatus::WaitingForPermission);
		s.camera.consent_dialog_possible = false; // a reopen after an allowed start: no permission card
		CHECK(build_ui_inputs(s).camera_status == UiCameraStatus::Paused);
		CHECK(!build_ui_inputs(s).camera_busy);
		s.camera.busy = true; // starting / switching: the progress mark, not the card
		CHECK(build_ui_inputs(s).camera_busy);
		s.camera.busy = false;
		s.camera.phase = CameraPhase::WaitingForPermission;
		CHECK(build_ui_inputs(s).camera_status == UiCameraStatus::WaitingForPermission);
		s.camera.phase = CameraPhase::Suspended;
		CHECK(build_ui_inputs(s).camera_status == UiCameraStatus::Paused);
		s.camera.facing = Facing::Front;
		CHECK(build_ui_inputs(s).camera_name == "Front camera");
	}
	std::printf("meter: screen plane, comfort box and scene range in bar fractions (0 far, 1 near)\n");
	{
		UiSources s = base();
		s.conv.measured = true;
		s.conv.near_d = 0.06f;
		s.conv.far_d = 0.0f;
		s.applied_convergence = 0.03f;
		s.convergence_valid = true;
		CHECK(!build_ui_inputs(s).meter.visible); // the meter shows the meter's range, not the rule's
		s.conv.meter_valid = true;
		s.conv.meter_near_d = 0.06f;
		s.conv.meter_far_d = 0.0f;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.meter.visible);
		// -1.5*0.08 = -0.12 (far end) .. +0.06 (the box's near edge) on 0 .. 0.75,
		// i.e. 0.75 / 0.18 per eye width; the warn zone 0.06 .. 0.18 on 0.75 .. 1.
		const double k = 0.75 / 0.18;
		CHECK_NEAR(u.meter.screen, 0.12 * k, 1e-5);
		CHECK_NEAR(u.meter.comfort_far, (0.12 - 0.08) * k, 1e-5);
		CHECK_NEAR(u.meter.comfort_near, 0.75, 1e-5);
		CHECK_NEAR(u.meter.scene_near, (0.12 + 0.03) * k, 1e-5); // near - c = +0.03
		CHECK_NEAR(u.meter.scene_far, (0.12 - 0.03) * k, 1e-5);  // far - c = -0.03
		CHECK(u.meter.comfort_far < u.meter.screen && u.meter.screen < u.meter.comfort_near);
		CHECK(u.warning.kind == UiWarning::None);
	}
	std::printf("warnings: too near (with a distance to step back to) and too deep\n");
	{
		UiSources s = base();
		s.conv.measured = true;
		s.conv.meter_valid = true;
		s.conv.near_d = s.conv.meter_near_d = 0.20f; // ~0.16 m away at f 1025.6, B 45 mm
		s.conv.far_d = s.conv.meter_far_d = 0.08f;
		s.applied_convergence = 0.08f;
		s.convergence_valid = true;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.warning.kind == UiWarning::TooNear);
		CHECK(u.warning.offer_front_camera);
		CHECK(u.can_flip);
		// A device with no front camera: never offered; no flip button either.
		s.camera.has_front = false;
		s.camera.can_flip = false;
		u = build_ui_inputs(s);
		CHECK(u.warning.kind == UiWarning::TooNear && !u.warning.offer_front_camera);
		CHECK(!u.can_flip);
		s.camera.has_front = true;
		s.camera.can_flip = true;
		const double z_now = 1025.6 * 0.04515 / (0.20 * 1280);
		CHECK_NEAR(u.warning.suggest_m, z_now * 0.20 / (0.08 + 0.06), 1e-4);
		s.conv.near_d = s.conv.meter_near_d = 0.10f;
		s.conv.far_d = s.conv.meter_far_d = -0.10f; // span 0.20 > 0.14 budget, near within bounds
		s.applied_convergence = 0.05f;
		CHECK(build_ui_inputs(s).warning.kind == UiWarning::TooDeep);
	}
	std::printf("reticle: shown while converging on a tap, at the tapped place, with its distance\n");
	{
		UiSources s = base();
		CHECK(!build_ui_inputs(s).reticle.visible);
		s.conv.mode = ConvMode::Tap;
		s.conv.tap_u = 0.5f;
		s.conv.tap_v = 0.5f;
		s.conv.screen_d = 0.05f;
		s.reticle_serial = 3;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.reticle.visible);
		CHECK_NEAR(u.reticle.x, 0.5, 1e-5);
		CHECK_NEAR(u.reticle.y, 0.5, 1e-5);
		CHECK_NEAR(u.reticle.distance_m, 1025.6 * 0.04515 / (0.05 * 1280), 1e-4);
		CHECK(u.reticle.serial == 3);
		// The inverse of the tap mapping: a canvas tap comes back to the same place.
		s.view.convergence = 0.04f;
		float uu, vv, cx, cy;
		canvas_to_upright_left(s.view, 0.3f, 0.7f, &uu, &vv);
		upright_left_to_canvas(s.view, uu, vv, &cx, &cy);
		CHECK_NEAR(cx, 0.3, 1e-5);
		CHECK_NEAR(cy, 0.7, 1e-5);
	}
	std::printf("v8: the stream's size, exposure readout, focus state\n");
	{
		UiSources s = base();
		s.camera.mode.w = 1920;
		s.camera.mode.h = 1440;
		s.camera.result.has_exposure = true;
		s.camera.result.exposure_ns = 33250000;
		s.camera.result.has_iso = true;
		s.camera.result.iso = 725;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.capture_text == "1920 \xC3\x97 1440 per eye");
		CHECK(u.exposure_text == "1/30 s \xC2\xB7 ISO 725");
		CHECK(!u.can_focus); // a camera that does not focus
		s.focus.camera_focuses = true;
		s.focus.has_distance = true;
		s.focus.distance_m = 0.5f;
		u = build_ui_inputs(s);
		CHECK(u.can_focus && u.has_focus_distance && u.focus_m == 0.5f);
		// Another app holds the controls: focus unavailable, said so.
		s.focus.held_elsewhere = true;
		u = build_ui_inputs(s);
		CHECK(!u.can_focus && u.focus_held_elsewhere && !u.has_focus_distance);
		// Manual focus: the reticle shows the focus distance.
		s.focus.held_elsewhere = false;
		s.focus.mode = FocusMode::Manual;
		s.conv.mode = ConvMode::Tap;
		s.conv.screen_d = 0.05f;
		u = build_ui_inputs(s);
		CHECK_NEAR(u.reticle.distance_m, 0.5, 1e-6);
		// EV range from the camera's capabilities.
		s.camera.caps.controls = 0x8;
		s.camera.caps.ev_min = -2;
		s.camera.caps.ev_max = 2;
		s.camera.caps.ev_step = 1.0f / 3;
		u = build_ui_inputs(s);
		CHECK(u.has_ev && u.ev_min == -2 && u.ev_max == 2);
		// An UNCALIBRATED lens: no lens distance (relative slider); the reticle
		// keeps the stereo distance (that one is metric).
		s.focus.relative = true;
		u = build_ui_inputs(s);
		CHECK(u.focus_relative && !u.has_focus_distance);
		// Manual plane clamped by the comfort bounds: said in the UI state.
		s.focus.relative = false;
		s.conv.manual_clamped = true;
		CHECK(build_ui_inputs(s).plane_clamped);
		s.focus.mode = FocusMode::Linked;
		CHECK(!build_ui_inputs(s).plane_clamped);
	}
	std::printf("chips name the camera whose picture is on screen\n");
	{
		UiSources s = base();
		s.camera.facing = Facing::Front; // the user flipped; the rear picture is still shown
		s.camera.stream_generation = 4;
		s.camera.mode.w = 1280;
		s.camera.mode.h = 720;
		s.shown = StreamIdentity{true, 3, Facing::Rear, 90};
		s.shown_w = 1920;
		s.shown_h = 1440;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.camera_name == "Rear camera");
		CHECK(u.capture_text == "1920 \xC3\x97 1440 per eye");
		s.shown = StreamIdentity(); // no picture (switching): the camera asked for
		u = build_ui_inputs(s);
		CHECK(u.camera_name == "Front camera");
		CHECK(u.capture_text == "1280 \xC3\x97 720 per eye");
		s.shown = StreamIdentity{true, 4, Facing::Front, 270}; // the new picture: same stream as the stats
		s.shown_w = 1280;
		u = build_ui_inputs(s);
		CHECK(u.camera_name == "Front camera");
	}
	return CHECK_DONE();
}
