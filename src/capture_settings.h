// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The capture sizes the user chooses in the Pro panel (David,
 *         2026-11-28: "offer 2 options for pics (and videos?) for resolution
 *         to trade off speed and resolution; we never want to crop, always
 *         full width left and right eyes"), kept across launches, and the
 *         size the NEXT photo or clip will have (the capture chip). Pure but
 *         for load / save; host-tested.
 *
 *  - Photo Full: the runtime's full still (camera_modes.h choose_still_mode,
 *    4096x3072 per eye on the tablet's rear pair; a few seconds). Photo Fast:
 *    the stream frame on screen at the stream's size, saved at once. Default
 *    Fast. Offered only when the camera has a Full still (else Fast only).
 *  - Video Full: the largest stream mode. Video Smooth: the next smaller one
 *    of the same field of view (more frames per second in low light).
 *    Default Full. Offered only when there is a Smooth mode.
 * Every size option is the full field of view, both eyes full width
 * (camera_modes.h same_field_of_view).
 *
 * The picture shape (the rail's shape button; phone-camera convention): what
 * is saved is what the viewfinder framed.
 *  - Whole (default): the camera's whole picture (4:3 on the tablet), shown
 *    whole in the viewfinder beside the controls; nothing is cut.
 *  - Fill: the picture fills the screen (16:10 on the tablet) and the photo
 *    is cut to exactly that part, the same window on both eyes
 *    (capture_geometry.h aspect_window; 4096x2560 from 4096x3072).
 * A clip always fills the screen and is cut to it, in both settings: in Video
 * mode the viewfinder fills whatever the shape.
 */

#pragma once

#include "camera_modes.h"
#include "view_math.h"

#include <cstdint>
#include <string>

namespace dxrcam {

enum class PhotoSize : uint32_t
{
	Full = 0,
	Fast = 1,
};

enum class PictureShape : uint32_t
{
	Whole = 0, //!< the camera's whole picture
	Fill = 1,  //!< the part that fills the screen
};

struct CaptureSettings
{
	PhotoSize photo = PhotoSize::Fast;
	StreamSize video = StreamSize::Full;
	PictureShape shape = PictureShape::Whole;
	bool
	operator==(const CaptureSettings &o) const
	{
		return photo == o.photo && video == o.video && shape == o.shape;
	}
	bool
	operator!=(const CaptureSettings &o) const
	{
		return !(*this == o);
	}
};

//! "photo=fast\nvideo=full\nshape=whole\n". Unknown keys / values are ignored (the defaults stay).
std::string
format_settings(const CaptureSettings &s);
CaptureSettings
parse_settings(const std::string &text);

//! The file in the app's private directory; a missing / unreadable file = the defaults.
CaptureSettings
load_settings(const std::string &path);
bool
save_settings(const std::string &path, const CaptureSettings &s);

//! What the open camera offers (CameraStats full_mode / smooth_mode / still_mode, mode).
struct SizeOffer
{
	ModeDesc stream; //!< the open stream's mode
	ModeDesc full;   //!< video Full (w == 0: unknown)
	ModeDesc smooth; //!< video Smooth (w == 0: none, option hidden)
	ModeDesc still;  //!< photo Full (w == 0: none, option hidden)
};

//! The photo size that applies: Full only when the camera has a Full still.
PhotoSize
effective_photo_size(const CaptureSettings &s, const SizeOffer &o);

//! The viewfinder fills the screen (and the capture is cut to it): the Fill
//! shape, and Video mode whatever the shape (a clip always fills).
bool
viewfinder_fills(const CaptureSettings &s, bool photo_mode);

//! The shape (width / height) the next capture is cut to: the screen's
//! (@p canvas_aspect, the window the viewfinder fills) when the viewfinder
//! fills, else 0 = the whole picture.
double
capture_crop_aspect(const CaptureSettings &s, bool photo_mode, float canvas_aspect);

/*!
 * The per-eye size the next photo (@p photo_mode) or clip will have: the Full
 * still, or the stream's size, cut to @p crop_aspect when > 0
 * (capture_crop_aspect; aspect_window). 0 x 0 when nothing is known yet.
 * (A clip an encoder cannot take at that size is scaled, video_recorder.)
 */
void
next_capture_size(bool photo_mode, const CaptureSettings &s, const SizeOffer &o, uint32_t *w, uint32_t *h,
                  double crop_aspect = 0);

//! A shape's name for the shape button: "4:3", "16:10", "16:9", "3:4"...
//! (the common ratio within 1 %), else "1.85:1" / "1:1.85". "" for 0.
std::string
shape_label(double w, double h);

/*!
 * Where the camera's WHOLE picture is shown (the Whole shape): the largest
 * rect of shape @p content_aspect (the upright eye's width / height) inside
 * @p pic, the part of the canvas the controls leave free (the canvas minus the
 * rail), placed against the rail (@p rail_below: the rail is on the bottom
 * edge, else on the right) and centred the other way. Fractions of the canvas;
 * @p canvas_w x @p canvas_h are its pixels (the rect's edges are whole pixels:
 * the edge away from the rail is moved outwards, by less than one pixel).
 * Unknown sizes: @p pic itself.
 */
CanvasRect
whole_picture_frame(const CanvasRect &pic, uint32_t canvas_w, uint32_t canvas_h, float content_aspect, bool rail_below);

//! "4096 × 3072 per eye" (UTF-8); "" for 0 x 0.
std::string
format_per_eye(uint32_t w, uint32_t h);

} // namespace dxrcam
