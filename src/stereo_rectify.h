// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The app's own stereo rectification: RAW calibration of a pair ->
 *         the rectifying rotations and one common rectified pinhole, plus the
 *         exact per-pixel inverse mapping the GPU pass evaluates
 *         (shaders/rectify_map.glsl, compiled into the shaders AND into this
 *         file). Pure C++, no graphics API, host-tested.
 *
 * Conventions (XR_DXR_stereo_camera §4, OpenCV):
 *  - pixel centres at integer coordinates: the first pixel's centre is (0, 0),
 *    an image W wide has its centre at (W - 1) / 2;
 *  - intrinsics fx fy cx cy, zero skew; distortion coefficients in OpenCV
 *    order (RADTAN5 k1 k2 p1 p2 k3, RADTAN8 + k4 k5 k6 rational, KB4 k1..k4);
 *  - extrinsics x_right = R * x_left + T (OpenCV; T in millimetres). The
 *    extension hands out the RIGHT camera's pose in the LEFT camera's frame
 *    (`rightFromLeft`: orientation R^T, position -R^T T in metres);
 *    extrinsics_from_right_pose() converts.
 *
 * Geometry (Bouguet, the textbook method OpenCV's stereoRectify uses): each
 * eye is turned by half the relative rotation, then both by the rotation that
 * puts the baseline on +x. The output is a parallel pair: rows agree, and a
 * point at infinity has the same x in both eyes (one principal point, shared).
 *
 * The app's choices (documented in compute_rectification):
 *  - output size = input size per eye (the stream's mode);
 *  - square pixels, one focal length f for both eyes;
 *  - NO black borders: every output pixel of both eyes samples inside its raw
 *    image (verified on every border pixel);
 *  - within that, the WIDEST field: the largest rectangle of the output's
 *    aspect inscribed in both eyes' valid regions (OpenCV alpha = 0 takes a
 *    9-point inner box and a fixed centre, which throws away field);
 *  - the principal point at the image centre when the valid region allows;
 *    moved off-centre only when that keeps a measurably wider field (> 0.2 %).
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

enum class LensModel : uint32_t
{
	None = 0,    //!< XR_STEREO_CAMERA_DISTORTION_NONE_DXR
	Radtan5 = 1, //!< k1 k2 p1 p2 k3
	Radtan8 = 2, //!< k1 k2 p1 p2 k3 k4 k5 k6 (rational)
	Kb4 = 3,     //!< fisheye, k1..k4
};

struct Lens
{
	double fx = 0, fy = 0, cx = 0, cy = 0;
	LensModel model = LensModel::None;
	double k[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

//! The RAW calibration of a pair, as the runtime reported it for one mode.
/*!
 * The service's online vertical refinement (XR_DXR_stereo_camera §5.9), the
 * part the app applies. The correction lives in the service's rectified frame
 * (ray_rect = rot[e] * ray_raw, OpenCV R1 / R2 of the RAW calibration): there
 * the uncorrected right rows sit at y_L + D(y), D(y) = A + B y in normalised
 * coordinates (+y down); it is split symmetrically, the corrected output row
 * y of eye e sampling the uncorrected row y (1 + s_e B / 2) + s_e A / 2,
 * s_left = -1, s_right = +1, x unchanged.
 *
 * HOW THE APP APPLIES IT EXACTLY. Its own rectified frame differs from the
 * service's only by the pinhole that maps normalised coordinates to pixels
 * (f, cx, cy: a different field / principal point choice) IF it uses the same
 * rotations. So, when a correction is applied, the app takes the service's
 * rotations as its own (they equal its Bouguet ones to ~1e-10 rad, but the
 * correction is defined against THEM: §5.9 "uses these rotations instead of
 * its own") and applies the per-eye vertical affine in normalised coordinates,
 * before its own pinhole:
 *   output pixel (u, v) -> (x, y) = ((u - cx) / f, (v - cy) / f)
 *   -> y_src = y g_e + h_e,  g_e = 1 + s_e B / 2,  h_e = s_e A / 2
 *   -> raw ray = rot[e]^T (x, y_src, 1) -> lens model -> raw pixel.
 * In the app's pixels the corrected rows then agree: for a point at y_L in the
 * left eye the right eye's uncorrected y_R = y_L + A + B y_L, and the outputs
 * are y_out = (y_src - h_e) / g_e, which agree to second order in A, B. No
 * f / cx / cy rescaling is involved (normalised units are size-free; the
 * measured size / f are informational). Keeping its own rotations and
 * re-expressing D instead would need the homography rot_svc rot_app^T, which
 * is the identity here: same result, more arithmetic.
 */
struct VerticalCorrection
{
	bool valid = false;  //!< apply it (accepted by the caller's confidence rule)
	double A = 0, B = 0; //!< D(y) = A + B y, right minus left, normalised
	double rot[2][9] = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, {1, 0, 0, 0, 1, 0, 0, 0, 1}}; //!< the service's R1, R2
};

//! The angle between two rotations (row-major), radians.
double
rotation_angle_between(const double a[9], const double b[9]);

//! A unit quaternion (x y z w) -> row-major rotation matrix.
void
rotation_from_quat(const float q_xyzw[4], double R[9]);

struct RawCalibration
{
	bool valid = false;
	uint32_t width = 0, height = 0; //!< per-eye size the intrinsics describe
	Lens eye[2];
	double R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; //!< row-major, x_right = R x_left + T
	double T_mm[3] = {0, 0, 0};
	uint32_t generation = 0; //!< the frames' calibrationGeneration it came with
	VerticalCorrection vc;   //!< the service's refinement to apply (spec §5.9), if any
	uint32_t source = 0;     //!< XrStereoCameraCalibrationSourceDXR (spec v8; 0 = unknown)
};

//! The rectification the GPU pass applies (and the capture stage writes out).
struct Rectification
{
	bool valid = false;
	uint32_t width = 0, height = 0; //!< per eye, output = input
	Lens raw[2];                    //!< the raw intrinsics at the frame size (what the pass samples)
	double rot[2][9];               //!< rectified-from-raw rotation per eye (row-major; OpenCV R1, R2)
	double f = 0, cx = 0, cy = 0;   //!< the common rectified pinhole (both eyes)
	double baseline_mm = 0;         //!< |T|
	double t_rect[3] = {0, 0, 0};   //!< R2 * T (about (-baseline, 0, 0)), mm
	//! Normalised rectified coordinates of the output's centre (0, 0 = the
	//! principal point at the image centre) and the kept half-field tan(hfov/2).
	double centre_x = 0, centre_y = 0, half_w = 0, half_h = 0;
	double raw_hfov_deg = 0;  //!< left raw lens, full width, for the log
	double rect_hfov_deg = 0; //!< the output's horizontal field
	uint32_t generation = 0;  //!< RawCalibration::generation it was built from
	//! The vertical refinement applied (VerticalCorrection): the rotations are
	//! then the service's, and output row y of eye e samples y * vgain + vshift.
	bool corrected = false;
	double v_offset = 0, v_slope = 0; //!< A, B as applied (part of "the rectification applied")
	double vgain[2] = {1, 1}, vshift[2] = {0, 0};
	double rot_deviation_rad = 0;     //!< the service's rotations vs the app's own Bouguet ones
};

struct RectifyOptions
{
	//! Samples per output side when searching the inscribed rectangle (the
	//! final check is per pixel either way).
	uint32_t search_samples = 48;
	//! Move the principal point off-centre only for at least this much more field.
	double off_centre_gain = 0.002;
	//! Never further off-centre than this fraction of the image size.
	double max_pp_offset = 0.15;
	//! Refuse a rectified horizontal field wider than this (a pinhole's edge
	//! magnification is 1/cos^2 of the half angle: 4x at 120 degrees).
	double max_hfov_deg = 120.0;
	//! Refuse a rectified focal length below this fraction of the raw lens'
	//! smallest one (the picture's centre would lose that much resolution).
	double min_focal_ratio = 0.6;
};

//! Forward lens model: undistorted normalised (x, y) -> distorted normalised.
void
lens_distort(const Lens &l, double x, double y, double *xd, double *yd);

//! Inverse lens model: raw pixel -> undistorted normalised (iterative).
void
lens_undistort_pixel(const Lens &l, double u, double v, double *x, double *y);

//! Raw pixel -> unit ray in the lens' frame (valid past 90 degrees for KB4).
void
lens_undistort_ray(const Lens &l, double u, double v, double ray[3]);

//! Horizontal field of a raw lens across its principal row, degrees (from
//! rays: correct past 180 degrees total for a fisheye); 0 when the row's ends
//! lie past the fold of the lens model (no ray reaches them).
double
lens_hfov_deg(const Lens &l, uint32_t width);

//! Intrinsics given at @p from_w x @p from_h, carried to @p to_w x @p to_h
//! with the same horizontal field and the principal point kept about the
//! centre (XR_DXR_stereo_camera §5.5, pixel-centre aware). Distortion is
//! unitless and unchanged.
Lens
lens_rescaled(const Lens &l, uint32_t from_w, uint32_t from_h, uint32_t to_w, uint32_t to_h);

//! The extension's `rightFromLeft` (right camera pose in the left frame:
//! quaternion x y z w, position in metres) -> OpenCV R (row-major), T (mm).
void
extrinsics_from_right_pose(const float q_xyzw[4], const float p_m[3], double R[9], double T_mm[3]);

/*!
 * Build the rectification of @p in for frames of @p frame_w x @p frame_h per
 * eye (the RAW numbers are rescaled when they describe another size).
 * @return false (with @p why) on a calibration the app does not rectify: no
 *         baseline, a non-positive focal length, a vertical pair, a reversed
 *         pair (right lens at -x), no valid region, or a lens too wide for a
 *         pinhole (RectifyOptions limits).
 */
bool
compute_rectification(const RawCalibration &in,
                      uint32_t frame_w,
                      uint32_t frame_h,
                      const RectifyOptions &opt,
                      Rectification *out,
                      std::string *why);

//! Rectified output pixel (u, v) of eye @p eye -> its raw source pixel. This is
//! exactly what shaders/rectify.frag computes. False when behind the camera.
bool
rect_to_raw(const Rectification &r, uint32_t eye, double u, double v, double *x, double *y);

//! Raw pixel of eye @p eye -> rectified output pixel. False when behind.
bool
raw_to_rect(const Rectification &r, uint32_t eye, double x, double y, double *u, double *v);

/*!
 * @p base with the vertical correction (A, B) instead of its own, keeping its
 * pinhole (f, cx, cy: the picture does not zoom when an estimate arrives),
 * when that still leaves no black border. @p base must already use the
 * service's rotations (compute_rectification with a valid correction).
 * @return false when the border check fails: rebuild with compute_rectification.
 */
bool
rectification_with_correction(const Rectification &base, double A, double B, Rectification *out, bool check = true);

//! How far apart two rectifications send the same output pixel (raw px, max
//! over a 5 x 5 grid of both eyes): "the same map" for a cached LUT.
double
max_map_difference_px(const Rectification &a, const Rectification &b);

//! True when every border pixel of both eyes' output samples inside its raw
//! image ([0, W-1] x [0, H-1]): the "no black border" invariant.
bool
rectification_border_valid(const Rectification &r);

/*!
 * The uniform block of shaders/rectify.frag (std140: vec4s only).
 * Per eye: raw (fx, fy, cx, cy), model + 8 coefficients, raw_from_rect
 * rotation (R^T) as three vec4 rows; shared: (f, cx, cy, eye width) and
 * (eye height, 0, 0, 0).
 */
struct RectifyUniforms
{
	float rect[4];          //!< f, cx, cy, eye width
	float size[4];          //!< eye height, 1 / (2 * eye width), 1 / eye height, unused
	struct Eye
	{
		float k[4];     //!< raw fx, fy, cx, cy
		float model[4]; //!< model, 0, 0, 0
		float d0[4];    //!< k1 k2 p1 p2 (KB4: k1 k2 k3 k4)
		float d1[4];    //!< k3 k4 k5 k6
		float rt0[4], rt1[4], rt2[4]; //!< raw_from_rect rows
	} eye[2];
};
static_assert(sizeof(RectifyUniforms) == 4 * 4 * (2 + 2 * 7), "std140 vec4 packing");

void
rectify_uniforms(const Rectification &r, RectifyUniforms *u);

//! The shader's arithmetic, in float, on the CPU: rectified pixel -> raw pixel
//! through @p u: shaders/rectify_map.glsl itself, compiled as C++ (one source
//! for the GPU and this reference, so they cannot drift). For the host tests.
bool
shader_reference_map(const RectifyUniforms &u, uint32_t eye, float rect_u, float rect_v, float *raw_x, float *raw_y);

/*!
 * A small rectified LUMA pair computed on the CPU from the RAW Y plane, for the
 * convergence measurement (the 256 x 24 grid needs no more): one bilinear tap
 * per output sample, at the full-resolution rectified pixel centre the sample
 * stands for, through the same rect_to_raw as the GPU pass. Built once per
 * Rectification (a few MB); applying it is ~0.6 M taps for 640 per eye.
 */
struct LumaRemap
{
	uint32_t eye_w = 0, eye_h = 0;   //!< output, per eye
	uint32_t raw_w = 0, raw_h = 0;   //!< the RAW frame's eye size it reads
	uint32_t generation = 0;
	struct Tap
	{
		int16_t x, y;   //!< top-left raw pixel of the 2x2 (x within the SBS row); x < 0 = black
		uint8_t fx, fy; //!< fractions * 256
	};
	std::vector<Tap> taps; //!< 2 * eye_w * eye_h, left eye first in each row
};

bool
build_luma_remap(const Rectification &r, uint32_t out_eye_w, LumaRemap *out);

//! @p raw_y: the RAW side-by-side Y plane (2 * raw_w x raw_h, @p pitch);
//! @p out: 2 * eye_w x eye_h, pitch 2 * eye_w.
void
apply_luma_remap(const LumaRemap &m, const uint8_t *raw_y, uint32_t pitch, uint8_t *out);

//! One line for the log.
std::string
describe(const Rectification &r);

} // namespace dxrcam
