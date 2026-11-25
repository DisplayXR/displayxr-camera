// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Pure geometry of the viewfinder: which source half and which UV
 *         mapping each displayed eye samples, given how the camera frame is
 *         turned, how the device is held, the fill policy, a selfie mirror and
 *         the convergence shift. No graphics API; host-tested.
 *
 * Vocabulary.
 *  - SOURCE FRAME: the side-by-side pair as the stream delivers it, left lens
 *    in the left half (XR_DXR_stereo_camera §4). Its UV is (s, t), t down.
 *  - UPRIGHT EYES U0 / U1: the pair turned so that it is upright on the screen
 *    as the device is held now. U0 is the view for the viewer's LEFT eye. A
 *    180-degree turn swaps the lenses (the lens that was on the camera's left
 *    is now on the right), which is exactly what turning the whole SBS frame
 *    by 180 degrees does to its halves.
 *  - CONTENT UV (u, v): position inside an upright eye, 0..1, v down.
 *  - TILE UV: position inside the eye's tile of the swapchain, 0..1, v down.
 *
 * Disparity and convergence are in the file-format sign (docs/FORMAT.md §0):
 * d = x_left - x_right as a fraction of one eye's width, measured on U0/U1.
 * The preview shows convergence c by shifting the left view by -c/2 and the
 * right view by +c/2; a scene point at disparity d then lands at d - c on the
 * screen (0 = on the glass, > 0 = in front of it).
 */

#pragma once

#include <cstdint>

namespace dxrcam {

enum class Facing : uint32_t
{
	Rear = 0,
	Front = 1, //!< user-facing (selfie)
};

//! Which stream a frame belongs to, and the facts about that stream the
//! preview needs to draw it (they differ between cameras: a flip changes all of
//! them). Travels WITH the pixels, so a displayed frame never mixes one
//! camera's pixels with another camera's geometry.
struct StreamIdentity
{
	bool valid = false;
	uint64_t generation = 0;    //!< CameraStats::stream_generation of the stream that delivered it
	Facing facing = Facing::Rear;
	int32_t orientation_deg = -1; //!< XrStereoCameraOrientationDXR of that camera, -1 = unknown
};

//! Clockwise turn (0/90/180/270) that makes the source frame upright on the
//! screen as the device is held now.
//! @param frame_orientation_deg XrStereoCameraOrientationDXR (Camera2
//!        SENSOR_ORIENTATION semantics), or a negative value when unknown.
//! @param display_rotation      Surface.ROTATION_* (0..3), counter-clockwise
//!        turn of the device from its natural orientation.
//! @param natural_portrait      the device's natural orientation is portrait
//!        (only used when the frame orientation is unknown: the Android CDD
//!        rule that a camera's long edge follows the screen's long edge).
uint32_t
upright_rotation(int32_t frame_orientation_deg, uint32_t display_rotation, Facing facing, bool natural_portrait);

//! One displayed eye's sampling: half_uv = (a0*x + a1*y + a2, a3*x + a4*y + a5)
//! for tile UV (x, y); outside [0,1]^2 = black (an uncovered edge).
struct EyeSampling
{
	float a[6];
	uint32_t source_half; //!< 0 = the left half of the SBS frame, 1 = the right half
};

struct ViewParams
{
	uint32_t eye_w = 0, eye_h = 0;   //!< one half of the source frame, pixels
	uint32_t rotation_cw = 0;        //!< upright_rotation()
	float canvas_aspect = 16.0f / 9; //!< width / height of the window the tile fills
	bool mirror = false;             //!< selfie preview: flip each eye AND swap them
	float convergence = 0.0f;        //!< c, file sign, fraction of the upright eye width
	//! Review: the whole picture inside the canvas (letterbox / pillarbox, the
	//! uncovered edge black) instead of the viewfinder's fill + centre crop.
	//! visible_u / visible_v are then >= 1.
	bool fit = false;
};

struct ViewMapping
{
	EyeSampling eye[2];   //!< displayed left, displayed right
	bool stereo = true;   //!< false: the turned pair is stacked (90/270), both eyes show one lens
	float upright_w = 0;  //!< upright eye size, pixels
	float upright_h = 0;
	float visible_u = 1;  //!< fraction of the upright eye width the canvas shows (fill + centre crop; > 1 with fit)
	float visible_v = 1;  //!< same, height
};

//! The whole mapping for both displayed eyes.
ViewMapping
compute_view_mapping(const ViewParams &p);

//! Where a point of the canvas (0..1, y down) lies in the upright LEFT eye U0
//! (content UV), as U0 is SHOWN at that point (the displayed left eye, or the
//! displayed right eye when mirrored: a mirror shows U0 to the right eye).
//! Used to aim a tap; the convergence tracker measures on U0.
void
canvas_to_upright_left(const ViewParams &p, float cx, float cy, float *u, float *v);

//! The inverse of canvas_to_upright_left(): where a point of the upright left
//! eye (content UV) shows on the canvas (0..1, may fall outside when cropped).
void
upright_left_to_canvas(const ViewParams &p, float u, float v, float *cx, float *cy);

/*!
 * The view parameters for a frame that shows pixels of stream @p id, sized
 * @p eye_w x @p eye_h: the turn and the selfie mirror come from that stream,
 * never from the camera the user asked for meanwhile (a flip). @p convergence
 * must belong to the same stream (Convergence::value_for_stream).
 */
ViewParams
view_for_stream(const StreamIdentity &id,
                uint32_t eye_w,
                uint32_t eye_h,
                uint32_t display_rotation,
                bool natural_portrait,
                float canvas_aspect,
                float convergence);

//! Sample a mapping at tile UV (x, y): the source-frame UV (s, t) of the WHOLE
//! side-by-side frame, or false when the point is outside the picture.
bool
sample_source(const EyeSampling &e, float x, float y, float *s, float *t);

} // namespace dxrcam
