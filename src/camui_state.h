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
};

//! The UI's picture rect as fractions of the canvas (x, y, w, h).
struct PictureRect
{
	float x = 0, y = 0, w = 1, h = 1;
};

camui::State
to_camui_state(const UiInputs &in, const HostUiState &host, const PictureRect &picture);

} // namespace dxrcam
