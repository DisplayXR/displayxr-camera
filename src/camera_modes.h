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

/*!
 * Every mode worth trying, best first, ENDING with the default mode: the
 * choice above, then the choice among what is left, and so on. A mode in
 * @p refused (the runtime refused it with XR_ERROR_STEREO_CAMERA_BUSY_DXR or
 * ended its stream with SOURCE_BUSY: another client streaming an
 * incompatible aspect, a tracking-shared source, spec §5.5) is left out.
 * The default (absent mode info) is always last, even if no mode is listed.
 */
std::vector<ModeDesc>
rank_stream_modes(const std::vector<ModeDesc> &modes,
                  const std::vector<ModeDesc> &refused,
                  const ModeDesc &default_mode,
                  uint32_t max_w = 1920,
                  float min_rate = 24.0f);

/*!
 * Which frames a camera can give the app (CLAUDE.md: never show RAW frames as
 * if rectified). A camera is usable only if the app can rectify it itself
 * (spec v8, calibrated, not natively rectified, and the app's rectifier
 * accepted the RAW calibration) or the runtime can (RECTIFIABLE).
 */
enum class CameraPath : uint32_t
{
	Raw,       //!< RAW frames + the app's rectification
	Rectified, //!< the runtime's RECTIFIED stream
	Unusable,  //!< neither: not offered
};

struct PathFacts
{
	bool v8 = false;
	bool force_rectified = false; //!< debug.dxrcam.path=rectified
	bool calibrated = false;      //!< XR_STEREO_CAMERA_CALIBRATED_BIT_DXR
	bool natively_rectified = false;
	bool rectifiable = false;     //!< XR_STEREO_CAMERA_RECTIFIABLE_BIT_DXR (v7+)
};

//! Whether the RAW path is worth trying (then read the RAW calibration).
bool
raw_path_possible(const PathFacts &f);

//! @p app_accepts: the RAW calibration was read and the app's rectifier took it.
CameraPath
choose_camera_path(const PathFacts &f, bool app_accepts);

//! A frame may be shown / measured only if it is rectified already, or the
//! app has the rectification of exactly its pixels.
inline bool
frame_displayable(bool frame_is_raw, bool have_rectification)
{
	return !frame_is_raw || have_rectification;
}

//! "1920x1440 per eye 29.8 Hz DEFAULT STREAM STILL" (rate "?" when unknown).
std::string
describe(const ModeDesc &m);

} // namespace dxrcam
