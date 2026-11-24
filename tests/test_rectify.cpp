// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The app's rectification (src/stereo_rectify.h) against ground truth built
// forward from synthetic pairs: rows agree, disparity = f B / Z, zero at
// infinity, no black border, the widest field, the shader's float arithmetic
// = the double reference, the extension's pose convention, mode rescaling.

#include "check.h"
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
	// The right camera on the LEFT (-x): still a horizontal pair, mirrored sign.
	const double cl[3] = {-30.0, 0.5, 0.0};
	Rectification r;
	std::string why;
	CHECK(compute_rectification(synth::make_rig(LensModel::Radtan5, 1.0, nullptr, cl), 1920, 1440, RectifyOptions(),
	                            &r, &why));
	CHECK(r.t_rect[0] > 0);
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

} // namespace

int
main()
{
	test_models();
	test_centred_principal_point();
	test_degenerate();
	test_distortion_round_trip();
	test_pose_convention();
	test_mode_rescale();
	return CHECK_DONE();
}
