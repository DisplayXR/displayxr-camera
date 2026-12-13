// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  camui intents -> viewfinder commands, see host_intents.h.
 */

#include "host_intents.h"

#include "focus_controller.h"

#include <cmath>
#include <cstdio>

namespace dxrcam {

void
picture_to_canvas(const PictureRect &p, float nx, float ny, float *cx, float *cy)
{
	*cx = p.x + nx * p.w;
	*cy = p.y + ny * p.h;
}

HostCommands
apply_intents(const std::vector<camui::Intent> &intents,
              const ViewParams &view,
              const PictureRect &picture,
              HostUiState *host)
{
	HostCommands c;
	char b[192];
	const bool stereo = compute_view_mapping(view).stereo;
	for (const camui::Intent &it : intents) {
		switch (it.kind) {
		case camui::IntentKind::TapPicture: {
			float cx, cy;
			picture_to_canvas(picture, it.x, it.y, &cx, &cy);
			if (!stereo) {
				c.log.push_back("ui: tap ignored: the picture is turned a quarter, no stereo to converge");
				break;
			}
			canvas_to_upright_left(view, cx, cy, &c.tap_u, &c.tap_v);
			if (view.fit && (c.tap_u < 0.0f || c.tap_u > 1.0f || c.tap_v < 0.0f || c.tap_v > 1.0f)) {
				// Beside a picture shown whole (the bars around it): nothing to aim at.
				c.log.push_back("ui: tap ignored: outside the picture");
				break;
			}
			c.converge_on_tap = true;
			c.focus_on_tap = true; // a tap sets both: the plane and the focus on the subject
			c.automatic = false;
			std::snprintf(b, sizeof(b), "ui: tap picture %.3f,%.3f (canvas %.3f,%.3f) -> left eye %.3f,%.3f", it.x,
			              it.y, cx, cy, c.tap_u, c.tap_v);
			c.log.push_back(b);
			break;
		}
		case camui::IntentKind::DoubleTapPicture:
			c.automatic = true;
			c.converge_on_tap = false; // double tap = automatic overrides the tap's target
			c.log.push_back("ui: double tap: automatic convergence");
			break;
		case camui::IntentKind::Flip:
			c.flip = !c.flip;
			c.clear_hold = true;
			host->depth_plane = camui::DepthPlaneMode::FollowSubject;
			host->depth_plane_m = 0;
			c.log.push_back("ui: flip camera");
			break;
		case camui::IntentKind::WarningAction:
			c.want_front = true;
			c.clear_hold = true;
			host->depth_plane = camui::DepthPlaneMode::FollowSubject;
			host->depth_plane_m = 0;
			c.log.push_back("ui: warning action: use the front camera");
			break;
		case camui::IntentKind::CameraCardAction:
			c.card_action = true;
			c.log.push_back("ui: camera card action");
			break;
		case camui::IntentKind::SetProOpen:
			host->pro_open = it.value > 0.5f;
			c.log.push_back(host->pro_open ? "ui: pro panel open" : "ui: pro panel closed");
			break;
		case camui::IntentKind::SetGrid:
			host->grid = it.value > 0.5f;
			c.log.push_back(host->grid ? "ui: grid on" : "ui: grid off");
			break;
		case camui::IntentKind::SetDepthGuide:
			host->depth_guide = it.value > 0.5f;
			c.log.push_back(host->depth_guide ? "ui: depth guide on" : "ui: depth guide off");
			break;
		case camui::IntentKind::SetKeepOriginals:
			host->keep_originals = it.value > 0.5f;
			c.log.push_back(host->keep_originals ? "ui: keep originals on (not written yet: the raw pair is a later stage)"
			                                     : "ui: keep originals off");
			break;
		case camui::IntentKind::SetPhotoSize: {
			const PhotoSize ps = (int)it.value == (int)camui::PhotoSize::Full ? PhotoSize::Full : PhotoSize::Fast;
			c.sizes_changed = c.sizes_changed || ps != host->sizes.photo;
			host->sizes.photo = ps;
			c.log.push_back(ps == PhotoSize::Full ? "ui: photo size Full" : "ui: photo size Fast");
			break;
		}
		case camui::IntentKind::SetVideoSize: {
			const StreamSize vs = (int)it.value == (int)camui::VideoSize::Smooth ? StreamSize::Smooth : StreamSize::Full;
			c.sizes_changed = c.sizes_changed || vs != host->sizes.video;
			host->sizes.video = vs;
			c.log.push_back(vs == StreamSize::Smooth ? "ui: video size Smooth" : "ui: video size Full");
			break;
		}
		case camui::IntentKind::SetPictureShape: {
			if (host->rec != camui::RecState::Idle) {
				c.log.push_back("ui: picture shape ignored while recording");
				break;
			}
			const PictureShape sh = it.value > 0.5f ? PictureShape::Fill : PictureShape::Whole;
			c.sizes_changed = c.sizes_changed || sh != host->sizes.shape;
			host->sizes.shape = sh;
			c.log.push_back(sh == PictureShape::Fill
			                    ? "ui: picture shape: fills the screen (the photo is cut to it)"
			                    : "ui: picture shape: the camera's whole picture");
			break;
		}
		case camui::IntentKind::Shutter:
			c.shutter = true;
			c.log.push_back(host->mode == camui::Mode::Video
			                    ? (host->rec == camui::RecState::Idle ? "ui: shutter: start recording" : "ui: shutter: stop recording")
			                    : "ui: shutter: take a still");
			break;
		case camui::IntentKind::PauseResume:
			c.pause_resume = true;
			c.log.push_back("ui: recording pause / resume");
			break;
		case camui::IntentKind::PhotoWhileRecording:
			c.log.push_back("ui: photo while recording: not in this version");
			break;
		case camui::IntentKind::OpenReview:
			c.open_review = true;
			c.log.push_back("ui: thumbnail: review (the Review screen is the next stage)");
			break;
		case camui::IntentKind::SetDepthPlaneMode: {
			const bool hold = (int)it.value == (int)camui::DepthPlaneMode::Hold;
			host->depth_plane = hold ? camui::DepthPlaneMode::Hold : camui::DepthPlaneMode::FollowSubject;
			c.hold = hold ? 1 : 0;
			c.log.push_back(hold ? "ui: depth plane HOLD" : "ui: depth plane follow subject");
			break;
		}
		case camui::IntentKind::SetFocusMode: {
			const int m = (int)it.value;
			const FocusMode fm = m == (int)camui::FocusMode::Lock     ? FocusMode::Lock
			                     : m == (int)camui::FocusMode::Manual ? FocusMode::Manual
			                                                          : FocusMode::Linked;
			c.focus_mode = (int)fm;
			host->focus_dragging = false;
			c.log.push_back(fm == FocusMode::Linked ? "ui: focus linked to the depth plane"
			                : fm == FocusMode::Lock ? "ui: focus lock"
			                                        : "ui: focus manual");
			break;
		}
		case camui::IntentKind::SetFocusDistance:
			c.focus_distance = true;
			c.focus_m = it.value;
			c.focus_final = it.phase == camui::Phase::End || it.phase == camui::Phase::Cancel ||
			                it.phase == camui::Phase::None;
			host->focus_dragging = !c.focus_final;
			host->focus_drag_m = it.value;
			if (c.focus_final) {
				std::snprintf(b, sizeof(b), "ui: manual focus %.3f m%s", it.value,
				              it.phase == camui::Phase::Cancel ? " (drag cancelled)" : "");
				c.log.push_back(b);
			}
			break;
		case camui::IntentKind::SetExposure:
			c.exposure = true;
			c.ev = it.value;
			c.exposure_final = it.phase == camui::Phase::End || it.phase == camui::Phase::Cancel ||
			                   it.phase == camui::Phase::None;
			host->ev = it.value;
			if (it.phase == camui::Phase::End || it.phase == camui::Phase::Cancel || it.phase == camui::Phase::None) {
				std::snprintf(b, sizeof(b), "ui: exposure %+.2f EV", it.value);
				c.log.push_back(b);
			}
			break;
		case camui::IntentKind::SetMode:
			if (host->rec != camui::RecState::Idle) {
				c.log.push_back("ui: mode switch ignored while recording");
				break;
			}
			host->mode = it.value > 0.5f ? camui::Mode::Video : camui::Mode::Photo;
			c.log.push_back(host->mode == camui::Mode::Video ? "ui: mode video" : "ui: mode photo");
			break;
		case camui::IntentKind::SetSourceOpen:
			host->source.open = it.value > 0.5f;
			host->source.mic_open = false;
			break;
		case camui::IntentKind::SetMicOpen:
			host->source.mic_open = it.value > 0.5f;
			break;
		case camui::IntentKind::SelectMic:
			c.select_mic = (int)it.value;
			host->source.mic_open = false;
			std::snprintf(b, sizeof(b), "ui: microphone %d chosen", c.select_mic);
			c.log.push_back(b);
			break;
		case camui::IntentKind::SelectSource:
			c.select_source = (int)it.value;
			c.clear_hold = true;
			host->depth_plane = camui::DepthPlaneMode::FollowSubject;
			host->depth_plane_m = 0;
			std::snprintf(b, sizeof(b), "ui: camera %d chosen", c.select_source);
			c.log.push_back(b);
			break;
		case camui::IntentKind::SetSourceLayout:
			c.source_layout = (int)it.value;
			c.log.push_back(c.source_layout == 1   ? "ui: layout: half side by side"
			                : c.source_layout == 2 ? "ui: layout: full side by side"
			                                       : "ui: layout: automatic");
			break;
		case camui::IntentKind::SetSwapEyes:
			c.swap_eyes = it.value > 0.5f ? 1 : 0;
			c.log.push_back(c.swap_eyes == 1 ? "ui: eyes swapped" : "ui: eyes as delivered");
			break;
		case camui::IntentKind::RescanSources:
			c.rescan_sources = true;
			c.log.push_back("ui: look for cameras again");
			break;
		default:
			std::snprintf(b, sizeof(b), "ui: intent %d (value %.3f, phase %d): not handled on this screen",
			              (int)it.kind, it.value, (int)it.phase);
			c.log.push_back(b);
			break;
		}
	}
	return c;
}

} // namespace dxrcam
