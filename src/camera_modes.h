// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which capture mode the viewfinder streams (XR_DXR_stereo_camera v8
 *         §5.5). Pure; host-tested.
 *
 * The rule (David, 2026-11-28: "all cams should be recording full width
 * always"): the LARGEST STREAM mode (per-eye area) the runtime lists for the
 * camera, for the viewfinder and for recording, on every camera, unless the
 * user chose Smooth (StreamSize below: the next smaller mode of the same field
 * of view). Never a smaller one by itself because of a measured frame rate,
 * the light or a width budget:
 * a mode's maxFrameRate (0 = unknown) only breaks a tie between two modes of
 * the same size. A mode is left for the next one only when it cannot be
 * opened at all (rank_stream_modes: refused, or its RAW calibration cannot be
 * rectified; the open loop logs which).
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
choose_stream_mode(const std::vector<ModeDesc> &modes);

/*!
 * The user's video / viewfinder size (Pro panel, persisted; capture_settings.h).
 * Full: the largest STREAM mode. Smooth: the next smaller STREAM mode of the
 * SAME field of view, for a higher frame rate in low light.
 */
enum class StreamSize : uint32_t
{
	Full = 0,
	Smooth = 1,
};

/*!
 * Never crop (David, 2026-11-28: "we never want to crop, always full width
 * left and right eyes"). Every mode of a camera has the same HORIZONTAL field
 * of view (spec v8 §5.5); a mode of another aspect is a vertical crop (or
 * extension) of it. So two sizes show the same field of view exactly when
 * their aspects are equal (within 0.5 %, for odd sizes such as 4208x3120).
 */
bool
same_field_of_view(uint32_t aw, uint32_t ah, uint32_t bw, uint32_t bh);
inline bool
same_field_of_view(const ModeDesc &a, const ModeDesc &b)
{
	return same_field_of_view(a.w, a.h, b.w, b.h);
}

//! Smooth: the largest STREAM mode of the largest one's field of view and a
//! smaller size; not found = no Smooth (the option is hidden).
ModeChoice
choose_smooth_mode(const std::vector<ModeDesc> &modes);

//! The mode @p size asks for: Full, or Smooth (Full when there is no Smooth).
ModeChoice
choose_stream_mode(const std::vector<ModeDesc> &modes, StreamSize size);

/*!
 * The Full photo: the largest STILL mode with the field of view of the
 * stream that is open (@p stream) and larger than it. Not found (no v8
 * stills, no larger still: the phone) = Full photo is not offered; Fast
 * (the stream frame) is the only photo size.
 */
ModeChoice
choose_still_mode(const std::vector<ModeDesc> &modes, const ModeDesc &stream);

/*!
 * Every mode worth trying, best first, ENDING with the default mode: the
 * mode @p size asks for, then the smaller modes of the same field of view
 * (largest first), then the larger ones (smallest first). A mode of another
 * field of view (a crop) is never in the list; the default is, last, as the
 * only way to stream at all (a v7 runtime; every mode refused), and the open
 * loop logs when it is a crop. The later ones are only for a mode that
 * cannot be opened. A mode in
 * @p refused (the runtime refused it with XR_ERROR_STEREO_CAMERA_BUSY_DXR or
 * ended its stream with SOURCE_BUSY: another client streaming an
 * incompatible aspect, a tracking-shared source, spec §5.5) is left out.
 * The default (absent mode info) is always last, even if no mode is listed.
 */
std::vector<ModeDesc>
rank_stream_modes(const std::vector<ModeDesc> &modes,
                  const std::vector<ModeDesc> &refused,
                  const ModeDesc &default_mode,
                  StreamSize size = StreamSize::Full);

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
