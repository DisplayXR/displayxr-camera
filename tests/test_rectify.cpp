// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The app's rectification (src/stereo_rectify.h) against ground truth built
// forward from synthetic pairs: rows agree, disparity = f B / Z, zero at
// infinity, no black border, the widest field, the shader's float arithmetic
// = the double reference, the extension's pose convention, mode rescaling.

#include "check.h"
#include "depth_math.h"
#include "rectify_synth.h"
#include "stereo_rectify.h"

#include <chrono>
#include <cstdio>
#include <vector>

using namespace dxrcam;

namespace {

const char *
model_name(LensModel m)
{
	switch (m) {
	case LensModel::None: return "none";
	case LensModel::Radtan5: return "radtan5";
	case LensModel::Radtan8: return "radtan8";
	case LensModel::Kb4: return "kb4";
	}
	return "?";
}

void
check_geometry(const RawCalibration &cal, const char *what)
{
	Rectification r;
	std::string why;
	const auto t0 = std::chrono::steady_clock::now();
	const bool ok = compute_rectification(cal, cal.width, cal.height, RectifyOptions(), &r, &why);
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ok);
	if (!ok) {
		std::printf("  %s: %s\n", what, why.c_str());
		return;
	}
	std::printf("  %s (%.0f ms): %s\n", what, ms, describe(r).c_str());

	// Rotations are rotations.
	for (int e = 0; e < 2; e++) {
		const double *m = r.rot[e];
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				double d = 0;
				for (int k = 0; k < 3; k++) {
					d += m[i * 3 + k] * m[j * 3 + k];
				}
				CHECK_NEAR(d, i == j ? 1.0 : 0.0, 1e-12);
			}
		}
	}
	// The baseline is on -x in the right camera's rectified frame (OpenCV T).
	CHECK_NEAR(r.t_rect[1], 0.0, 1e-9);
	CHECK_NEAR(r.t_rect[2], 0.0, 1e-9);
	CHECK(r.t_rect[0] < 0);
	CHECK_NEAR(-r.t_rect[0], r.baseline_mm, 1e-9);

	// 1. Scene points at known depths: rows equal, disparity = f B / Z.
	double max_dv = 0, max_dd = 0;
	uint32_t n = 0;
	const double depths_mm[] = {250, 600, 1500, 4000, 20000};
	for (double z : depths_mm) {
		for (int iy = -4; iy <= 4; iy++) {
			for (int ix = -6; ix <= 6; ix++) {
				// A point in the left frame, spread over the field.
				const double p[3] = {ix * 0.09 * z, iy * 0.08 * z, z};
				double pr[3], ul, vl, ur, vr;
				synth::to_right(cal, p, pr);
				if (!synth::project(r.raw[0], p, &ul, &vl) || !synth::project(r.raw[1], pr, &ur, &vr)) {
					continue;
				}
				if (ul < 0 || vl < 0 || ul > cal.width - 1 || vl > cal.height - 1 || ur < 0 || vr < 0 ||
				    ur > cal.width - 1 || vr > cal.height - 1) {
					continue;
				}
				double xl, yl, xr, yr;
				CHECK(raw_to_rect(r, 0, ul, vl, &xl, &yl));
				CHECK(raw_to_rect(r, 1, ur, vr, &xr, &yr));
				// Depth in the rectified left frame.
				double zr = r.rot[0][6] * p[0] + r.rot[0][7] * p[1] + r.rot[0][8] * p[2];
				const double expect = r.f * r.baseline_mm / zr;
				max_dv = std::max(max_dv, std::fabs(yl - yr));
				max_dd = std::max(max_dd, std::fabs((xl - xr) - expect));
				n++;
			}
		}
	}
	std::printf("    %u scene points: max |row L - row R| %.2e px, max |disparity - f B / Z| %.2e px\n", n, max_dv,
	            max_dd);
	CHECK(n > 200);
	CHECK(max_dv < 1e-3);
	CHECK(max_dd < 1e-3);

	// 2. Points at infinity: zero disparity, equal rows.
	double max_inf = 0;
	for (int iy = -4; iy <= 4; iy++) {
		for (int ix = -6; ix <= 6; ix++) {
			const double d[3] = {ix * 0.09, iy * 0.08, 1.0};
			double dr[3], ul, vl, ur, vr, xl, yl, xr, yr;
			synth::dir_to_right(cal, d, dr);
			if (!synth::project(r.raw[0], d, &ul, &vl) || !synth::project(r.raw[1], dr, &ur, &vr)) {
				continue;
			}
			raw_to_rect(r, 0, ul, vl, &xl, &yl);
			raw_to_rect(r, 1, ur, vr, &xr, &yr);
			max_inf = std::max(max_inf, std::max(std::fabs(xl - xr), std::fabs(yl - yr)));
		}
	}
	std::printf("    infinity: max |L - R| %.2e px\n", max_inf);
	CHECK(max_inf < 1e-3);

	// 3. No black border, and the field is the widest one: 0.5 % more fails.
	CHECK(rectification_border_valid(r));
	Rectification wider = r;
	wider.f = r.f / 1.005;
	wider.cx = (r.width - 1.0) * 0.5 - r.centre_x * wider.f;
	wider.cy = (r.height - 1.0) * 0.5 - r.centre_y * wider.f;
	CHECK(!rectification_border_valid(wider));

	// 4. Round trip rect -> raw -> rect over the whole frame.
	double max_rt = 0;
	for (uint32_t e = 0; e < 2; e++) {
		for (double v = 0; v <= r.height - 1; v += 71.3) {
			for (double u = 0; u <= r.width - 1; u += 93.7) {
				double x, y, u2, v2;
				CHECK(rect_to_raw(r, e, u, v, &x, &y));
				CHECK(raw_to_rect(r, e, x, y, &u2, &v2));
				max_rt = std::max(max_rt, std::fabs(u2 - u) + std::fabs(v2 - v));
			}
		}
	}
	CHECK(max_rt < 1e-6);

	// 5. The shader's float arithmetic against the double reference.
	RectifyUniforms un;
	rectify_uniforms(r, &un);
	double max_sh = 0;
	for (uint32_t e = 0; e < 2; e++) {
		for (double v = 0; v <= r.height - 1; v += 37.9) {
			for (double u = 0; u <= r.width - 1; u += 41.3) {
				double x, y;
				float fx, fy;
				CHECK(rect_to_raw(r, e, u, v, &x, &y));
				CHECK(shader_reference_map(un, e, (float)u, (float)v, &fx, &fy));
				max_sh = std::max(max_sh, std::max(std::fabs(fx - x), std::fabs(fy - y)));
			}
		}
	}
	std::printf("    shader (float) vs reference (double): max %.2e px\n", max_sh);
	CHECK(max_sh < 0.02);
}

void
test_models()
{
	std::printf("synthetic pairs, every lens model:\n");
	for (LensModel m : {LensModel::None, LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
		char what[64];
		std::snprintf(what, sizeof(what), "%s", model_name(m));
		check_geometry(synth::make_rig(m), what);
	}
	// A stronger rotation and an off-axis baseline (y and z components).
	const double rv[3] = {0.035, 0.05, -0.02};
	const double c[3] = {40.0, 3.0, 2.0};
	check_geometry(synth::make_rig(LensModel::Radtan5, 1.0, rv, c), "radtan5, 3.6 deg rotation, tilted baseline");
	// The right camera on the LEFT (-x): a reversed pair is refused (the
	// extension's left half is the camera's own left lens; never flip silently).
	const double cl[3] = {-30.0, 0.5, 0.0};
	Rectification r;
	std::string why;
	CHECK(!compute_rectification(synth::make_rig(LensModel::Radtan5, 1.0, nullptr, cl), 1920, 1440, RectifyOptions(),
	                             &r, &why));
	CHECK(why.find("reversed") != std::string::npos);
}

//! The reviewer's very wide fisheye (KB4, f = 430 px at 1920 wide, ~150 deg):
//! a pinhole cannot carry it; refused, as the runtime's rectifier refuses it.
void
test_wide_fisheye()
{
	RawCalibration c = synth::make_rig(LensModel::Kb4);
	const double kl[4] = {0.02, -0.003, 0.0004, -0.00002}, kr[4] = {0.018, -0.0025, 0.0003, -0.00002};
	for (int e = 0; e < 2; e++) {
		c.eye[e].fx = c.eye[e].fy = e ? 428 : 430;
		for (int i = 0; i < 4; i++) {
			c.eye[e].k[i] = e ? kr[i] : kl[i];
		}
	}
	const double hf = lens_hfov_deg(c.eye[0], 1920);
	std::printf("  wide KB4: raw field %.1f deg\n", hf);
	CHECK(hf > 180 && hf < 270); // positive and right past 90 degrees off axis (theta ~ 2.1 rad at the edges)
	Rectification r;
	std::string why;
	CHECK(!compute_rectification(c, 1920, 1440, RectifyOptions(), &r, &why));
	std::printf("  wide KB4 refused: %s\n", why.c_str());
	// The ordinary KB4 rig stays inside the limits.
	CHECK(compute_rectification(synth::make_rig(LensModel::Kb4), 1920, 1440, RectifyOptions(), &r, &why));
	CHECK(r.rect_hfov_deg <= 120 && r.f >= 0.6 * 978);
	// Limits are options: loosened, the wide lens rectifies (to a poor pinhole).
	RectifyOptions loose;
	loose.max_hfov_deg = 179;
	loose.min_focal_ratio = 0.01;
	CHECK(compute_rectification(c, 1920, 1440, loose, &r, &why));
	CHECK(std::fabs(r.cx - 959.5) <= 0.15 * 1920 + 1e-6); // principal point bounded even then
}

//! The library's own lens model against the independent one in rectify_synth.h.
void
test_lens_model_independent()
{
	double worst = 0;
	for (LensModel m : {LensModel::None, LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
		const Lens l = synth::make_rig(m).eye[1];
		for (double y = -0.5; y <= 0.5; y += 0.0625) {
			for (double x = -0.7; x <= 0.7; x += 0.0625) {
				const double p[3] = {x * 3.0, y * 3.0, 3.0};
				double u0, v0, xd, yd;
				CHECK(synth::project(l, p, &u0, &v0));
				lens_distort(l, x, y, &xd, &yd);
				worst = std::max(worst, std::fabs(l.fx * xd + l.cx - u0) + std::fabs(l.fy * yd + l.cy - v0));
			}
		}
	}
	CHECK(worst < 1e-9);
}

void
test_centred_principal_point()
{
	// A symmetric rig (no rotation, centred principal points): the output's
	// principal point is the image centre.
	RawCalibration c = synth::make_rig(LensModel::Radtan5);
	for (int e = 0; e < 2; e++) {
		c.eye[e] = c.eye[0];
		c.eye[e].cx = (c.width - 1) * 0.5;
		c.eye[e].cy = (c.height - 1) * 0.5;
		c.eye[e].k[2] = c.eye[e].k[3] = 0;
	}
	const double zero[3] = {0, 0, 0}, ctr[3] = {25, 0, 0};
	c = [&] {
		RawCalibration o = c;
		synth::rot_from_rvec(zero, o.R);
		o.T_mm[0] = -ctr[0];
		o.T_mm[1] = o.T_mm[2] = 0;
		return o;
	}();
	Rectification r;
	std::string why;
	CHECK(compute_rectification(c, 1920, 1440, RectifyOptions(), &r, &why));
	CHECK_NEAR(r.cx, 959.5, 1e-6);
	CHECK_NEAR(r.cy, 719.5, 1e-6);
	CHECK_NEAR(r.centre_x, 0.0, 1e-12);
	// Barrel lens, no rotation: the kept field is the undistorted edge-midpoint field.
	CHECK(r.rect_hfov_deg < r.raw_hfov_deg);
	CHECK(r.rect_hfov_deg > 0.9 * r.raw_hfov_deg);
}

void
test_degenerate()
{
	RawCalibration c = synth::make_rig(LensModel::Radtan5);
	Rectification r;
	std::string why;
	RawCalibration z = c;
	z.T_mm[0] = z.T_mm[1] = z.T_mm[2] = 0;
	CHECK(!compute_rectification(z, 1920, 1440, RectifyOptions(), &r, &why));
	const double vert[3] = {0.5, 30.0, 0.0};
	CHECK(!compute_rectification(synth::make_rig(LensModel::Radtan5, 1.0, nullptr, vert), 1920, 1440,
	                             RectifyOptions(), &r, &why));
	RawCalibration f = c;
	f.eye[1].fx = 0;
	CHECK(!compute_rectification(f, 1920, 1440, RectifyOptions(), &r, &why));
	RawCalibration inv = c;
	inv.valid = false;
	CHECK(!compute_rectification(inv, 1920, 1440, RectifyOptions(), &r, &why));
}

void
test_distortion_round_trip()
{
	for (LensModel m : {LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
		const Lens l = synth::make_rig(m).eye[0];
		double worst = 0;
		for (double y = -0.45; y <= 0.45; y += 0.05) {
			for (double x = -0.6; x <= 0.6; x += 0.05) {
				double xd, yd, x2, y2;
				lens_distort(l, x, y, &xd, &yd);
				lens_undistort_pixel(l, l.fx * xd + l.cx, l.fy * yd + l.cy, &x2, &y2);
				worst = std::max(worst, std::fabs(x2 - x) + std::fabs(y2 - y));
			}
		}
		CHECK(worst < 1e-10);
	}
}

void
test_pose_convention()
{
	// The extension's rightFromLeft = the right camera's pose in the left frame.
	const RawCalibration c = synth::make_rig(LensModel::None);
	// Q = R^T as a quaternion; p = -R^T T (metres).
	double Q[9];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			Q[i * 3 + j] = c.R[j * 3 + i];
		}
	}
	const double tr = Q[0] + Q[4] + Q[8];
	const double w = std::sqrt(1 + tr) / 2;
	const float q[4] = {(float)((Q[7] - Q[5]) / (4 * w)), (float)((Q[2] - Q[6]) / (4 * w)),
	                    (float)((Q[3] - Q[1]) / (4 * w)), (float)w};
	float p[3];
	for (int i = 0; i < 3; i++) {
		p[i] = (float)(-(Q[i * 3] * c.T_mm[0] + Q[i * 3 + 1] * c.T_mm[1] + Q[i * 3 + 2] * c.T_mm[2]) / 1000.0);
	}
	// The right camera centre in the left frame is the rig's (25, 0.6, -0.4) mm.
	CHECK_NEAR(p[0] * 1000.0, 25.0, 1e-3);
	CHECK_NEAR(p[1] * 1000.0, 0.6, 1e-3);
	double R[9], T[3];
	extrinsics_from_right_pose(q, p, R, T);
	for (int i = 0; i < 9; i++) {
		CHECK_NEAR(R[i], c.R[i], 1e-6);
	}
	for (int i = 0; i < 3; i++) {
		CHECK_NEAR(T[i], c.T_mm[i], 1e-3);
	}
	// A RECTIFIED pair's pose: identity rotation, +x baseline -> T = (-b, 0, 0).
	const float qi[4] = {0, 0, 0, 1}, pi[3] = {0.025f, 0, 0};
	extrinsics_from_right_pose(qi, pi, R, T);
	CHECK_NEAR(T[0], -25.0, 1e-4);
	CHECK_NEAR(R[0], 1.0, 1e-9);
}

void
test_mode_rescale()
{
	// The tablet's default is the centre 16:9 band (1280x720) of a 4:3 sensor;
	// the 4:3 mode 1920x1440 has the same horizontal field.
	Lens d;
	d.fx = d.fy = 1000;
	d.cx = 641.3;
	d.cy = 358.7;
	const Lens m = lens_rescaled(d, 1280, 720, 1920, 1440);
	CHECK_NEAR(m.fx, 1500, 1e-9);
	// A ray's normalised x is unchanged by the mode: pixel centre u in the
	// default <-> (u + 0.5) * 1.5 - 0.5 in the mode.
	for (double u : {0.0, 320.0, 1279.0}) {
		const double x_def = (u - d.cx) / d.fx;
		const double x_mode = (((u + 0.5) * 1.5 - 0.5) - m.cx) / m.fx;
		CHECK_NEAR(x_def, x_mode, 1e-12);
	}
	// Vertical: the default's centre row is the mode's centre row.
	const double y_def = ((720 - 1) * 0.5 - d.cy) / d.fy;
	const double y_mode = ((1440 - 1) * 0.5 - m.cy) / m.fy;
	CHECK_NEAR(y_def, y_mode, 1e-12);
	// Same size: unchanged.
	const Lens same = lens_rescaled(d, 1280, 720, 1280, 720);
	CHECK_NEAR(same.cx, d.cx, 0);

	// A calibration given at another size than the frames is rescaled first.
	RawCalibration c = synth::make_rig(LensModel::Radtan5);
	RawCalibration half = c;
	half.width = 960;
	half.height = 720;
	for (int e = 0; e < 2; e++) {
		half.eye[e] = lens_rescaled(c.eye[e], 1920, 1440, 960, 720);
	}
	Rectification a, b;
	std::string why;
	CHECK(compute_rectification(c, 1920, 1440, RectifyOptions(), &a, &why));
	CHECK(compute_rectification(half, 1920, 1440, RectifyOptions(), &b, &why));
	CHECK_NEAR(a.f, b.f, 1e-6);
	CHECK_NEAR(a.cx, b.cx, 1e-6);
}

void
test_subject_points()
{
	// A point at 1 m in front of the rig: where it lands in each RAW lens
	// (ground truth, projected forward) vs subject_points from the rectified
	// view (the tap's upright UV and its disparity).
	const RawCalibration cal = synth::make_rig(LensModel::Radtan5);
	Rectification r;
	std::string why;
	CHECK(compute_rectification(cal, 1920, 1440, RectifyOptions(), &r, &why));
	const double p[3] = {120, -80, 1000};
	double pr[3], ul, vl, ur, vr;
	synth::to_right(cal, p, pr);
	CHECK(synth::project(r.raw[0], p, &ul, &vl));
	CHECK(synth::project(r.raw[1], pr, &ur, &vr));
	double xl, yl, xr, yr;
	raw_to_rect(r, 0, ul, vl, &xl, &yl);
	raw_to_rect(r, 1, ur, vr, &xr, &yr);
	const float d = (float)((xl - xr) / 1920.0);
	// Upright, not turned: U0 = the source's left eye.
	SubjectPoints sp = subject_points((float)((xl + 0.5) / 1920), (float)((yl + 0.5) / 1440), 0, d, 1920, 1440, &r);
	CHECK(sp.valid);
	CHECK_NEAR(sp.x[0], ul, 0.01);
	CHECK_NEAR(sp.y[0], vl, 0.01);
	CHECK_NEAR(sp.x[1], ur, 0.01);
	CHECK_NEAR(sp.y[1], vr, 0.01);
	// Half a turn: U0 is the source's right eye, turned.
	sp = subject_points((float)(1.0 - (xr + 0.5) / 1920), (float)(1.0 - (yr + 0.5) / 1440), 180, d, 1920, 1440, &r);
	CHECK(sp.valid);
	CHECK_NEAR(sp.x[0], ul, 0.01);
	CHECK_NEAR(sp.x[1], ur, 0.01);
	CHECK_NEAR(sp.y[1], vr, 0.01);
	// Already rectified frames: rectified pixels; a quarter turn: none.
	sp = subject_points(0.5f, 0.5f, 0, 0.01f, 1920, 1440, nullptr);
	CHECK(sp.valid);
	CHECK_NEAR(sp.x[0], 959.5, 1e-3);
	CHECK_NEAR(sp.x[1], 959.5 - 19.2, 1e-3);
	CHECK(!subject_points(0.5f, 0.5f, 90, 0, 1920, 1440, nullptr).valid);
}

void
test_luma_remap()
{
	// A smooth RAW image f(x, y) per eye; the remap's output must equal f at
	// rect_to_raw of each sample's full-resolution centre (bilinear of a smooth
	// field: within a grey level).
	const RawCalibration cal = synth::make_rig(LensModel::Radtan8);
	Rectification r;
	std::string why;
	CHECK(compute_rectification(cal, 1920, 1440, RectifyOptions(), &r, &why));
	const uint32_t W = 1920, H = 1440, pitch = 2 * W + 64;
	std::vector<uint8_t> raw((size_t)pitch * H);
	auto f = [](uint32_t e, double x, double y) {
		return 128.0 + 60.0 * std::sin(x * 0.004 + e) * std::cos(y * 0.003);
	};
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < 2 * W; x++) {
			const uint32_t e = x >= W ? 1 : 0;
			raw[(size_t)y * pitch + x] = (uint8_t)std::lround(f(e, x - e * W, y));
		}
	}
	LumaRemap m;
	CHECK(build_luma_remap(r, 640, &m));
	CHECK(m.eye_w == 640 && m.eye_h == 480);
	std::vector<uint8_t> out((size_t)2 * m.eye_w * m.eye_h);
	apply_luma_remap(m, raw.data(), pitch, out.data());
	double worst = 0;
	uint32_t black = 0;
	for (uint32_t j = 0; j < m.eye_h; j++) {
		for (uint32_t e = 0; e < 2; e++) {
			for (uint32_t i = 0; i < m.eye_w; i++) {
				const double u = (i + 0.5) * 3.0 - 0.5, v = (j + 0.5) * 3.0 - 0.5;
				double x, y;
				CHECK(rect_to_raw(r, e, u, v, &x, &y));
				const double want = f(e, x, y);
				const uint8_t got = out[(size_t)j * 2 * m.eye_w + e * m.eye_w + i];
				black += got == 0 ? 1 : 0;
				worst = std::max(worst, std::fabs(got - want));
			}
		}
	}
	std::printf("  luma remap 640x480 per eye: max |error| %.2f grey levels, %u black samples\n", worst, black);
	CHECK(worst < 1.6);
	CHECK(black == 0); // no black border (the rectification keeps none)
}

//! A calibration with a known small error, the pair's TRUE geometry for the
//! points, and the correction the service's estimator would report for it:
//! the least-squares D(y) = A + B y of (right row - left row) in the
//! service's rectified frame (the uncorrected app rectification uses the very
//! same rotations: Bouguet R1 / R2 of the RAW calibration).
struct Injected
{
	RawCalibration truth, cal;
	double A = 0, B = 0, fit_rms_px = 0, fit_max_px = 0;
};

Injected
inject(double pitch_rad, double fy_scale, double roll_rad)
{
	Injected j;
	j.truth = synth::make_rig(LensModel::Radtan5);
	j.cal = j.truth;
	// The stored calibration is off: the right lens is pitched / rolled a little
	// more than recorded, and its vertical focal length differs by fy_scale.
	const double rv[3] = {pitch_rad, 0, roll_rad};
	double E[9];
	synth::rot_from_rvec(rv, E);
	double Rt[9];
	for (int i = 0; i < 3; i++) {
		for (int k = 0; k < 3; k++) {
			Rt[i * 3 + k] = E[i * 3] * j.cal.R[k] + E[i * 3 + 1] * j.cal.R[3 + k] + E[i * 3 + 2] * j.cal.R[6 + k];
		}
	}
	std::memcpy(j.truth.R, Rt, sizeof(Rt)); // truth = E * recorded, T unchanged (centre moves a hair)
	j.truth.eye[1].fy *= fy_scale;
	// The service's estimate, from correspondences in its rectified frame.
	Rectification u;
	std::string why;
	compute_rectification(j.cal, 1920, 1440, RectifyOptions(), &u, &why);
	double sxx = 0, sx = 0, sy = 0, sxy = 0, n = 0;
	std::vector<double> ys, ds;
	for (int iy = -6; iy <= 6; iy++) {
		for (int ix = -8; ix <= 8; ix++) {
			const double z = 2000;
			const double p[3] = {ix * 0.07 * z, iy * 0.06 * z, z};
			double pr[3], ul, vl, ur, vr;
			synth::to_right(j.truth, p, pr);
			if (!synth::project(j.truth.eye[0], p, &ul, &vl) || !synth::project(j.truth.eye[1], pr, &ur, &vr)) {
				continue;
			}
			double xl, yl, xr, yr;
			raw_to_rect(u, 0, ul, vl, &xl, &yl); // cal's lens for the right eye: what the service believes
			raw_to_rect(u, 1, ur, vr, &xr, &yr);
			const double y = (yl - u.cy) / u.f, d = (yr - yl) / u.f;
			ys.push_back(y);
			ds.push_back(d);
			sx += y, sy += d, sxx += y * y, sxy += y * d, n++;
		}
	}
	j.B = (n * sxy - sx * sy) / (n * sxx - sx * sx);
	j.A = (sy - j.B * sx) / n;
	double ss = 0;
	for (size_t i = 0; i < ys.size(); i++) {
		const double r = (ds[i] - j.A - j.B * ys[i]) * u.f;
		ss += r * r;
		j.fit_max_px = std::max(j.fit_max_px, std::fabs(r));
	}
	j.fit_rms_px = std::sqrt(ss / n);
	j.cal.vc.valid = false;
	return j;
}

//! Row misalignment (px) of scene points of the TRUE pair through rectification @p r.
void
rows(const Injected &j, const Rectification &r, double band, double *max_px, double *mean_px)
{
	double mx = 0, sum = 0;
	int n = 0;
	for (int iy = -6; iy <= 6; iy++) {
		for (int ix = -8; ix <= 8; ix++) {
			const double z = 2000;
			const double p[3] = {ix * 0.07 * z, iy * 0.06 * z, z};
			if (std::fabs(iy * 0.06) > band) {
				continue;
			}
			double pr[3], ul, vl, ur, vr, xl, yl, xr, yr;
			synth::to_right(j.truth, p, pr);
			if (!synth::project(j.truth.eye[0], p, &ul, &vl) || !synth::project(j.truth.eye[1], pr, &ur, &vr)) {
				continue;
			}
			raw_to_rect(r, 0, ul, vl, &xl, &yl);
			raw_to_rect(r, 1, ur, vr, &xr, &yr);
			mx = std::max(mx, std::fabs(yr - yl));
			sum += yr - yl;
			n++;
		}
	}
	*max_px = mx;
	*mean_px = n ? sum / n : 0;
}

void
test_vertical_refinement()
{
	std::printf("vertical refinement (spec 5.9) applied in the app's own rectified frame:\n");
	// Pitch 0.002 rad (~3 px at this f) and a 0.3 % vertical focal mismatch
	// (a row slope): what the service's affine D(y) = A + B y describes.
	Injected j = inject(0.002, 1.003, 0.0);
	Rectification u, c;
	std::string why;
	CHECK(compute_rectification(j.cal, 1920, 1440, RectifyOptions(), &u, &why));
	RawCalibration cc = j.cal;
	cc.vc.valid = true;
	cc.vc.A = j.A;
	cc.vc.B = j.B;
	std::memcpy(cc.vc.rot, u.rot, sizeof(u.rot)); // the service's R1 / R2 (= Bouguet of the RAW calibration)
	CHECK(compute_rectification(cc, 1920, 1440, RectifyOptions(), &c, &why));
	CHECK(c.corrected && c.rot_deviation_rad < 1e-9);
	CHECK(rotation_angle_between(c.rot[0], c.rot[0]) < 1e-12);
	{
		const double rv[3] = {0, 0.01, 0};
		double Rz[9], M[9];
		synth::rot_from_rvec(rv, Rz);
		for (int i = 0; i < 3; i++)
			for (int k = 0; k < 3; k++)
				M[i * 3 + k] = Rz[i * 3] * c.rot[0][k] + Rz[i * 3 + 1] * c.rot[0][3 + k] + Rz[i * 3 + 2] * c.rot[0][6 + k];
		CHECK_NEAR(rotation_angle_between(M, c.rot[0]), 0.01, 1e-9);
	}
	CHECK(rectification_border_valid(c));
	double um, ua, cm, ca, cmb, cab;
	rows(j, u, 1.0, &um, &ua);
	rows(j, c, 1.0, &cm, &ca);
	rows(j, c, 0.3, &cmb, &cab);
	std::printf("  injected: A %+.6f (%+.2f px) B %+.6f; the affine model's own fit residual max %.3f px\n", j.A,
	            j.A * u.f, j.B, j.fit_max_px);
	std::printf("  rows |right - left|: uncorrected max %.3f px (mean %+.3f); corrected max %.3f px (mean %+.3f), "
	            "central band max %.3f px\n",
	            um, ua, cm, ca, cmb);
	CHECK(um > 2.0);                        // the injected misalignment shows uncorrected
	CHECK(std::fabs(ca) < 0.05);            // corrected: no offset left
	CHECK(cm <= j.fit_max_px * 1.1 + 0.05); // only what an affine D(y) cannot describe remains
	CHECK(cmb < 0.25);
	// A new estimate keeps the pinhole (no zoom) when the border allows it.
	Rectification c2;
	CHECK(rectification_with_correction(c, j.A * 0.5, j.B * 0.5, &c2));
	CHECK(c2.f == c.f && c2.cx == c.cx && c2.cy == c.cy);
	double hm, ha;
	rows(j, c2, 1.0, &hm, &ha);
	CHECK(std::fabs(ha - ua * 0.5) < 0.1); // half the correction: half the offset left
	// The shader (the one source) applies it identically.
	RectifyUniforms un;
	rectify_uniforms(c, &un);
	double worst = 0;
	for (double v = 0; v < 1440; v += 97.3) {
		for (double uu = 0; uu < 1920; uu += 101.7) {
			for (uint32_t e = 0; e < 2; e++) {
				double x, y;
				float fx, fy;
				CHECK(rect_to_raw(c, e, uu, v, &x, &y));
				CHECK(shader_reference_map(un, e, (float)uu, (float)v, &fx, &fy));
				worst = std::max(worst, std::max(std::fabs(fx - x), std::fabs(fy - y)));
			}
		}
	}
	CHECK(worst < 0.02);
	// The cached-LUT test: a quarter-pixel change is "the same map", a 3 px one is not.
	Rectification near;
	CHECK(rectification_with_correction(c, j.A + 0.1 / c.f, j.B, &near));
	CHECK(max_map_difference_px(c, near) < 0.25);
	CHECK(max_map_difference_px(c, u) > 1.0);
	// raw_to_rect inverts rect_to_raw with the correction in.
	double x, y, u2, v2;
	CHECK(rect_to_raw(c, 1, 700, 300, &x, &y));
	CHECK(raw_to_rect(c, 1, x, y, &u2, &v2));
	CHECK_NEAR(u2, 700, 1e-6);
	CHECK_NEAR(v2, 300, 1e-6);
	// A ROLL error tilts the rows (dy proportional to x): the service's D(y)
	// cannot describe it; the correction leaves it (the contract's limit).
	Injected r = inject(0.0, 1.0, 0.002);
	Rectification ur, cr;
	CHECK(compute_rectification(r.cal, 1920, 1440, RectifyOptions(), &ur, &why));
	RawCalibration rc = r.cal;
	rc.vc.valid = true;
	rc.vc.A = r.A;
	rc.vc.B = r.B;
	std::memcpy(rc.vc.rot, ur.rot, sizeof(ur.rot));
	CHECK(compute_rectification(rc, 1920, 1440, RectifyOptions(), &cr, &why));
	double rm0, ra0, rm1, ra1;
	rows(r, ur, 1.0, &rm0, &ra0);
	rows(r, cr, 1.0, &rm1, &ra1);
	std::printf("  roll 0.002 rad: rows max %.3f px uncorrected, %.3f px corrected (dy ~ x: outside D(y))\n", rm0, rm1);
	CHECK(rm1 > 0.5 * rm0);
	// Rotations far from the calibration's: refused.
	RawCalibration bad = cc;
	const double big[3] = {0.1, 0, 0};
	synth::rot_from_rvec(big, bad.vc.rot[0]);
	CHECK(!compute_rectification(bad, 1920, 1440, RectifyOptions(), &c2, &why));
}

} // namespace

int
main()
{
	test_vertical_refinement();
	test_luma_remap();
	test_subject_points();
	test_models();
	test_wide_fisheye();
	test_lens_model_independent();
	test_centred_principal_point();
	test_degenerate();
	test_distortion_round_trip();
	test_pose_convention();
	test_mode_rescale();
	return CHECK_DONE();
}
