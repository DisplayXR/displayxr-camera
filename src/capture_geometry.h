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
 * screen is in the class where the pair's baseline is horizontal, either way
 * up (view_math.h stereo_screen_class: landscape on the tablet, portrait on a
 * phone whose 720x1280 eyes are upright in portrait): when the frame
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
//! rotations; carried to @p w x @p h. It is always usable for SAMPLING; its
//! pinhole is a fact only when @p rc has one (@p pinhole_known): without a
//! calibration any focal length maps a pinhole onto itself, and the one used
//! here (w) is invented, never to be written to a file (FORMAT.md §0).
Rectification
identity_rectification(const RectifiedCalibration &rc, uint32_t w, uint32_t h, bool *pinhole_known = nullptr);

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

/*!
 * Which part of a rectified eye a stored eye shows, and how big: the stored
 * eye is the rectified window starting at (crop_x, crop_y) rectified pixels,
 * scaled by @c scale (the SAME on both axes: pixels stay square). A crop is
 * symmetric; it only removes the few rows / columns an alignment needs.
 */
struct StoredWindow
{
	uint32_t out_w = 0, out_h = 0; //!< one stored eye
	double scale = 1.0;
	double crop_x = 0, crop_y = 0; //!< rectified pixels left of / above the window
};

//! The whole rectified eye, unscaled (a still).
inline StoredWindow
full_window(uint32_t w, uint32_t h)
{
	StoredWindow s;
	s.out_w = w;
	s.out_h = h;
	return s;
}

/*!
 * The centred window of a @p w x @p h rectified eye that has the shape
 * @p aspect (width / height), unscaled: what a viewfinder that FILLS a window
 * of that shape shows of the eye (view_math.h: fill + centre crop), so a
 * capture stores what was framed. The eye is cut on one axis only, evenly on
 * both sides, and the SAME window is used for both eyes (the pair stays
 * aligned row for row, and a point at infinity keeps one x in both). The cut
 * dimension is the nearest multiple of @p align (4096x3072 at 16:10 is
 * 4096x2560). @p aspect <= 0, or a shape within one alignment step of the
 * eye's own: the whole eye (full_window).
 */
StoredWindow
aspect_window(uint32_t w, uint32_t h, double aspect, uint32_t align = 2);

//! Where the eyes go in a stored side-by-side image.
struct SbsLayout
{
	bool valid = false;
	uint32_t width = 0, height = 0; //!< the stored frame (2 * eye_w x eye_h)
	uint32_t eye_w = 0, eye_h = 0;  //!< one stored eye
	bool scaled = false;            //!< smaller than the rectified eye (limits)
	bool cropped = false;           //!< less than the whole rectified eye (a shape cut, alignment)
	StoredWindow window;            //!< the window of the rectified eye each stored eye shows
};

/*!
 * Full resolution when the encoder takes it; else ONE scale for both axes
 * that fits the limits. Each stored dimension is then a multiple of
 * lim.align; what that rounding leaves over is cropped symmetrically, never
 * stretched (square pixels; the crop shows in the stored pinhole's cx / cy).
 *
 * @p crop_aspect > 0 (width / height): the eye is first cut to that shape
 * (aspect_window: a clip stores what the filling viewfinder showed); the
 * scale and the alignment then apply to the cut eye.
 */
SbsLayout
choose_sbs_layout(uint32_t eye_w, uint32_t eye_h, const VideoLimits &lim, double crop_aspect = 0);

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
stored_eye_map(uint32_t stored_eye, const StoredWindow &win, bool turn180);

//! The pinhole of the stored pixels (what FORMAT.md's FocalFrac / CxFrac /
//! CyFrac and the rectified calibration describe), from the rectification's
//! own (@p r at its size) after the same window and half turn.
Pinhole
stored_pinhole(const Rectification &r, const StoredWindow &win, bool turn180);

/*!
 * The stored pixels' geometry as a capture writes it: from the app's
 * rectification (@p app_rect, the RAW path), else from the runtime's
 * rectified calibration (@p runtime_cal). Without either the pinhole and the
 * baseline are UNKNOWN (invalid / 0): the file then states none of them.
 */
struct StoredGeometry
{
	Pinhole stored;          //!< of the stored pixels (invalid: unknown)
	Pinhole source;          //!< of the rectified pair the convergence was measured on (invalid: unknown)
	double baseline_mm = 0;  //!< 0: unknown
	bool app_rectified = false;
};

StoredGeometry
stored_geometry(const Rectification *app_rect,
                const RectifiedCalibration &runtime_cal,
                uint32_t rect_w,
                uint32_t rect_h,
                const StoredWindow &win,
                bool turn180);

/*!
 * Disparities are fractions of ONE EYE'S WIDTH (FORMAT.md §0), so a value
 * measured on one rectified image means something else on another whose
 * focal fraction f / W differs (a still with its own field, a cropped video
 * eye): d_to = d_from * (f_to / W_to) / (f_from / W_from). 0 when either is unknown.
 */
double
disparity_scale(const Pinhole &from, const Pinhole &to);

/*!
 * The same for a stored window of ONE rectified image (a video eye, review 2
 * #7): a disparity of d rectified pixels is d * scale stored pixels, so the
 * fraction changes by scale * rect_w / out_w. It needs no pinhole: a pure
 * scale is exactly 1, a crop widens it.
 */
double
window_disparity_scale(const StoredWindow &win, uint32_t rect_w);

//! True when @p rotation_cw (view_math.h upright_rotation) can be stored as a
//! stereo pair (0 or 180), and whether it needs the half turn.
inline bool
storable_rotation(uint32_t rotation_cw, bool *turn180)
{
	*turn180 = rotation_cw == 180;
	return rotation_cw == 0 || rotation_cw == 180;
}

} // namespace dxrcam
