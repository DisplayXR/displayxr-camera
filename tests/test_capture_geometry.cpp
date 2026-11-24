// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// What the capture stage stores: the still's rectification matches the
// viewfinder's, a half turn swaps and turns the pair consistently (pixels,
// lens numbers, extrinsics, vertical refinement), the side-by-side layout,
// and the stored pinhole agrees with the stored pixels' sampling map.
#include "capture_geometry.h"
#include "check.h"
#include "rectify_synth.h"

#include <cmath>
#include <cstring>

using namespace dxrcam;

static void
turn_pixel(uint32_t w, uint32_t h, double u, double v, double *tu, double *tv)
{
	*tu = w - 1.0 - u;
	*tv = h - 1.0 - v;
}

static void
test_raw_turn()
{
	std::printf("RAW calibration turned 180: projections and extrinsics\n");
	for (LensModel m : {LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
		const RawCalibration c = synth::make_rig(m);
		const RawCalibration t = raw_calibration_turned_180(c);
		double worst = 0, worst_ext = 0;
		for (int i = 0; i < 25; i++) {
			const double X[3] = {-600.0 + 50.0 * i, 300.0 - 25.0 * i, 1500.0 + 40.0 * i};
			double XR[3];
			synth::to_right(c, X, XR);
			double ul, vl, ur, vr;
			if (!synth::project(c.eye[0], X, &ul, &vl) || !synth::project(c.eye[1], XR, &ur, &vr)) {
				continue;
			}
			// Turned frame: new left = S x_right, new right = S x_left.
			const double XL2[3] = {-XR[0], -XR[1], XR[2]};
			const double XR2[3] = {-X[0], -X[1], X[2]};
			double XR2c[3];
			RawCalibration tt = t;
			synth::to_right(tt, XL2, XR2c);
			for (int k = 0; k < 3; k++) {
				worst_ext = std::max(worst_ext, std::fabs(XR2c[k] - XR2[k]));
			}
			double a, b, ea, eb;
			synth::project(t.eye[0], XL2, &a, &b);
			turn_pixel(c.width, c.height, ur, vr, &ea, &eb);
			worst = std::max(worst, std::max(std::fabs(a - ea), std::fabs(b - eb)));
			synth::project(t.eye[1], XR2, &a, &b);
			turn_pixel(c.width, c.height, ul, vl, &ea, &eb);
			worst = std::max(worst, std::max(std::fabs(a - ea), std::fabs(b - eb)));
		}
		CHECK(worst < 1e-6);
		CHECK(worst_ext < 1e-9);
	}
}

static void
test_rect_turn()
{
	std::printf("rectification turned 180 == the turned pixels of the other eye (with a vertical refinement)\n");
	const RawCalibration c = synth::make_rig(LensModel::Radtan8);
	Rectification r;
	std::string why;
	CHECK(compute_rectification(c, c.width, c.height, RectifyOptions(), &r, &why));
	Rectification rc;
	CHECK(rectification_with_correction(r, 0.0006, 0.004, &rc, false));
	for (const Rectification *base : {&r, &rc}) {
		const Rectification t = rectification_turned_180(*base);
		double worst = 0;
		for (uint32_t e = 0; e < 2; e++) {
			for (int j = 0; j <= 6; j++) {
				for (int i = 0; i <= 6; i++) {
					const double u = (t.width - 1.0) * i / 6, v = (t.height - 1.0) * j / 6;
					double x, y, x0, y0, ex, ey;
					CHECK(rect_to_raw(t, e, u, v, &x, &y));
					CHECK(rect_to_raw(*base, 1 - e, t.width - 1.0 - u, t.height - 1.0 - v, &x0, &y0));
					turn_pixel(t.width, t.height, x0, y0, &ex, &ey);
					worst = std::max(worst, std::max(std::fabs(x - ex), std::fabs(y - ey)));
				}
			}
		}
		CHECK(worst < 1e-6);
		CHECK(rectification_border_valid(t) == rectification_border_valid(*base));
		CHECK_NEAR(t.v_offset, base->v_offset, 0);
		CHECK_NEAR(t.v_slope, -base->v_slope, 0);
	}
}

static void
test_still()
{
	std::printf("still rectification = the viewfinder's, carried to the still's size\n");
	const RawCalibration c = synth::make_rig(LensModel::Radtan5);
	Rectification view, viewc;
	std::string why;
	CHECK(compute_rectification(c, c.width, c.height, RectifyOptions(), &view, &why));
	// As the app builds it: the service's rotations + its correction, own field.
	RawCalibration cc = c;
	cc.vc.valid = true;
	cc.vc.A = -0.0005;
	cc.vc.B = 0.002;
	std::memcpy(cc.vc.rot, view.rot, sizeof(cc.vc.rot));
	CHECK(compute_rectification(cc, c.width, c.height, RectifyOptions(), &viewc, &why));
	CHECK(viewc.corrected);
	// Same aspect, 2x: every still pixel samples where the stream pixel did.
	RawCalibration s2 = c;
	s2.width = 3840;
	s2.height = 2880;
	for (int e = 0; e < 2; e++) {
		s2.eye[e] = lens_rescaled(c.eye[e], 1920, 1440, 3840, 2880);
	}
	Rectification st;
	std::string how;
	CHECK(still_rectification(viewc, s2, 3840, 2880, &st, &how));
	std::printf("  %s\n", how.c_str());
	CHECK(how.find("carried") != std::string::npos);
	CHECK(st.corrected && st.v_offset == viewc.v_offset && st.v_slope == viewc.v_slope);
	CHECK(rectification_border_valid(st));
	double worst = 0;
	for (uint32_t e = 0; e < 2; e++) {
		for (int j = 1; j < 6; j++) {
			for (int i = 1; i < 6; i++) {
				const double u = 1919.0 * i / 6, v = 1439.0 * j / 6;
				double x, y, X, Y;
				rect_to_raw(viewc, e, u, v, &x, &y);
				rect_to_raw(st, e, (u + 0.5) * 2 - 0.5, (v + 0.5) * 2 - 0.5, &X, &Y);
				worst = std::max(worst, std::max(std::fabs(X - ((x + 0.5) * 2 - 0.5)), std::fabs(Y - ((y + 0.5) * 2 - 0.5))));
			}
		}
	}
	CHECK(worst < 1e-6);
	// The sensor's full size (another aspect): still border-free, same refinement.
	RawCalibration s4 = c;
	s4.width = 4208;
	s4.height = 3120;
	for (int e = 0; e < 2; e++) {
		s4.eye[e] = lens_rescaled(c.eye[e], 1920, 1440, 4208, 3120);
	}
	CHECK(still_rectification(viewc, s4, 4208, 3120, &st, &how));
	std::printf("  %s\n", how.c_str());
	CHECK(rectification_border_valid(st));
	CHECK(st.corrected && st.v_offset == viewc.v_offset);
	// No viewfinder rectification: the still's own.
	CHECK(still_rectification(Rectification(), s4, 4208, 3120, &st, &how));
	CHECK(how.find("recomputed") != std::string::npos);
	CHECK(!st.corrected);
	RawCalibration bad;
	CHECK(!still_rectification(viewc, bad, 4208, 3120, &st, &how));
}

static void
test_identity()
{
	std::printf("identity rectification maps a rectified frame onto itself\n");
	RectifiedCalibration rc;
	rc.valid = true;
	rc.eye_w = 1280;
	rc.eye_h = 720;
	rc.fx = rc.fy = 1000;
	rc.cx_left = rc.cx_right = 641.5;
	rc.cy = 358.25;
	rc.baseline_mm = 25;
	const Rectification r = identity_rectification(rc, 1280, 720);
	for (uint32_t e = 0; e < 2; e++) {
		double x, y;
		CHECK(rect_to_raw(r, e, 17.0, 600.0, &x, &y));
		CHECK_NEAR(x, 17.0, 1e-9);
		CHECK_NEAR(y, 600.0, 1e-9);
	}
	const Rectification r2 = identity_rectification(RectifiedCalibration(), 640, 480);
	double x, y;
	CHECK(rect_to_raw(r2, 1, 3.0, 4.0, &x, &y));
	CHECK_NEAR(x, 3.0, 1e-9);
	CHECK_NEAR(y, 4.0, 1e-9);
}

static void
test_layout()
{
	std::printf("side-by-side layout\n");
	VideoLimits lim;
	SbsLayout l = choose_sbs_layout(1920, 1440, lim);
	CHECK(l.valid && l.width == 3840 && l.height == 1440 && l.eye_w == 1920 && !l.scaled);
	l = choose_sbs_layout(1280, 720, lim);
	CHECK(l.valid && l.width == 2560 && l.height == 720 && !l.scaled);
	l = choose_sbs_layout(4208, 3120, lim);
	CHECK(l.valid && l.scaled && l.width % 2 == 0 && l.eye_w % 2 == 0 && l.height % 2 == 0);
	CHECK((uint64_t)l.width * l.height <= lim.max_pixels);
	CHECK(std::fabs((double)l.eye_w / l.eye_h - 4208.0 / 3120.0) < 0.01);
	lim.align = 16;
	l = choose_sbs_layout(1281, 721, lim);
	CHECK(l.valid && l.eye_w == 1280 && l.eye_h == 720);
	lim = VideoLimits();
	lim.max_w = 4096;
	l = choose_sbs_layout(2560, 1920, lim);
	CHECK(l.valid && l.width <= 4096 && l.scaled);
	CHECK(!choose_sbs_layout(0, 10, lim).valid);
}

static void
test_stored_map()
{
	std::printf("stored pixels: sampling map and pinhole agree (scaled, turned)\n");
	const RawCalibration c = synth::make_rig(LensModel::Radtan5);
	Rectification r;
	std::string why;
	CHECK(compute_rectification(c, c.width, c.height, RectifyOptions(), &r, &why));
	for (bool turn : {false, true}) {
		for (uint32_t ow : {1920u, 1280u}) {
			const uint32_t oh = ow * 1440 / 1920;
			const Pinhole p = stored_pinhole(r, ow, oh, turn);
			CHECK(p.valid);
			// A ray in rectified eye src: its pixel there, and its pixel in the stored eye.
			for (uint32_t se = 0; se < 2; se++) {
				const EyeMap m = stored_eye_map(se, ow, oh, r.width, r.height, turn);
				CHECK(m.src_eye == (turn ? 1 - se : se));
				const double xs[3] = {-0.3, 0.05, 0.4}, ys[3] = {-0.2, 0.0, 0.3};
				for (double xn : xs) {
					for (double yn : ys) {
						const double ur = r.f * xn + r.cx, vr = r.f * yn + r.cy; // rectified pixel
						const double us = (ur - m.bx) / m.ax, vs = (vr - m.by) / m.ay; // stored pixel
						// In the stored (possibly turned) frame the ray reads (-x, -y).
						const double xt = turn ? -xn : xn, yt = turn ? -yn : yn;
						CHECK_NEAR(us, p.fx * xt + p.cx, 1e-3);
						CHECK_NEAR(vs, p.fy * yt + p.cy, 1e-3);
					}
				}
			}
		}
	}
	bool t;
	CHECK(storable_rotation(0, &t) && !t);
	CHECK(storable_rotation(180, &t) && t);
	CHECK(!storable_rotation(90, &t));
}

int
main()
{
	test_raw_turn();
	test_rect_turn();
	test_still();
	test_identity();
	test_layout();
	test_stored_map();
	return CHECK_DONE();
}
