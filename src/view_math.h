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

/*!
 * The frame orientation to work with (XrStereoCameraOrientationDXR semantics:
 * the clockwise turn that makes the frame upright in the device's NATURAL
 * orientation, 0/90/180/270). The runtime's value when it reports one
 * (@p reported_deg >= 0, snapped to a quarter turn).
 *
 * Unknown (a spec 7 runtime, or a source that did not say): one EYE's long
 * axis follows the device's long axis (the Android CDD rule for a camera's
 * long edge, applied to the eye, not to the side-by-side frame). An eye whose
 * shape matches the natural screen's (portrait eye on a portrait-natural
 * device, landscape eye on a landscape-natural one) is taken as upright, 0;
 * otherwise a quarter turn, rear 90 / front 270 (the common sensor mountings).
 * A square or unknown eye counts as matching (0).
 *
 * Measured (docs/DESIGN.md "Screen topology"): a portrait-natural phone whose
 * runtime delivers 720x1280 eyes with an unknown orientation delivers them
 * upright in portrait, disparity along the frame's x: 0. A portrait-natural
 * device delivering landscape eyes (the tablet, were its runtime not to say):
 * a quarter turn, as before this rule. (The tablet's runtime reports rear 90 /
 * front 270, which this function returns as they are.)
 */
int32_t
effective_frame_orientation(int32_t reported_deg, uint32_t eye_w, uint32_t eye_h, Facing facing, bool natural_portrait);

//! Clockwise turn (0/90/180/270) that makes the source frame upright on the
//! screen as the device is held now.
//! @param frame_orientation_deg XrStereoCameraOrientationDXR (Camera2
//!        SENSOR_ORIENTATION semantics), or a negative value when unknown
//!        (then effective_frame_orientation() decides from the eye's shape).
//! @param display_rotation      Surface.ROTATION_* (0..3), counter-clockwise
//!        turn of the device from its natural orientation.
//! @param natural_portrait      the device's natural orientation is portrait.
//! @param eye_w, eye_h          one eye of the frame, pixels (unknown orientation only).
uint32_t
upright_rotation(int32_t frame_orientation_deg,
                 uint32_t display_rotation,
                 Facing facing,
                 bool natural_portrait,
                 uint32_t eye_w,
                 uint32_t eye_h);

//! The two screen orientation classes an activity can ask for (either way up).
enum class ScreenClass : uint32_t
{
	Landscape = 0,
	Portrait = 1,
};

//! The class the screen is in at @p display_rotation (Surface.ROTATION_*).
ScreenClass
screen_class_of(uint32_t display_rotation, bool natural_portrait);

/*!
 * The screen topology rule: the orientation class in which a stereo pair's
 * baseline is HORIZONTAL on the screen, so the preview is stereo.
 *
 * A rectified frame has its disparity along the frame's x axis. Turned by
 * @p frame_orientation_deg (effective_frame_orientation()) into the device's
 * natural orientation, that axis is the natural x axis for 0/180 and the
 * natural y axis for 90/270. The natural x axis is horizontal in the natural
 * class (display rotations 0 and 2), the natural y axis in the other one.
 * Equivalently: the class whose display rotations give upright_rotation()
 * 0 or 180 (never a quarter turn, which has no stereo).
 */
ScreenClass
stereo_screen_class(int32_t frame_orientation_deg, bool natural_portrait);

//! One displayed eye's sampling: half_uv = (a0*x + a1*y + a2, a3*x + a4*y + a5)
//! for tile UV (x, y); outside [0,1]^2 = black (an uncovered edge), and so is
//! a tile point further than clip[] from clip_c (|x - clip_c[0]| > clip[0]
//! or |y - clip_c[1]| > clip[1]; centre 0.5 and 0.5 = the whole tile). clip_c
//! is the centre of the picture's area (ViewParams::area), so the clip also
//! keeps the picture inside an area that is not the whole canvas. The clip is
//! the SAME in both eyes: what it blacks out is black for both, on the glass.
struct EyeSampling
{
	float a[6];
	uint32_t source_half; //!< 0 = the left half of the SBS frame, 1 = the right half
	float clip[2] = {0.5f, 0.5f};   //!< half extents, tile units
	float clip_c[2] = {0.5f, 0.5f}; //!< centre, tile units
};

/*!
 * The common window (Review: docs/DESIGN.md "Review's common window"; the
 * viewfinder: kViewfinderEdgeCrop below).
 *
 * Showing convergence c moves the two views against each other by |c| of an
 * eye's width (each by |c|/2, opposite ways), so at each side of the picture
 * a strip |c| wide has picture in ONE eye only and black in the other: on a
 * 3D display, a doubled black bar. The region where BOTH eyes have picture is
 * 1 - |c| of the eye's width. With an edge
 * crop w the picture is enlarged by 1 / (1 - w) about its centre inside the
 * same on-screen rectangle (w cut from the width and from the height, so the
 * shape is kept); at w = |c| both eyes fill exactly that rectangle with the
 * common region and the frame's edges are on the glass for both.
 *
 * kEdgeCropMax is the largest crop w: at most 15 % of the width and height is
 * cropped (the picture is then 1 / 0.85 = 17.6 % larger). Past it (|c| > w) the frame is
 * narrowed instead, by the same amount in both eyes (EyeSampling::clip), so
 * what is left over is a slightly narrower picture with black on the glass,
 * never a strip seen by one eye.
 */
constexpr float kEdgeCropMax = 0.15f;

/*!
 * The viewfinder's common window (docs/DESIGN.md "The viewfinder's edge crop").
 *
 * The viewfinder's convergence moves all the time (the auto rule, a tap), so
 * its window cannot follow c frame by frame: the picture's size would pulse.
 * It is FIXED instead, sized for the convergence the app usually applies. The
 * rule's c is fx B / (W Z) for a subject at Z: about 0.014 m / Z on a 15 mm
 * phone pair and 0.036 m / Z on a 45 mm tablet pair (DESIGN.md: d = 0.2 at
 * 7 cm / 18 cm), i.e. 0.01 - 0.05 eye widths for what people frame (a phone
 * at 0.3 - 1.4 m, the tablet's rear pair at 0.7 - 3.6 m), inside the filter's
 * range kConvMin .. kConvMax (-0.05 .. 0.30). 0.04 covers |c| up to 0.04 (a
 * subject at 35 cm or farther on the phone, 90 cm on the tablet's rear pair)
 * for a 1 / 0.96 = 4.2 % enlargement. A larger |c| narrows the frame for the
 * excess, the same in both eyes, without changing the enlargement (no strip
 * seen by one eye, ever). Display only: photos and clips keep the full frame.
 */
constexpr float kViewfinderEdgeCrop = 0.04f;

//! The edge crop w for a shown convergence @p c: |c|, at most kEdgeCropMax.
float
edge_crop_for(float c);

//! A rectangle of the canvas, as fractions of it (y down).
struct CanvasRect
{
	float x = 0, y = 0, w = 1, h = 1;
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
	//! The common window (above): the |c| the window is sized to cover,
	//! edge_crop_for() in Review, kViewfinderEdgeCrop in the viewfinder
	//! (view_for_stream()). Negative = off: the picture is drawn as it is and
	//! a convergence shift uncovers a one-eye strip at each side. The
	//! enlargement applied is that value, less what a fill crop already hides
	//! at the sides (an eye wider than the canvas: its spare width covers the
	//! shift first), so the two never add up; a |c| larger than it narrows the
	//! frame for the excess. Display only; ignored after a quarter turn (no
	//! stereo, no shift).
	float edge_crop = -1.0f;
	//! The part of the canvas the picture is laid out in (fill or fit happens
	//! inside it; the rest of the canvas is black). The whole canvas by
	//! default. The viewfinder's whole-picture framing puts the picture beside
	//! the controls with it (picture_frame.h). @c canvas_aspect stays the
	//! whole canvas's.
	CanvasRect area;
};

struct ViewMapping
{
	EyeSampling eye[2];   //!< displayed left, displayed right
	bool stereo = true;   //!< false: the turned pair is stacked (90/270), both eyes show one lens
	float upright_w = 0;  //!< upright eye size, pixels
	float upright_h = 0;
	float visible_u = 1;  //!< fraction of the upright eye width the picture's area shows (fill + centre crop; > 1 with fit), the edge crop included
	float visible_v = 1;  //!< same, height
	float edge_crop = 0;  //!< the enlargement applied, as w of 1 / (1 - w) (0 when off or covered by spare width)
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
 * The viewfinder's view parameters for a frame that shows pixels of stream
 * @p id, sized @p eye_w x @p eye_h: the turn and the selfie mirror come from
 * that stream, never from the camera the user asked for meanwhile (a flip).
 * @p convergence must belong to the same stream (Convergence::value_for_stream).
 * The edge crop is the viewfinder's fixed kViewfinderEdgeCrop.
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
