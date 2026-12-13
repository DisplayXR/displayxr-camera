// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  camui's intents -> what the viewfinder does. Pure: it updates the
 *         host's UI choices and returns the commands for the camera and the
 *         convergence, which the render thread carries out. Host-tested.
 */

#pragma once

#include "camui_state.h"
#include "view_math.h"

#include "camui/camui.h"

#include <string>
#include <vector>

namespace dxrcam {

struct HostCommands
{
	bool converge_on_tap = false; //!< converge on (tap_u, tap_v) of the upright left eye and track it
	float tap_u = 0, tap_v = 0;
	bool automatic = false;      //!< back to automatic convergence
	bool flip = false;           //!< toggle the wanted camera
	bool want_front = false;     //!< "Use front camera" (the warning card)
	bool card_action = false;    //!< the camera card's button (CameraStream::card_action decides what)
	int hold = -1;               //!< 1 = hold the depth plane, 0 = follow, -1 = unchanged
	bool clear_hold = false;     //!< the camera changes: a held plane is in the other camera's units
	int focus_mode = -1;         //!< (int)FocusMode to switch to, -1 = unchanged
	bool focus_distance = false; //!< the manual focus slider moved
	float focus_m = 0;           //!< ... to this (metres, INFINITY at the end)
	bool focus_final = false;    //!< ... and the drag ended (or was cancelled back to focus_m)
	bool exposure = false;       //!< the EV slider moved
	float ev = 0;
	bool exposure_final = false; //!< ... and the drag ended (send now, whatever the rate limit)
	bool focus_on_tap = false;   //!< a picture tap also focuses (and meters) there: tap_u, tap_v
	bool shutter = false;        //!< take a still (Photo) / start or stop recording (Video): the mode is host->mode
	bool pause_resume = false;   //!< recording: pause or resume
	bool open_review = false;    //!< the thumbnail was tapped (the Review screen is the next stage)
	bool sizes_changed = false;  //!< host->sizes changed (Pro panel): save them; apply the video size
	// The camera picker (the desktop app).
	int select_source = -1;      //!< open this camera of host->source.items
	int source_layout = -1;      //!< 0 automatic, 1 half, 2 full side by side
	int swap_eyes = -1;          //!< 0 / 1
	bool rescan_sources = false; //!< look for cameras again
	int select_mic = -1;         //!< use this microphone of host->source.mics
	std::vector<std::string> log; //!< one line per intent (WARN: user actions are rare)
};

/*!
 * @param view    the frame's view parameters (tap aiming)
 * @param picture the UI's picture rect as canvas fractions (camui normalises
 *                picture taps to it)
 */
HostCommands
apply_intents(const std::vector<camui::Intent> &intents,
              const ViewParams &view,
              const PictureRect &picture,
              HostUiState *host);

//! A picture tap (normalised to the picture rect) -> the canvas (0..1).
void
picture_to_canvas(const PictureRect &picture, float nx, float ny, float *cx, float *cy);

} // namespace dxrcam
