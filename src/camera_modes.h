// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which capture mode the viewfinder streams (XR_DXR_stereo_camera v8
 *         §5.5). Pure; host-tested.
 *
 * The rule: the largest STREAM mode whose eye is at most 1920 wide and at
 * least as tall as 16:10 of its width (the full 4:3 sensor where there is one:
 * stills and the 4:3 video crop come from the same pixels), else the largest
 * STREAM mode at most 1920 wide, else the narrowest STREAM mode. 1920 is what
 * the CPU transport and one GPU rectification pass carry at the sensor's rate
 * (docs/STAGE0.md: 1920x1440 holds 29.80 fps per lens). A mode whose
 * maxFrameRate is 0 has an UNKNOWN rate (the runtime has not run it yet): it
 * is a candidate; a mode with a known rate below @p min_rate is not.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

struct ModeDesc
{
	uint32_t w = 0, h = 0;    //!< per eye
	float max_rate = 0;       //!< Hz; 0 = unknown
	bool is_default = false;  //!< XR_STEREO_CAMERA_MODE_DEFAULT_BIT_DXR
	bool stream = false;      //!< STREAM_BIT
	bool still = false;       //!< STILL_BIT
};

struct ModeChoice
{
	bool found = false;   //!< a STREAM mode was chosen
	ModeDesc mode;        //!< the chosen mode
	bool chain = false;   //!< ask for it explicitly (false: it is the default; absent = default)
	std::string why;      //!< one line for the log
};

ModeChoice
choose_stream_mode(const std::vector<ModeDesc> &modes, uint32_t max_w = 1920, float min_rate = 24.0f);

//! "1920x1440 per eye 29.8 Hz DEFAULT STREAM STILL" (rate "?" when unknown).
std::string
describe(const ModeDesc &m);

} // namespace dxrcam
