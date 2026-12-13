// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  UiInputs -> camui::State, see camui_state.h.
 */

#include "camui_state.h"

#include <algorithm>

namespace dxrcam {

camui::State
to_camui_state(const UiInputs &in, const HostUiState &host, const PictureRect &pic)
{
	camui::State s;
	s.screen = camui::Screen::Viewfinder;
	s.viewer_tracked = in.viewer_tracked;
	s.camera_name = in.camera_name;
	s.can_flip = in.can_flip;
	s.capture_text = in.capture_text;
	s.can_focus = in.can_focus;
	switch (in.camera_status) {
	case UiCameraStatus::Live: s.camera_status = camui::CameraStatus::Live; break;
	case UiCameraStatus::Paused: s.camera_status = camui::CameraStatus::Paused; break;
	case UiCameraStatus::Unavailable: s.camera_status = camui::CameraStatus::Unavailable; break;
	case UiCameraStatus::WaitingForPermission: s.camera_status = camui::CameraStatus::WaitingForPermission; break;
	}
	s.camera_message = in.camera_message;
	s.camera_action = in.camera_action;
	s.camera_action_hidden = in.camera_action_hidden;
	s.camera_busy = in.camera_busy;
	s.mode = host.mode;
	s.rec = host.rec;
	s.rec_elapsed_s = host.rec_elapsed_s;
	s.clip_target_s = host.rec == camui::RecState::Idle ? 0.0 : host.clip_target_s;
	s.thumbnail_available = host.thumbnail;
	s.thumbnail_aspect = host.thumbnail_aspect > 0 ? host.thumbnail_aspect : 1.0f;
	s.thumbnail_serial = host.thumbnail_serial;
	s.shutter_veil = host.shutter_veil;
	s.notice = host.notice;
	// The chip shows the size the NEXT photo or clip will have (capture_settings.h),
	// cut to the screen's shape when the viewfinder fills it.
	const bool photo_mode = host.mode == camui::Mode::Photo;
	const float canvas_aspect = host.canvas_h > 0 ? (float)host.canvas_w / (float)host.canvas_h : 0.0f;
	{
		uint32_t w = 0, h = 0;
		next_capture_size(photo_mode, host.sizes, in.sizes, &w, &h,
		                  capture_crop_aspect(host.sizes, photo_mode, canvas_aspect));
		if (!host.capture_text.empty()) {
			s.capture_text = host.capture_text;
		} else if (w > 0) {
			s.capture_text = format_per_eye(w, h);
		}
	}
	// The shape button: only when the screen's shape is not the camera's own
	// (else both shapes are one picture). It reads the shape in force.
	if (in.sizes.stream.w > 0 && canvas_aspect > 0.0f) {
		const std::string whole = shape_label(in.sizes.stream.w, in.sizes.stream.h);
		const std::string fill = shape_label(host.canvas_w, host.canvas_h);
		if (whole != fill) {
			s.shape_fill = host.sizes.shape == PictureShape::Fill;
			s.shape_label = s.shape_fill ? fill : whole;
		}
	}
	s.framed = host.framed && host.frame.w > 0 && host.frame.h > 0;
	if (s.framed) {
		s.frame_x = host.frame.x, s.frame_y = host.frame.y, s.frame_w = host.frame.w, s.frame_h = host.frame.h;
	}

	// Reticle: canvas -> the UI's picture rect; hidden when it falls outside.
	if (in.reticle.visible && pic.w > 0 && pic.h > 0) {
		const float x = (in.reticle.x - pic.x) / pic.w, y = (in.reticle.y - pic.y) / pic.h;
		s.reticle.visible = x >= 0 && x <= 1 && y >= 0 && y <= 1;
		s.reticle.x = x;
		s.reticle.y = y;
		s.reticle.distance_m = in.reticle.distance_m;
		s.reticle.distance_text = in.reticle.distance_text;
		s.reticle.locked = in.reticle.locked;
		s.reticle.serial = in.reticle.serial;
	}
	s.meter.visible = in.meter.visible && host.depth_guide;
	s.meter.comfort_far = in.meter.comfort_far;
	s.meter.comfort_near = in.meter.comfort_near;
	s.meter.scene_far = in.meter.scene_far;
	s.meter.scene_near = in.meter.scene_near;
	s.meter.screen = in.meter.screen;
	s.meter.near_label = in.meter.near_label;
	s.meter.far_label = in.meter.far_label;
	s.meter.screen_label = in.meter.screen_label;
	switch (in.warning.kind) {
	case UiWarning::None: s.warning.kind = camui::Warning::None; break;
	case UiWarning::TooNear: s.warning.kind = camui::Warning::TooNear; break;
	case UiWarning::TooDeep: s.warning.kind = camui::Warning::TooDeep; break;
	}
	if (!host.depth_guide) {
		s.warning.kind = camui::Warning::None;
	}
	s.warning.suggest_m = in.warning.suggest_m;
	s.warning.offer_front_camera = in.warning.offer_front_camera;
	s.hint_visible = false;

	s.pro.open = host.pro_open;
	switch (in.focus_mode) {
	case FocusMode::Linked: s.pro.focus_mode = camui::FocusMode::Linked; break;
	case FocusMode::Lock: s.pro.focus_mode = camui::FocusMode::Lock; break;
	case FocusMode::Manual: s.pro.focus_mode = camui::FocusMode::Manual; break;
	}
	s.pro.focus_relative = in.focus_relative;
	if (host.focus_dragging) {
		s.pro.focus_m = host.focus_drag_m;
	} else if (in.has_focus_distance) {
		s.pro.focus_m = in.focus_m;
	}
	s.pro.depth_plane = host.depth_plane;
	s.pro.depth_plane_m = host.depth_plane_m;
	if (in.has_ev) {
		s.pro.ev_min = in.ev_min;
		s.pro.ev_max = in.ev_max;
	}
	s.pro.ev = std::min(s.pro.ev_max, std::max(s.pro.ev_min, host.ev));
	// The approved Pro mock-up puts the camera's exposure in the third chip
	// ("1/120 s · ISO 160") while the panel is open.
	if (host.pro_open && !in.exposure_text.empty()) {
		s.capture_text = in.exposure_text;
	}
	s.pro.grid = host.grid;
	s.pro.keep_originals = host.keep_originals;
	s.pro.depth_guide = host.depth_guide;
	// Capture sizes: a section only when the camera offers both of its sizes.
	s.pro.photo_size = host.sizes.photo == PhotoSize::Full ? camui::PhotoSize::Full : camui::PhotoSize::Fast;
	if (in.sizes.still.w > 0 && in.sizes.stream.w > 0) {
		s.pro.photo_full_w = in.sizes.still.w, s.pro.photo_full_h = in.sizes.still.h;
		s.pro.photo_fast_w = in.sizes.stream.w, s.pro.photo_fast_h = in.sizes.stream.h;
	}
	s.pro.video_size = host.sizes.video == StreamSize::Smooth ? camui::VideoSize::Smooth : camui::VideoSize::Full;
	if (in.sizes.smooth.w > 0 && in.sizes.full.w > 0) {
		s.pro.video_full_w = in.sizes.full.w, s.pro.video_full_h = in.sizes.full.h;
		s.pro.video_smooth_w = in.sizes.smooth.w, s.pro.video_smooth_h = in.sizes.smooth.h;
	}
	s.source = host.source;
	s.can_record = host.can_record;
	s.can_pause = host.can_pause;
	s.pro.show_keep_originals = host.show_keep_originals;
	s.pro.show_exposure = in.has_ev || !host.hide_exposure_without_ev;
	// The approved Pro mock-up hides the meter and reticle while the panel is open.
	if (host.pro_open) {
		s.meter.visible = false;
		s.reticle.visible = false;
	}
	return s;
}

} // namespace dxrcam
