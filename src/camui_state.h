// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The viewfinder's UiInputs + the host's own UI choices -> camui::State.
 *         Pure; host-tested.
 */

#pragma once

#include "ui_inputs.h"

#include "camui/camui.h"

#include <string>

namespace dxrcam {

//! What the host keeps for the UI between frames (set by intents).
struct HostUiState
{
	camui::Mode mode = camui::Mode::Photo;
	bool pro_open = false;
	bool grid = false;
	camui::DepthPlaneMode depth_plane = camui::DepthPlaneMode::FollowSubject;
	float depth_plane_m = 0; //!< the held plane's distance (0 = unknown)
	bool depth_guide = true;
	bool keep_originals = false;
	float ev = 0;            //!< exposure compensation the user set
	bool focus_dragging = false;
	float focus_drag_m = 0;  //!< the slider's value while dragging (before the lens reports it)
	//! The size chip as the host words it, in place of "W x H per eye" (empty: that one).
	//! The desktop app names the camera's frame: one eye of it may have been stretched.
	std::string capture_text;
	// Capture (the capture stage sets these every frame from its own state).
	camui::RecState rec = camui::RecState::Idle;
	double rec_elapsed_s = 0;
	double clip_target_s = 0;     //!< the gallery clip length mark (0 = none)
	bool thumbnail = false;       //!< a last-capture image is bound to kSlotThumbnail
	float thumbnail_aspect = 1.0f;
	uint32_t thumbnail_serial = 0; //!< bumped for every new capture's thumbnail (it pops once)
	float shutter_veil = 0;       //!< the shutter blink's opacity this frame (shutter_blink.h)
	std::string notice;           //!< a one-line notice in the hint pill (empty = none)
	CaptureSettings sizes;        //!< the photo / video sizes and the picture shape the user chose (persisted, capture_settings.h)
	// The picture shape's geometry (the frame loop sets these every frame).
	uint32_t canvas_w = 0, canvas_h = 0; //!< the window the viewfinder fills, pixels (0 = unknown)
	bool framed = false;                 //!< the whole picture is shown inside @c frame (the Whole shape, Photo mode)
	CanvasRect frame;                    //!< whole_picture_frame(), fractions of the canvas
	// The desktop app (the defaults are the phone app's UI, unchanged).
	camui::SourceState source;           //!< the camera picker (the camera chip is a button when available)
	bool can_pause = true;               //!< recording: a pause and a photo button beside the stop button
	bool can_record = true;              //!< false: no recorder in this build, no PHOTO / VIDEO switch
	bool show_keep_originals = true;
	bool hide_exposure_without_ev = false; //!< leave the exposure row out when the camera has no EV control
};

//! FORMAT/DESIGN: the DisplayXR Gallery takes clips up to this long; the
//! recording progress line marks it.
constexpr double kGalleryClipSeconds = 10.5;

//! The UI's picture rect as fractions of the canvas (x, y, w, h).
struct PictureRect
{
	float x = 0, y = 0, w = 1, h = 1;
};

camui::State
to_camui_state(const UiInputs &in, const HostUiState &host, const PictureRect &picture);

} // namespace dxrcam
