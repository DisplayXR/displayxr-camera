// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Geometry of what the capture stage WRITES (docs/FORMAT.md): which
 *         rectification a full-resolution still gets, the side-by-side layout
 *         of a video frame, where each stored pixel samples the rectified
 *         pair, the pinhole of the stored pixels, and the half turn that
 *         makes a pair upright. Pure; host-tested.
 *
 * Stored pixels are rectified, UNCONVERGED and upright (FORMAT.md §0). The
 * tablet runs in landscape either way up (sensorLandscape): when the frame
 * needs a half turn to be upright, the whole side-by-side frame turns, which
 * swaps the lenses (the one on the camera's left is then on the viewer's
 * right, view_math.h). A quarter turn has no stereo pair and is not written.
 *
 * Coordinates: pixel centres at integers (as stereo_rectify.h).
 */

#pragma once

#include "camera_types.h"
#include "stereo_rectify.h"

#include <cstdint>
#include <string>

namespace dxrcam {

//! A rectified pinhole, both eyes (one focal length per axis, one principal point).
struct Pinhole
{
	bool valid = false;
	uint32_t w = 0, h = 0; //!< per eye, the image these numbers describe
	double fx = 0, fy = 0, cx = 0, cy = 0;
};

/*!
 * The rectification of a full-resolution still (@p still_raw: the RAW
 * calibration chained to the still, @p w x @p h per eye), made to match the
 * viewfinder's @p view (what the user saw): the SAME rotations and the same
 * vertical refinement in force, the same field of view, its pinhole carried
 * to the still's size about the image centre (XR_DXR_stereo_camera §5.5),
 * the still's own lens numbers.
 *
 * When that would leave a black border (a still whose aspect differs from the
 * stream's), the still's own widest field is computed instead with the same
 * rotations and vertical refinement (compute_rectification). @p how says
 * which, for the log.
 */
bool
still_rectification(const Rectification &view,
                    const RawCalibration &still_raw,
                    uint32_t w,
                    uint32_t h,
                    Rectification *out,
                    std::string *how);

//! A Rectification that maps an already rectified pair onto itself (the
//! runtime's RECTIFIED frames): pinhole of @p rc, no distortion, identity
//! rotations; carried to @p w x @p h.
Rectification
identity_rectification(const RectifiedCalibration &rc, uint32_t w, uint32_t h);

//! The same pair seen after a half turn of the whole side-by-side frame: eyes
//! swapped, each turned 180 degrees (lens numbers, rotations, extrinsics and
//! the vertical refinement in the turned frame). rect_to_raw of the result at
//! (e, u, v) is the turned raw pixel of the input's rect_to_raw at
//! (1 - e, W - 1 - u, H - 1 - v).
Rectification
rectification_turned_180(const Rectification &r);
RawCalibration
raw_calibration_turned_180(const RawCalibration &c);

//! Video encoder limits (FORMAT.md §3.1: HEVC, full side-by-side).
struct VideoLimits
{
	uint32_t max_w = 8192;            //!< the encoder's widest frame
	uint32_t max_h = 4320;
	uint64_t max_pixels = 8912896ull; //!< HEVC level 5.x luma picture size
	uint32_t align = 2;               //!< every dimension a multiple of this (4:2:0 needs 2)
};

//! Where the eyes go in a stored side-by-side image.
struct SbsLayout
{
	bool valid = false;
	uint32_t width = 0, height = 0; //!< the stored frame (2 * eye_w x eye_h)
	uint32_t eye_w = 0, eye_h = 0;  //!< one stored eye
	bool scaled = false;            //!< smaller than the rectified eye (limits)
};

//! Full resolution when the encoder takes it, else the largest aligned size
//! that fits, keeping the eye's aspect to within the alignment.
SbsLayout
choose_sbs_layout(uint32_t eye_w, uint32_t eye_h, const VideoLimits &lim);

/*!
 * How a stored eye samples the rectified pair: stored pixel (u, v) of stored
 * eye e reads rectified pixel (ax * u + bx, ay * v + by) of rectified eye
 * src_eye. Scale about pixel centres; a half turn swaps the eyes and turns
 * each one.
 */
struct EyeMap
{
	uint32_t src_eye = 0;
	float ax = 1, bx = 0, ay = 1, by = 0;
};

EyeMap
stored_eye_map(uint32_t stored_eye, uint32_t out_w, uint32_t out_h, uint32_t rect_w, uint32_t rect_h, bool turn180);

//! The pinhole of the stored pixels (what FORMAT.md's FocalFrac / CxFrac /
//! CyFrac and the rectified calibration describe), from the rectification's
//! own (@p r at its size) after the same scale and half turn.
Pinhole
stored_pinhole(const Rectification &r, uint32_t out_w, uint32_t out_h, bool turn180);

//! True when @p rotation_cw (view_math.h upright_rotation) can be stored as a
//! stereo pair (0 or 180), and whether it needs the half turn.
inline bool
storable_rotation(uint32_t rotation_cw, bool *turn180)
{
	*turn180 = rotation_cw == 180;
	return rotation_cw == 0 || rotation_cw == 180;
}

} // namespace dxrcam
