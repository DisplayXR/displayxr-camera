// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// UiInputs + host choices -> camui::State.
#include "camui_state.h"
#include "check.h"

using namespace dxrcam;

int
main()
{
	UiInputs in;
	in.camera_name = "Rear camera";
	in.capture_text = "1280 \xC3\x97 720 per eye";
	in.viewer_tracked = true;
	in.camera_status = UiCameraStatus::WaitingForPermission;
	in.camera_busy = true;
	in.reticle.visible = true;
	in.reticle.x = 0.4f;
	in.reticle.y = 0.5f;
	in.reticle.distance_m = 1.2f;
	in.reticle.serial = 7;
	in.meter.visible = true;
	in.meter.screen = 0.55f;
	in.meter.screen_label = "45 cm";
	in.reticle.distance_text = "45 cm";
	in.warning.kind = UiWarning::TooNear;
	in.warning.suggest_m = 0.6f;
	in.warning.offer_front_camera = true;
	HostUiState host;
	host.grid = true;
	PictureRect pic{0.0f, 0.0f, 0.8f, 1.0f}; // the rail takes the right fifth

	camui::State s = to_camui_state(in, host, pic);
	CHECK(s.camera_status == camui::CameraStatus::WaitingForPermission);
	CHECK(s.camera_busy);
	CHECK(s.camera_name == "Rear camera" && s.viewer_tracked);
	CHECK(s.reticle.visible);
	CHECK_NEAR(s.reticle.x, 0.5, 1e-6); // 0.4 of the canvas = half of the picture
	CHECK(s.reticle.serial == 7);
	CHECK(s.meter.visible && s.meter.screen == 0.55f);
	CHECK(s.meter.screen_label == "45 cm" && s.reticle.distance_text == "45 cm");
	CHECK(s.warning.kind == camui::Warning::TooNear && s.warning.offer_front_camera);
	CHECK(s.pro.grid && !s.pro.open);
	CHECK(!s.thumbnail_available);
	CHECK(s.shutter_veil == 0.0f && s.thumbnail_serial == 0);
	{
		HostUiState hb = host; // the shutter blink and the thumbnail's pop pass through
		hb.shutter_veil = 0.5f;
		hb.thumbnail_serial = 3;
		const camui::State sb = to_camui_state(in, hb, pic);
		CHECK(sb.shutter_veil == 0.5f && sb.thumbnail_serial == 3);
	}
	CHECK(s.can_flip);
	in.can_flip = false; // one facing only: no flip button
	CHECK(!to_camui_state(in, host, pic).can_flip);
	in.can_flip = true;
	CHECK(s.rec == camui::RecState::Idle && s.clip_target_s == 0);
	{
		HostUiState h2 = host;
		h2.rec = camui::RecState::Recording;
		h2.rec_elapsed_s = 4.25;
		h2.clip_target_s = kGalleryClipSeconds;
		h2.thumbnail = true;
		h2.thumbnail_aspect = 4.0f / 3.0f;
		const camui::State r = to_camui_state(in, h2, pic);
		CHECK(r.rec == camui::RecState::Recording && r.rec_elapsed_s == 4.25 && r.clip_target_s == 10.5);
		CHECK(r.thumbnail_available && std::fabs(r.thumbnail_aspect - 4.0f / 3.0f) < 1e-6);
		h2.notice = "Recording stopped: the camera restarted";
		CHECK(to_camui_state(in, h2, pic).notice == h2.notice);
		h2.rec = camui::RecState::Idle; // no progress line when not recording
		CHECK(to_camui_state(in, h2, pic).clip_target_s == 0);
	}

	in.reticle.x = 0.9f; // under the rail: not drawn
	CHECK(!to_camui_state(in, host, pic).reticle.visible);

	host.pro_open = true; // the approved Pro mock-up: no meter, no reticle
	in.reticle.x = 0.4f;
	s = to_camui_state(in, host, pic);
	CHECK(s.pro.open && !s.meter.visible && !s.reticle.visible);

	host.pro_open = false;
	host.depth_guide = false; // depth guide off: no meter, no warning
	s = to_camui_state(in, host, pic);
	CHECK(!s.meter.visible && s.warning.kind == camui::Warning::None);

	// v8: focus mode / distance, exposure compensation, the exposure chip.
	host.depth_guide = true;
	in.can_focus = true;
	in.focus_mode = FocusMode::Manual;
	in.has_focus_distance = true;
	in.focus_m = 0.8f;
	in.exposure_text = "1/30 s \xC2\xB7 ISO 725";
	in.has_ev = true;
	in.ev_min = -2;
	in.ev_max = 2;
	host.ev = 3; // clamped to the camera's range
	s = to_camui_state(in, host, pic);
	CHECK(s.can_focus && s.pro.focus_mode == camui::FocusMode::Manual && s.pro.focus_m == 0.8f);
	CHECK(s.pro.ev == 2 && s.pro.ev_min == -2);
	CHECK(s.capture_text == "1280 \xC3\x97 720 per eye"); // panel closed: the size chip
	host.pro_open = true;
	s = to_camui_state(in, host, pic);
	CHECK(s.capture_text == "1/30 s \xC2\xB7 ISO 725"); // the Pro mock-up's chip
	host.focus_dragging = true; // a drag shows the slider's value before the lens reports
	host.focus_drag_m = 2.5f;
	CHECK(to_camui_state(in, host, pic).pro.focus_m == 2.5f);
	in.focus_relative = true;
	CHECK(to_camui_state(in, host, pic).pro.focus_relative);
	// The picture shape: the button's label, the chip's size, the frame.
	{
		UiInputs ti;
		ti.sizes.stream.w = 1920, ti.sizes.stream.h = 1440;
		ti.sizes.still.w = 4096, ti.sizes.still.h = 3072;
		HostUiState th;
		th.sizes.photo = PhotoSize::Full;
		camui::State q = to_camui_state(ti, th, pic);
		CHECK(q.shape_label.empty() && !q.framed); // the screen's shape unknown: no button
		th.canvas_w = 2560, th.canvas_h = 1600;
		th.framed = true;
		th.frame.x = 0.0633f, th.frame.w = 0.8336f;
		q = to_camui_state(ti, th, pic);
		CHECK(q.shape_label == "4:3" && !q.shape_fill); // the default: the whole picture
		CHECK(q.framed && q.frame_x == 0.0633f && q.frame_w == 0.8336f && q.frame_h == 1.0f);
		CHECK(q.capture_text == "4096 \xC3\x97 3072 per eye");
		th.sizes.shape = PictureShape::Fill;
		th.framed = false;
		q = to_camui_state(ti, th, pic);
		CHECK(q.shape_label == "16:10" && q.shape_fill && !q.framed);
		CHECK(q.capture_text == "4096 \xC3\x97 2560 per eye"); // the chip: what the next photo will be
		th.sizes.photo = PhotoSize::Fast;
		CHECK(to_camui_state(ti, th, pic).capture_text == "1920 \xC3\x97 1200 per eye");
		// A clip fills the screen in both shapes.
		th.mode = camui::Mode::Video;
		CHECK(to_camui_state(ti, th, pic).capture_text == "1920 \xC3\x97 1200 per eye");
		th.sizes.shape = PictureShape::Whole;
		CHECK(to_camui_state(ti, th, pic).capture_text == "1920 \xC3\x97 1200 per eye");
		th.mode = camui::Mode::Photo;
		CHECK(to_camui_state(ti, th, pic).capture_text == "1920 \xC3\x97 1440 per eye");
		// A host that names the camera's frame itself.
		th.capture_text = "3840 \xC3\x97 2160 \xC2\xB7 60 fps";
		CHECK(to_camui_state(ti, th, pic).capture_text == th.capture_text);
		th.capture_text.clear();
		// A screen of the camera's own shape: one picture, no button.
		th.canvas_w = 1600, th.canvas_h = 1200;
		CHECK(to_camui_state(ti, th, pic).shape_label.empty());
	}
	return CHECK_DONE();
}
