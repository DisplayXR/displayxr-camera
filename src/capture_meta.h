// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the app knows at capture time -> the file's metadata
 *         (docs/FORMAT.md, written by dxrmedia). Pure; host-tested.
 *
 * Every disparity here is already in the FILE sign (d = x_left - x_right,
 * fraction of one upright eye's width): the app converts once, in
 * convergence.h, at the wrapper around the vendored rule. Nothing in this file
 * converts a sign.
 *
 * Unknown values stay absent (FORMAT.md §0): no focus distance from a lens
 * whose focus is UNCALIBRATED or at infinity, no exposure the runtime did not
 * report, no lens focal length / f-number (the extension does not carry them).
 */

#pragma once

#include "camera_types.h"
#include "capture_geometry.h"
#include "stereo_rectify.h"

#include "dxrmedia/metadata.h"
#include "dxrmedia/video.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

//! Wall-clock time of a capture: UTC seconds + the local offset then.
struct WallTime
{
	int64_t unix_s = 0;
	int32_t utc_offset_min = 0;
};

//! @p name with "_<n>" before its suffix ("_sbs.mp4" or the extension): a
//! second file of the same second; n = 0 returns @p name (FORMAT.md §1.1, §3.1).
std::string
name_variant(const std::string &name, uint32_t n);

//! Wall clock now (UTC + the device's local offset, from the C library's zone).
WallTime
wall_time_now();

//! "YYYY:MM:DD HH:MM:SS" (EXIF, local time).
std::string
exif_datetime(const WallTime &t);
//! "+HH:MM" / "-HH:MM".
std::string
exif_offset(const WallTime &t);
//! FORMAT.md §1.1 / §3.1: DXR_YYYYMMDD_HHMMSS.jpg, DXR_YYYYMMDD_HHMMSS_sbs.mp4;
//! @p n > 0 appends "_<n>" before the suffix (a second capture in the same second).
std::string
capture_file_name(const WallTime &t, bool video, uint32_t n = 0);

//! The convergence the viewer saw at that moment (convergence.h, file sign).
struct ConvergenceSnapshot
{
	bool valid = false;
	float c = 0;                //!< the FILTERED value the preview applied
	uint8_t source = 0;         //!< 0 auto, 1 tap, 2 manual (Hold, manual focus)
	bool range_valid = false;   //!< a confident estimate of the scene's range
	float near_d = 0, far_d = 0; //!< p95 nearest, farthest (file sign)
	bool scene_cut = false;
};

//! Everything a still or a clip's static metadata is made from.
struct CaptureFacts
{
	// EXIF
	std::string make, model, software;
	WallTime time;
	// The camera
	bool front = false;
	bool external = false;       //!< a camera plugged into the computer: neither front nor rear
	//! The two pictures are known to be rectified (rows aligned, parallel). True
	//! for everything the runtime delivers; an external camera without a
	//! calibration claims nothing.
	bool rectified = true;
	std::string camera_name;     //!< the runtime's displayName
	// The stored pixels
	uint32_t eye_w = 0, eye_h = 0;
	Pinhole stored;              //!< of the stored pixels (stored_pinhole)
	double baseline_mm = 0;
	bool turn180 = false;        //!< the pair was turned upright (eyes swapped)
	// Calibration: the rectification applied, in the STORED orientation
	// (rectification_turned_180 already applied when turn180), and the RAW one
	// it came from (same orientation); either may be null.
	const Rectification *rect = nullptr;
	const RawCalibration *raw = nullptr;
	uint32_t calibration_generation = 0;
	uint32_t calibration_source = 0; //!< XrStereoCameraCalibrationSourceDXR of that calibration (0 = unknown)
	// Capture state
	ConvergenceSnapshot conv;
	CaptureResult result;        //!< already in stored orientation (eye times swapped when turned)
	uint32_t focus_calibration = 1; //!< XrStereoCameraFocusCalibrationDXR: 0 = units are not dioptres
	// Where the pixels came from
	std::string pixel_source;    //!< "still" | "stream"
	int lossy = -1;              //!< 1 / 0 / -1 unknown
};

/*!
 * The convergence snapshot carried to another image of the same pair
 * (review #9): every disparity times @p k = disparity_scale(measured-on,
 * stored). @p k <= 0 (a focal fraction unknown) makes it unknown: absent in
 * the file, never a number of another geometry.
 */
ConvergenceSnapshot
rescaled(const ConvergenceSnapshot &c, double k);

//! The disparity c as a distance from the camera (mm): Z = fx * B / (c * W).
//! False for c <= 0 (infinity) or no pinhole.
bool
distance_mm_of(float c, const Pinhole &p, double baseline_mm, double *mm);

//! FORMAT.md §1.3 dxr:CalibrationSource (and §1.5 "source") of a calibration the runtime
//! reported: XrStereoCameraCalibrationSourceDXR 1 FACTORY -> "factory", 2 MEASURED ->
//! "measured", anything else (UNKNOWN, a runtime before spec v8) -> "unknown". An
//! uncalibrated pair is "none", decided by the caller.
const char *
calibration_source_name(uint32_t xr_source);

//! FORMAT.md §1.5 from the rectification + RAW calibration (stored orientation).
dxrmedia::Calibration
calibration_of(const CaptureFacts &f);

dxrmedia::StereoMeta
stereo_meta_of(const CaptureFacts &f);

dxrmedia::StillMeta
still_meta_of(const CaptureFacts &f);

//! One timed-metadata sample (FORMAT.md §3.3).
dxrmedia::FrameMeta
frame_meta_of(const ConvergenceSnapshot &conv,
              const CaptureResult &result,
              uint32_t focus_calibration,
              const Pinhole &stored,
              double baseline_mm);

//! FORMAT.md §3.2: dxr:Convergence of a clip = the median of its samples'
//! valid convergences; false when there is none.
bool
clip_median(std::vector<float> values, float *out);

//! Swap the per-eye capture times of a turned pair (stored left = lens right).
CaptureResult
result_turned_180(const CaptureResult &r);

} // namespace dxrcam
