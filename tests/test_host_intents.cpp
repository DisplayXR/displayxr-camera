// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// camui intents -> viewfinder commands: picture taps through the picture rect
// to the upright left eye, flip clears a held plane, double tap wins.
#include "check.h"
#include "host_intents.h"

using namespace dxrcam;

static camui::Intent
intent(camui::IntentKind k, float value = 0, float x = 0, float y = 0)
{
	camui::Intent i;
	i.kind = k;
	i.value = value;
	i.x = x;
	i.y = y;
	return i;
}

int
main()
{
	ViewParams vp;
	vp.eye_w = 1280;
	vp.eye_h = 720;
	vp.canvas_aspect = 1.6f;
	vp.convergence = 0.03f;
	const PictureRect pic{0.0f, 0.0f, 0.8f, 1.0f}; // the rail takes the right fifth
	HostUiState host;

	std::printf("picture tap -> canvas -> upright left eye (mirrored or not)\n");
	for (bool mirror : {false, true}) {
		vp.mirror = mirror;
		HostCommands c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 0.5f, 0.25f)}, vp, pic, &host);
		CHECK(c.converge_on_tap);
		float u, v;
		canvas_to_upright_left(vp, 0.4f, 0.25f, &u, &v); // half of the picture = 0.4 of the canvas
		CHECK_NEAR(c.tap_u, u, 1e-6);
		CHECK_NEAR(c.tap_v, v, 1e-6);
	}
	vp.mirror = false;

	std::printf("tap then double tap in one frame: automatic wins\n");
	{
		HostCommands c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 0.5f, 0.5f),
		                                intent(camui::IntentKind::DoubleTapPicture, 0, 0.5f, 0.5f)},
		                               vp, pic, &host);
		CHECK(c.automatic && !c.converge_on_tap);
	}
	std::printf("no stereo (quarter turn): taps do not converge\n");
	{
		ViewParams q = vp;
		q.rotation_cw = 90;
		HostCommands c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 0.5f, 0.5f)}, q, pic, &host);
		CHECK(!c.converge_on_tap);
	}
	std::printf("hold, then flip: the hold is cleared (it is in the other camera's units)\n");
	{
		HostCommands c = apply_intents({intent(camui::IntentKind::SetDepthPlaneMode, (float)camui::DepthPlaneMode::Hold)},
		                               vp, pic, &host);
		CHECK(c.hold == 1 && host.depth_plane == camui::DepthPlaneMode::Hold);
		host.depth_plane_m = 1.2f;
		c = apply_intents({intent(camui::IntentKind::Flip)}, vp, pic, &host);
		CHECK(c.flip && c.clear_hold);
		CHECK(host.depth_plane == camui::DepthPlaneMode::FollowSubject && host.depth_plane_m == 0);
		c = apply_intents({intent(camui::IntentKind::Flip), intent(camui::IntentKind::Flip)}, vp, pic, &host);
		CHECK(!c.flip); // two flips in one frame cancel
		c = apply_intents({intent(camui::IntentKind::WarningAction)}, vp, pic, &host);
		CHECK(c.want_front && c.clear_hold);
	}
	std::printf("panel, grid, depth guide, card, mode\n");
	{
		HostCommands c = apply_intents({intent(camui::IntentKind::SetProOpen, 1), intent(camui::IntentKind::SetGrid, 1),
		                                intent(camui::IntentKind::SetDepthGuide, 0),
		                                intent(camui::IntentKind::CameraCardAction),
		                                intent(camui::IntentKind::SetMode, 1), intent(camui::IntentKind::Shutter)},
		                               vp, pic, &host);
		CHECK(host.pro_open && host.grid && !host.depth_guide && host.mode == camui::Mode::Video);
		CHECK(c.card_action && c.shutter);
		CHECK(c.log.size() == 6);
	}
	std::printf("capture: shutter, pause, review; no mode switch while recording\n");
	{
		HostUiState h;
		h.mode = camui::Mode::Video;
		h.rec = camui::RecState::Recording;
		HostCommands c = apply_intents({intent(camui::IntentKind::SetMode, 0), intent(camui::IntentKind::PauseResume),
		                                intent(camui::IntentKind::OpenReview), intent(camui::IntentKind::Shutter),
		                                intent(camui::IntentKind::PhotoWhileRecording)},
		                               vp, pic, &h);
		CHECK(h.mode == camui::Mode::Video);
		CHECK(c.pause_resume && c.open_review && c.shutter);
		h.rec = camui::RecState::Idle;
		c = apply_intents({intent(camui::IntentKind::SetMode, 0)}, vp, pic, &h);
		CHECK(h.mode == camui::Mode::Photo && !c.shutter);
	}
	std::printf("focus mode, manual distance (phases), exposure, a tap focuses too\n");
	{
		HostUiState h;
		camui::Intent i = intent(camui::IntentKind::SetFocusMode, (float)(int)camui::FocusMode::Lock);
		HostCommands c = apply_intents({i}, vp, pic, &h);
		CHECK(c.focus_mode == (int)FocusMode::Lock);
		i = intent(camui::IntentKind::SetFocusDistance, 0.7f);
		i.phase = camui::Phase::Change;
		c = apply_intents({i}, vp, pic, &h);
		CHECK(c.focus_distance && !c.focus_final && c.focus_m == 0.7f);
		CHECK(h.focus_dragging && h.focus_drag_m == 0.7f);
		i.phase = camui::Phase::End;
		c = apply_intents({i}, vp, pic, &h);
		CHECK(c.focus_final && !h.focus_dragging);
		i = intent(camui::IntentKind::SetExposure, -0.7f);
		i.phase = camui::Phase::Change;
		c = apply_intents({i}, vp, pic, &h);
		CHECK(c.exposure && c.ev == -0.7f && h.ev == -0.7f);
		CHECK(!c.exposure_final);
		i.phase = camui::Phase::End;
		CHECK(apply_intents({i}, vp, pic, &h).exposure_final);
		vp.mirror = false;
		c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 0.5f, 0.5f)}, vp, pic, &h);
		CHECK(c.converge_on_tap && c.focus_on_tap);
	}
	std::printf("the picture shape button; a tap beside a picture shown whole\n");
	{
		HostUiState h;
		HostCommands c = apply_intents({intent(camui::IntentKind::SetPictureShape, 1)}, vp, pic, &h);
		CHECK(c.sizes_changed && h.sizes.shape == PictureShape::Fill);
		c = apply_intents({intent(camui::IntentKind::SetPictureShape, 1)}, vp, pic, &h);
		CHECK(!c.sizes_changed); // unchanged: nothing to save
		h.rec = camui::RecState::Recording;
		c = apply_intents({intent(camui::IntentKind::SetPictureShape, 0)}, vp, pic, &h);
		CHECK(!c.sizes_changed && h.sizes.shape == PictureShape::Fill); // not while recording
		h.rec = camui::RecState::Idle;
		c = apply_intents({intent(camui::IntentKind::SetPictureShape, 0)}, vp, pic, &h);
		CHECK(c.sizes_changed && h.sizes.shape == PictureShape::Whole);
		// The whole picture in the right-hand 5/6 of the canvas: a tap in the bar on the left aims at nothing.
		ViewParams w = vp;
		w.mirror = false;
		w.convergence = 0;
		w.fit = true;
		w.area.x = 1.0f / 6.0f;
		w.area.w = 5.0f / 6.0f;
		w.canvas_aspect = (float)w.eye_w / (float)w.eye_h * 6.0f / 5.0f;
		const PictureRect whole_canvas{0, 0, 1, 1};
		c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 0.05f, 0.5f)}, w, whole_canvas, &h);
		CHECK(!c.converge_on_tap && !c.focus_on_tap);
		c = apply_intents({intent(camui::IntentKind::TapPicture, 0, 1.0f / 6.0f + 0.5f * 5.0f / 6.0f, 0.5f)}, w, whole_canvas, &h);
		CHECK(c.converge_on_tap && c.focus_on_tap);
		CHECK_NEAR(c.tap_u, 0.5, 1e-5);
		CHECK_NEAR(c.tap_v, 0.5, 1e-5);
	}
	std::printf("the microphone list: opened, chosen, closed with the picker\n");
	{
		HostUiState h;
		h.source.open = true;
		apply_intents({intent(camui::IntentKind::SetMicOpen, 1)}, vp, pic, &h);
		CHECK(h.source.mic_open);
		const HostCommands c = apply_intents({intent(camui::IntentKind::SelectMic, 2)}, vp, pic, &h);
		CHECK(c.select_mic == 2 && c.select_source == -1 && !h.source.mic_open && h.source.open);
		h.source.mic_open = true;
		apply_intents({intent(camui::IntentKind::SetSourceOpen, 0)}, vp, pic, &h);
		CHECK(!h.source.open && !h.source.mic_open);
	}
	return CHECK_DONE();
}
