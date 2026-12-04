// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// What the capture stage stores: the still's rectification matches the
// viewfinder's, a half turn swaps and turns the pair consistently (pixels,
// lens numbers, extrinsics, vertical refinement), the side-by-side layout,
// and the stored pinhole agrees with the stored pixels' sampling map.
#include "capture_geometry.h"
#include "capture_meta.h"
#include "check.h"
#include "view_math.h"
#include "rectify_synth.h"

#include <cmath>
#include <cstring>
#include <vector>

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

// Review #9: a disparity fraction measured on the viewfinder's rectification,
// carried to a still whose focal fraction differs (the recomputed 4208x3120
// field), must be scaled; the numbers are checked by projecting a real point.
static void
test_disparity_scale()
{
	std::printf("review #9: disparities carried to a still with another f/W\n");
	const RawCalibration c = synth::make_rig(LensModel::Radtan5);
	Rectification view, still;
	std::string why, how;
	CHECK(compute_rectification(c, c.width, c.height, RectifyOptions(), &view, &why));
	RawCalibration s4 = c;
	s4.width = 4208;
	s4.height = 3120;
	for (int e = 0; e < 2; e++) {
		s4.eye[e] = lens_rescaled(c.eye[e], 1920, 1440, 4208, 3120);
	}
	CHECK(still_rectification(view, s4, 4208, 3120, &still, &how));
	CHECK(how.find("recomputed") != std::string::npos);
	const StoredGeometry gv = stored_geometry(&view, RectifiedCalibration(), 1920, 1440, full_window(1920, 1440), false);
	const StoredGeometry gs = stored_geometry(&still, RectifiedCalibration(), 4208, 3120, full_window(4208, 3120), false);
	const double k = disparity_scale(gv.source, gs.stored);
	std::printf("  f/W viewfinder %.5f, still %.5f: scale %.5f\n", view.f / 1920.0, still.f / 4208.0, k);
	CHECK(std::fabs(k - 1.0) > 1e-4); // the case the review found: the recomputed field has another f/W
	auto disparity = [](const RawCalibration &cal, const Rectification &r, const double X[3], double *d) {
		double XR[3], ul, vl, ur, vr, a, b, a2, b2;
		synth::to_right(cal, X, XR);
		if (!synth::project(cal.eye[0], X, &ul, &vl) || !synth::project(cal.eye[1], XR, &ur, &vr) ||
		    !raw_to_rect(r, 0, ul, vl, &a, &b) || !raw_to_rect(r, 1, ur, vr, &a2, &b2)) {
			return false;
		}
		*d = (a - a2) / r.width;
		return true;
	};
	for (double Z : {600.0, 1500.0, 4000.0}) {
		const double X[3] = {80.0, -40.0, Z};
		double dv = 0, ds = 0;
		CHECK(disparity(c, view, X, &dv) && disparity(s4, still, X, &ds));
		CHECK_NEAR(ds, dv * k, 1e-9 + 1e-6 * ds);         // scaled: exact
		CHECK(std::fabs(ds - dv) > 2e-4 * ds);             // unscaled (the bug): off by the f/W ratio
	}
	// Same f/W (a 2x still of the same field): scale 1.
	CHECK_NEAR(disparity_scale(gv.source, stored_pinhole(view, full_window(1920, 1440), true)), 1.0, 1e-12);
	CHECK(disparity_scale(gv.source, Pinhole()) == 0);
}

// Review 2 #7: a video eye's disparity scale comes from its window alone: a
// pure scale is 1 with no pinhole at all; a crop widens it.
static void
test_window_scale()
{
	std::printf("review 2 #7: window disparity scale needs no pinhole\n");
	VideoLimits lim;
	lim.max_w = 2 * 1280;
	const SbsLayout l = choose_sbs_layout(1920, 1440, lim); // pure scale (2/3)
	CHECK(l.scaled);
	CHECK_NEAR(window_disparity_scale(l.window, 1920), 1.0, 2e-3); // within the alignment's sub-pixel crop
	CHECK_NEAR(window_disparity_scale(full_window(1920, 1440), 1920), 1.0, 0);
	StoredWindow crop = full_window(1800, 1440);
	crop.crop_x = 60;
	CHECK_NEAR(window_disparity_scale(crop, 1920), 1920.0 / 1800.0, 1e-12);
	// Consistent with the pinhole route when the pinhole is known.
	const RawCalibration c = synth::make_rig(LensModel::Radtan5);
	Rectification r;
	std::string why;
	CHECK(compute_rectification(c, c.width, c.height, RectifyOptions(), &r, &why));
	const double kp = disparity_scale(stored_pinhole(r, full_window(1920, 1440), false), stored_pinhole(r, l.window, false));
	CHECK_NEAR(window_disparity_scale(l.window, 1920), kp, 1e-12);
	// The bug: with no pinhole the old route gave 0 and dropped every convergence.
	CHECK(disparity_scale(Pinhole(), Pinhole()) == 0 && window_disparity_scale(l.window, 1920) > 0.9);
}

// Review #11: no runtime calibration -> the stored pinhole and baseline are UNKNOWN.
static void
test_unknown_pinhole()
{
	std::printf("review #11: no calibration means no pinhole, not an invented one\n");
	bool known = true;
	const Rectification id = identity_rectification(RectifiedCalibration(), 640, 480, &known);
	CHECK(!known && id.valid); // still usable to sample
	const StoredGeometry g = stored_geometry(nullptr, RectifiedCalibration(), 640, 480, full_window(640, 480), false);
	CHECK(!g.stored.valid && !g.source.valid && g.baseline_mm == 0 && !g.app_rectified);
	RectifiedCalibration rc;
	rc.valid = true;
	rc.eye_w = 640;
	rc.eye_h = 480;
	rc.fx = rc.fy = 500;
	rc.cx_left = rc.cx_right = 319.5;
	rc.cy = 239.5;
	rc.baseline_mm = 30;
	const StoredGeometry g2 = stored_geometry(nullptr, rc, 640, 480, full_window(640, 480), false);
	CHECK(g2.stored.valid && g2.stored.fx == 500 && g2.baseline_mm == 30);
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
	CHECK(l.valid && l.eye_w == 1280 && l.eye_h == 720 && l.cropped && !l.scaled);
	CHECK_NEAR(l.window.crop_x, 0.5, 1e-12);
	CHECK_NEAR(l.window.crop_y, 0.5, 1e-12);
	CHECK(l.window.scale == 1.0);

	std::printf("review #8: a 1080-row eye is never resampled on one axis\n");
	lim = VideoLimits(); // align 2: HEVC 4:2:0
	l = choose_sbs_layout(1920, 1080, lim);
	CHECK(l.valid && l.eye_w == 1920 && l.eye_h == 1080 && !l.cropped && !l.scaled);
	lim.align = 16; // an encoder that wants 16: crop 4 rows top and bottom, scale stays 1
	l = choose_sbs_layout(1920, 1080, lim);
	CHECK(l.valid && l.eye_w == 1920 && l.eye_h == 1072 && l.cropped && l.window.scale == 1.0);
	CHECK_NEAR(l.window.crop_y, 4.0, 1e-12);
	lim = VideoLimits();
	lim.max_w = 3000; // scaled: one factor for both axes, the rest cropped
	l = choose_sbs_layout(1920, 1080, lim);
	CHECK(l.valid && l.scaled && l.width <= 3000);
	CHECK_NEAR((double)l.eye_w / l.window.scale + 2 * l.window.crop_x, 1920.0, 1e-9);
	CHECK_NEAR((double)l.eye_h / l.window.scale + 2 * l.window.crop_y, 1080.0, 1e-9);
	CHECK(l.window.crop_x >= 0 && l.window.crop_y >= 0 && l.window.crop_x < 1.0 / l.window.scale * 2 &&
	      l.window.crop_y < 1.0 / l.window.scale * 2);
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
	std::vector<StoredWindow> wins;
	wins.push_back(full_window(1920, 1440));
	{
		VideoLimits lim;
		lim.max_w = 2 * 1280;
		wins.push_back(choose_sbs_layout(1920, 1440, lim).window); // scaled
		lim = VideoLimits();
		lim.align = 64;
		wins.push_back(choose_sbs_layout(1920, 1440, lim).window); // cropped (1440 -> 1408)
		CHECK(wins.back().crop_y > 0);
	}
	for (bool turn : {false, true}) {
		for (const StoredWindow &w : wins) {
			const Pinhole p = stored_pinhole(r, w, turn);
			CHECK(p.valid && p.fx == p.fy); // square pixels
			// A ray in rectified eye src: its pixel there, and its pixel in the stored eye.
			for (uint32_t se = 0; se < 2; se++) {
				const EyeMap m = stored_eye_map(se, w, turn);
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

static void
test_portrait_session()
{
	// The phone (portrait-natural, front pair only, spec 7: the runtime's
	// RECTIFIED 720x1280 eyes, orientation unknown), held portrait as the
	// topology rule asks: the pair is stored as delivered, upright, left first,
	// a 1440x1280 side-by-side clip; held upside down, turned with the eyes
	// swapped; held landscape, nothing (a quarter turn has no stereo).
	std::printf("a portrait session: stored upright, left first, 720x1280 eyes\n");
	const uint32_t W = 720, H = 1280;
	bool turn = true;
	const uint32_t rot = upright_rotation(-1, 0, Facing::Front, true, W, H);
	CHECK(rot == 0);
	CHECK(storable_rotation(rot, &turn) && !turn);
	bool t2;
	CHECK(storable_rotation(upright_rotation(-1, 2, Facing::Front, true, W, H), &t2) && t2);
	CHECK(!storable_rotation(upright_rotation(-1, 1, Facing::Front, true, W, H), &t2));

	// Video: the full portrait pair side by side, nothing scaled or cropped.
	const SbsLayout l = choose_sbs_layout(W, H, VideoLimits());
	CHECK(l.valid && l.width == 1440 && l.height == 1280 && l.eye_w == 720 && l.eye_h == 1280);
	CHECK(!l.scaled && !l.cropped);
	// Left first: stored eye 0 is rectified eye 0 (the camera's own left lens),
	// unturned, unscaled.
	for (uint32_t se = 0; se < 2; se++) {
		const EyeMap m = stored_eye_map(se, l.window, turn);
		CHECK(m.src_eye == se);
		CHECK_NEAR(m.ax, 1.0, 1e-12);
		CHECK_NEAR(m.ay, 1.0, 1e-12);
		CHECK_NEAR(m.bx, 0.0, 1e-12);
		CHECK_NEAR(m.by, 0.0, 1e-12);
	}
	// The runtime's rectified calibration as the phone logged it.
	RectifiedCalibration rc;
	rc.valid = true;
	rc.eye_w = W;
	rc.eye_h = H;
	rc.fx = rc.fy = 689.4f;
	rc.cx_left = rc.cx_right = 314.0f;
	rc.cy = 640.1f;
	rc.baseline_mm = 15.23f;
	const StoredGeometry g = stored_geometry(nullptr, rc, W, H, l.window, turn);
	CHECK(g.stored.valid && g.stored.w == W && g.stored.h == H);
	CHECK_NEAR(g.stored.cx, 314.0, 1e-3);
	CHECK_NEAR(g.stored.cy, 640.1, 1e-3);
	CHECK_NEAR(g.baseline_mm, 15.23, 1e-3);

	// Metadata: front, the portrait eye size, a near subject converged at a
	// POSITIVE disparity (file sign: x_left - x_right; the phone measured
	// +19..+23 px for a head at the bottom of the frame, about +0.03 eye widths).
	CaptureFacts f;
	f.front = true;
	f.camera_name = "3D Camera";
	f.eye_w = l.eye_w;
	f.eye_h = l.eye_h;
	f.stored = g.stored;
	f.baseline_mm = g.baseline_mm;
	f.turn180 = turn;
	f.conv.valid = true;
	f.conv.c = 21.0f / 720.0f;
	f.conv.range_valid = true;
	f.conv.near_d = 23.0f / 720.0f;
	f.conv.far_d = 1.0f / 720.0f;
	f.pixel_source = "stream";
	const dxrmedia::StereoMeta s = stereo_meta_of(f);
	CHECK(s.facing == "front");
	CHECK(s.eyeWidth && *s.eyeWidth == 720 && s.eyeHeight && *s.eyeHeight == 1280);
	CHECK(s.convergence && *s.convergence > 0.0);
	CHECK(s.disparityNear && s.disparityFar && *s.disparityNear > *s.disparityFar);
	// Z = fx * B / (c * W) = 689.4 * 15.23 / 21 = 500 mm.
	CHECK(s.convergenceDistanceMm && std::fabs(*s.convergenceDistanceMm - 689.4 * 15.23 / 21.0) < 0.5);
	CHECK(s.focalFrac && std::fabs(*s.focalFrac - 689.4 / 720.0) < 1e-4);
	CHECK(s.cxFrac && std::fabs(*s.cxFrac - 314.0 / 720.0) < 1e-4);
	CHECK(s.cyFrac && std::fabs(*s.cyFrac - 640.1 / 1280.0) < 1e-4);
}

// The part of an eye a filling viewfinder shows: one centred window, both eyes.
static void
test_aspect_window()
{
	// The tablet's rear Full still on the 16:10 screen: 4096x3072 -> 4096x2560, 256 rows off each end.
	StoredWindow w = aspect_window(4096, 3072, 1.6);
	CHECK(w.out_w == 4096 && w.out_h == 2560);
	CHECK_NEAR(w.crop_x, 0.0, 1e-9);
	CHECK_NEAR(w.crop_y, 256.0, 1e-9);
	CHECK_NEAR(w.scale, 1.0, 1e-12);
	// The float the app has (2560 / 1600 as a float) gives the same.
	w = aspect_window(4096, 3072, (double)(2560.0f / 1600.0f));
	CHECK(w.out_w == 4096 && w.out_h == 2560);
	w = aspect_window(1920, 1440, 1.6);
	CHECK(w.out_w == 1920 && w.out_h == 1200 && w.crop_y == 120.0);
	w = aspect_window(1280, 960, 1.6);
	CHECK(w.out_w == 1280 && w.out_h == 800 && w.crop_y == 80.0);
	// No shape, or the eye's own: the whole eye.
	w = aspect_window(4096, 3072, 0);
	CHECK(w.out_w == 4096 && w.out_h == 3072 && w.crop_x == 0 && w.crop_y == 0);
	w = aspect_window(4096, 3072, 4.0 / 3.0);
	CHECK(w.out_w == 4096 && w.out_h == 3072 && w.crop_y == 0);
	// An eye wider than the screen (a 16:9 eye on a 16:10 screen): the sides go, evenly, even width.
	w = aspect_window(1280, 720, 1.6);
	CHECK(w.out_w == 1152 && w.out_h == 720);
	CHECK_NEAR(w.crop_x, 64.0, 1e-9);
	// A portrait eye on a taller portrait screen (9:16 on 9:20): the sides go.
	w = aspect_window(720, 1280, 1080.0 / 2400.0);
	CHECK(w.out_w == 576 && w.out_h == 1280 && w.crop_x == 72.0);

	// BOTH eyes get the same window: a stored pixel reads the same rectified
	// (x, y) in the left and in the right eye, so rows stay aligned and a point
	// at infinity keeps one x (FORMAT.md section 0), also after a half turn.
	const StoredWindow c = aspect_window(4096, 3072, 1.6);
	for (bool turn : {false, true}) {
		const EyeMap l = stored_eye_map(0, c, turn), r = stored_eye_map(1, c, turn);
		CHECK(l.src_eye != r.src_eye);
		CHECK(l.ax == r.ax && l.bx == r.bx && l.ay == r.ay && l.by == r.by);
	}
	// The window is the centre of the eye: stored (0, 0) is rectified (0, 256); the last row 2815.
	const EyeMap m = stored_eye_map(0, c, false);
	CHECK_NEAR(m.ax * 0 + m.bx, 0.0, 1e-4);
	CHECK_NEAR(m.ay * 0 + m.by, 256.0, 1e-4);
	CHECK_NEAR(m.ay * 2559 + m.by, 2815.0, 1e-3);
	// The stored pinhole: the focal length unchanged, cy moved by the rows cut; FocalFrac (fx / W) unchanged.
	Rectification rc;
	rc.valid = true;
	rc.width = 4096, rc.height = 3072;
	rc.f = 3000, rc.cx = 2040, rc.cy = 1530;
	const Pinhole whole = stored_pinhole(rc, full_window(4096, 3072), false), cut = stored_pinhole(rc, c, false);
	CHECK(cut.valid && cut.w == 4096 && cut.h == 2560);
	CHECK_NEAR(cut.fx, whole.fx, 1e-9);
	CHECK_NEAR(cut.cx, whole.cx, 1e-9);
	CHECK_NEAR(cut.cy, whole.cy - 256.0, 1e-9);
	// Disparities are fractions of the eye's WIDTH: unchanged when only rows are cut, larger when the sides are.
	CHECK_NEAR(window_disparity_scale(c, 4096), 1.0, 1e-12);
	CHECK_NEAR(disparity_scale(whole, cut), 1.0, 1e-12);
	CHECK_NEAR(window_disparity_scale(aspect_window(1280, 720, 1.6), 1280), 1280.0 / 1152.0, 1e-12);
}

// A clip: cut to the screen's shape first, then the encoder's limits.
static void
test_layout_shape()
{
	VideoLimits lim;
	SbsLayout l = choose_sbs_layout(1920, 1440, lim, 1.6);
	CHECK(l.valid && l.eye_w == 1920 && l.eye_h == 1200 && l.width == 3840 && l.height == 1200);
	CHECK(!l.scaled && l.cropped);
	CHECK_NEAR(l.window.crop_y, 120.0, 1e-9);
	CHECK_NEAR(l.window.crop_x, 0.0, 1e-9);
	l = choose_sbs_layout(1280, 960, lim, 1.6);
	CHECK(l.valid && l.eye_w == 1280 && l.eye_h == 800 && !l.scaled);
	// No shape: as before.
	l = choose_sbs_layout(1920, 1440, lim);
	CHECK(l.valid && l.eye_w == 1920 && l.eye_h == 1440 && !l.cropped);
	// A cut eye too large for the encoder: scaled after the cut, the window still centred on the eye.
	l = choose_sbs_layout(4096, 3072, lim, 1.6);
	CHECK(l.valid && l.scaled && l.cropped);
	CHECK((uint64_t)l.width * l.height <= lim.max_pixels);
	CHECK_NEAR((double)l.eye_w / l.eye_h, 1.6, 0.01);
	CHECK_NEAR(l.window.crop_y + l.eye_h / l.window.scale * 0.5, 1536.0, 1e-6);
	CHECK_NEAR(l.window.crop_x + l.eye_w / l.window.scale * 0.5, 2048.0, 1e-6);
	// The 16-aligned retry keeps the shape cut: 1200 -> 1200 (already a multiple), 800 -> 800.
	lim.align = 16;
	l = choose_sbs_layout(1920, 1440, lim, 1.6);
	CHECK(l.eye_w == 1920 && l.eye_h == 1200);
}

int
main()
{
	test_aspect_window();
	test_layout_shape();
	test_raw_turn();
	test_rect_turn();
	test_still();
	test_identity();
	test_disparity_scale();
	test_window_scale();
	test_unknown_pinhole();
	test_layout();
	test_stored_map();
	test_portrait_session();
	return CHECK_DONE();
}
