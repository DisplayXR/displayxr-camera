// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Viewfinder geometry: orientation, eye order under a half turn, the
 *         selfie mirror, the fill crop and the direction of the convergence
 *         shift.
 */

#include "view_math.h"

#include <cmath>
#include <initializer_list>
#include <cstdio>

using namespace dxrcam;

static int g_fail = 0;
#define CHECK(cond)                                                                                                    \
	do {                                                                                                           \
		if (!(cond)) {                                                                                         \
			std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)
#define CHECK_NEAR(a, b)                                                                                               \
	do {                                                                                                           \
		const double _a = (a), _b = (b);                                                                       \
		if (!(std::fabs(_a - _b) <= 1e-5)) {                                                                   \
			std::printf("  FAIL %s:%d: %s = %.6f, expected %.6f\n", __FILE__, __LINE__, #a, _a, _b);       \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)

static ViewParams
base()
{
	ViewParams p;
	p.eye_w = 1280;
	p.eye_h = 720;
	p.canvas_aspect = 1280.0f / 720.0f;
	return p;
}

#define CHECK_NEAR_T(a, b, tol)                                                                                        \
	do {                                                                                                           \
		const double _a = (a), _b = (b);                                                                       \
		if (!(std::fabs(_a - _b) <= (tol))) {                                                                  \
			std::printf("  FAIL %s:%d: %s = %.6f, expected %.6f\n", __FILE__, __LINE__, #a, _a, _b);       \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)

// The picture laid out in a part of the canvas (the whole picture beside the rail).
static void
test_area()
{
	// A 4:3 eye fitted in a 4:3 area of a 16:10 canvas, against the right-hand rail.
	ViewParams p;
	p.eye_w = 1920, p.eye_h = 1440;
	p.canvas_aspect = 1.6f;
	p.fit = true;
	p.area.w = (4.0f / 3.0f) / 1.6f;
	p.area.x = 0.9f - p.area.w;
	const ViewMapping m = compute_view_mapping(p);
	CHECK_NEAR_T(m.visible_u, 1.0, 1e-5);
	CHECK_NEAR_T(m.visible_v, 1.0, 1e-5);
	// The area's corners are the picture's corners; outside it there is no picture.
	float s = 0, t = 0;
	CHECK(sample_source(m.eye[0], p.area.x + 1e-4f, 1e-4f, &s, &t));
	CHECK_NEAR_T(s, 0.0, 1e-3); // the left half's left edge
	CHECK_NEAR_T(t, 0.0, 1e-3);
	CHECK(sample_source(m.eye[0], p.area.x + p.area.w - 1e-4f, 1.0f - 1e-4f, &s, &t));
	CHECK_NEAR_T(s, 0.5, 1e-3);
	CHECK_NEAR_T(t, 1.0, 1e-3);
	CHECK(sample_source(m.eye[1], p.area.x + p.area.w * 0.5f, 0.5f, &s, &t));
	CHECK_NEAR_T(s, 0.75, 1e-4); // the right half's centre
	CHECK(!sample_source(m.eye[0], p.area.x - 0.01f, 0.5f, &s, &t));
	CHECK(!sample_source(m.eye[0], p.area.x + p.area.w + 0.01f, 0.5f, &s, &t));
	// Taps and the reticle go through the area both ways; with a convergence and a mirror too.
	for (int k = 0; k < 4; k++) {
		ViewParams q = p;
		q.convergence = (k & 1) ? 0.02f : 0.0f;
		q.mirror = (k & 2) != 0;
		float u = 0, v = 0, cx = 0, cy = 0;
		canvas_to_upright_left(q, q.area.x + q.area.w * 0.25f, 0.75f, &u, &v);
		CHECK_NEAR_T(v, 0.75, 1e-5);
		CHECK_NEAR_T(u, (q.mirror ? 0.75 : 0.25) + 0.5 * q.convergence, 1e-5);
		upright_left_to_canvas(q, u, v, &cx, &cy);
		CHECK_NEAR_T(cx, q.area.x + q.area.w * 0.25f, 1e-5);
		CHECK_NEAR_T(cy, 0.75, 1e-5);
		// A point of the canvas beside the area is outside the picture.
		canvas_to_upright_left(q, q.area.x - 0.05f, 0.5f, &u, &v);
		CHECK(u < 0.0f || u > 1.0f);
	}
	// The viewfinder's edge crop in an area off the canvas's centre (the 4:3
	// framing): the enlarged picture stays inside the area in BOTH eyes, and a
	// convergence past the crop narrows the area the same in both eyes.
	for (int k = 0; k < 2; k++) {
		ViewParams q = p;
		q.edge_crop = kViewfinderEdgeCrop;
		q.convergence = k == 0 ? 0.02f : 0.08f;
		const ViewMapping mq = compute_view_mapping(q);
		CHECK(mq.edge_crop > 0.0f);
		for (int e = 0; e < 2; e++) {
			CHECK(!sample_source(mq.eye[e], q.area.x - 1e-3f, 0.5f, &s, &t));
			CHECK(!sample_source(mq.eye[e], q.area.x + q.area.w + 1e-3f, 0.5f, &s, &t));
			CHECK(sample_source(mq.eye[e], q.area.x + q.area.w * 0.5f, 0.5f, &s, &t));
		}
		// Where one eye has picture the other has it too (no strip seen by one eye).
		for (int i = 1; i < 200; i++) {
			const float x = q.area.x + q.area.w * (float)i / 200.0f;
			const bool l = sample_source(mq.eye[0], x, 0.5f, &s, &t);
			const bool r = sample_source(mq.eye[1], x, 0.5f, &s, &t);
			CHECK(l == r);
		}
	}
	// The default area is the whole canvas: the mapping is what it was.
	ViewParams d;
	d.eye_w = 1920, d.eye_h = 1440;
	d.canvas_aspect = 1.6f;
	const ViewMapping md = compute_view_mapping(d);
	CHECK_NEAR_T(md.visible_u, 1.0, 1e-6);
	CHECK_NEAR_T(md.visible_v, (4.0 / 3.0) / 1.6, 1e-6); // fill: 83.3 % of the picture's height shows
	CHECK_NEAR_T(md.eye[0].a[0], 1.0, 1e-6);
	CHECK_NEAR_T(md.eye[0].a[4], (4.0 / 3.0) / 1.6, 1e-6);
	// What the filling viewfinder shows is what aspect_window stores: rows 1/12 .. 11/12 of the eye.
	CHECK(sample_source(md.eye[0], 0.5f, 0.0f, &s, &t));
	CHECK_NEAR_T(t, 120.0 / 1440.0, 1e-5);
	CHECK(sample_source(md.eye[0], 0.5f, 1.0f, &s, &t));
	CHECK_NEAR_T(t, 1320.0 / 1440.0, 1e-5);
}

int
main()
{
	test_area();
	std::printf("orientation (Camera2 rule)\n");
	// The tablet NP02J (portrait-natural, used landscape): rear pair reported 90,
	// held landscape both ways.
	CHECK(upright_rotation(90, 1, Facing::Rear, true, 1920, 1440) == 0);
	CHECK(upright_rotation(90, 3, Facing::Rear, true, 1920, 1440) == 180);
	CHECK(upright_rotation(90, 0, Facing::Rear, true, 1920, 1440) == 90);
	// Front pair reported 270.
	CHECK(upright_rotation(270, 1, Facing::Front, true, 1280, 720) == 0);
	CHECK(upright_rotation(270, 3, Facing::Front, true, 1280, 720) == 180);
	// A reported orientation wins over the eye's shape.
	CHECK(upright_rotation(90, 1, Facing::Rear, true, 720, 1280) == 0);
	// Unknown, landscape eyes: the CDD rule on a portrait-natural device (a
	// quarter turn, rear 90 / front 270), none on a landscape-natural one. These
	// are the results the app had before the eye's shape was looked at.
	CHECK(upright_rotation(-1, 1, Facing::Rear, true, 1280, 720) == 0);
	CHECK(upright_rotation(-1, 1, Facing::Front, true, 1280, 720) == 0);
	CHECK(upright_rotation(-1, 3, Facing::Front, true, 1280, 720) == 180);
	CHECK(upright_rotation(-1, 0, Facing::Rear, false, 1280, 720) == 0);
	CHECK(upright_rotation(-1, 2, Facing::Front, false, 1280, 720) == 180);

	std::printf("unknown orientation: the eye's long axis follows the device's\n");
	// The phone (portrait-natural 1080x2400, front pair only, spec 7 runtime):
	// 720x1280 eyes, measured upright in portrait with disparity along x.
	CHECK(effective_frame_orientation(-1, 720, 1280, Facing::Front, true) == 0);
	CHECK(effective_frame_orientation(-1, 720, 1280, Facing::Rear, true) == 0);
	CHECK(upright_rotation(-1, 0, Facing::Front, true, 720, 1280) == 0);   // held portrait: as delivered
	CHECK(upright_rotation(-1, 2, Facing::Front, true, 720, 1280) == 180); // upside down: half turn
	CHECK(upright_rotation(-1, 1, Facing::Front, true, 720, 1280) == 90);  // landscape: no stereo
	CHECK(upright_rotation(-1, 3, Facing::Rear, true, 720, 1280) == 90);
	// Landscape eyes on a portrait-natural device, portrait eyes on a
	// landscape-natural one: a quarter turn.
	CHECK(effective_frame_orientation(-1, 1280, 720, Facing::Rear, true) == 90);
	CHECK(effective_frame_orientation(-1, 1280, 720, Facing::Front, true) == 270);
	CHECK(effective_frame_orientation(-1, 720, 1280, Facing::Rear, false) == 90);
	CHECK(effective_frame_orientation(-1, 720, 1280, Facing::Front, false) == 270);
	CHECK(effective_frame_orientation(-1, 1280, 720, Facing::Front, false) == 0);
	// Square / unknown size: as matching.
	CHECK(effective_frame_orientation(-1, 1024, 1024, Facing::Rear, true) == 0);
	CHECK(effective_frame_orientation(-1, 0, 0, Facing::Rear, false) == 0);
	// Reported values are snapped and kept.
	CHECK(effective_frame_orientation(270, 720, 1280, Facing::Front, true) == 270);
	CHECK(effective_frame_orientation(-90 + 360 * 2, 720, 1280, Facing::Front, true) == 270);

	std::printf("screen topology: the class in which the baseline is horizontal\n");
	CHECK(screen_class_of(0, true) == ScreenClass::Portrait);
	CHECK(screen_class_of(2, true) == ScreenClass::Portrait);
	CHECK(screen_class_of(1, true) == ScreenClass::Landscape);
	CHECK(screen_class_of(3, true) == ScreenClass::Landscape);
	CHECK(screen_class_of(0, false) == ScreenClass::Landscape);
	CHECK(screen_class_of(1, false) == ScreenClass::Portrait);
	// The tablet NP02J, exactly as its runtime and its activity report it (saved
	// tablet logs): portrait-natural (the Kotlin side reads the panel at
	// rotation 0), used landscape (ROTATION_90 / ROTATION_270, window 2560x1600),
	// rear pair orientation 90 with 1920x1440 eyes, front pair 270 with
	// 1280x960 eyes. The class is landscape and the turns are the ones the old
	// code gave (Camera2 rule: rear S - R, front S + R), confirmed upright on
	// the panel by eye.
	{
		const bool tablet_natural_portrait = true;
		CHECK(stereo_screen_class(effective_frame_orientation(90, 1920, 1440, Facing::Rear, tablet_natural_portrait),
		                          tablet_natural_portrait) == ScreenClass::Landscape);
		CHECK(stereo_screen_class(effective_frame_orientation(270, 1280, 960, Facing::Front, tablet_natural_portrait),
		                          tablet_natural_portrait) == ScreenClass::Landscape);
		CHECK(screen_class_of(1, tablet_natural_portrait) == ScreenClass::Landscape);
		CHECK(screen_class_of(3, tablet_natural_portrait) == ScreenClass::Landscape);
		// ROTATION_90: rear 90 - 90 = 0, front 270 + 90 = 0.
		CHECK(upright_rotation(90, 1, Facing::Rear, tablet_natural_portrait, 1920, 1440) == 0);
		CHECK(upright_rotation(270, 1, Facing::Front, tablet_natural_portrait, 1280, 960) == 0);
		// ROTATION_270: rear 90 - 270 = 180, front 270 + 270 = 180 (the half turn).
		CHECK(upright_rotation(90, 3, Facing::Rear, tablet_natural_portrait, 1920, 1440) == 180);
		CHECK(upright_rotation(270, 3, Facing::Front, tablet_natural_portrait, 1280, 960) == 180);
		// Stereo in both, as the old code drew it.
		for (uint32_t r : {1u, 3u}) {
			ViewParams vp;
			vp.eye_w = 1920;
			vp.eye_h = 1440;
			vp.rotation_cw = upright_rotation(90, r, Facing::Rear, tablet_natural_portrait, 1920, 1440);
			CHECK(compute_view_mapping(vp).stereo);
		}
		// The rule reads only these run-time facts: the same inputs with any eye
		// size give the same answers (a reported orientation wins).
		CHECK(upright_rotation(90, 1, Facing::Rear, tablet_natural_portrait, 720, 1280) == 0);
		CHECK(upright_rotation(270, 3, Facing::Front, tablet_natural_portrait, 960, 1280) == 180);
	}
	// A landscape-natural device whose pairs are upright in landscape: frames
	// reported 0, or unknown with landscape eyes -> landscape, both facings,
	// upright at ROTATION_0 and a half turn at ROTATION_180.
	for (Facing f : {Facing::Rear, Facing::Front}) {
		CHECK(stereo_screen_class(0, false) == ScreenClass::Landscape);
		CHECK(stereo_screen_class(effective_frame_orientation(-1, 1920, 1440, f, false), false) ==
		      ScreenClass::Landscape);
		CHECK(stereo_screen_class(effective_frame_orientation(-1, 1280, 720, f, false), false) ==
		      ScreenClass::Landscape);
		// Upright at ROTATION_0, a half turn at ROTATION_180.
		CHECK(upright_rotation(0, 0, f, false, 1280, 720) == 0);
		CHECK(upright_rotation(-1, 0, f, false, 1280, 720) == 0);
		CHECK(upright_rotation(-1, 2, f, false, 1920, 1440) == 180);
		CHECK(upright_rotation(0, 2, f, false, 1920, 1440) == 180);
	}
	CHECK(stereo_screen_class(180, false) == ScreenClass::Landscape);
	// A portrait-natural device with landscape eyes of unknown orientation (the
	// tablet on a runtime that does not say): landscape as well.
	CHECK(stereo_screen_class(90, true) == ScreenClass::Landscape);
	CHECK(stereo_screen_class(270, true) == ScreenClass::Landscape);
	CHECK(stereo_screen_class(effective_frame_orientation(-1, 1280, 720, Facing::Rear, true), true) ==
	      ScreenClass::Landscape);
	CHECK(stereo_screen_class(effective_frame_orientation(-1, 1280, 720, Facing::Front, true), true) ==
	      ScreenClass::Landscape);
	// Phone (portrait-natural, pair side by side when held portrait) -> portrait.
	CHECK(stereo_screen_class(effective_frame_orientation(-1, 720, 1280, Facing::Front, true), true) ==
	      ScreenClass::Portrait);
	CHECK(stereo_screen_class(0, true) == ScreenClass::Portrait);
	CHECK(stereo_screen_class(180, true) == ScreenClass::Portrait);
	// A frame turned a quarter into the natural orientation: the other class.
	CHECK(stereo_screen_class(90, false) == ScreenClass::Portrait);
	CHECK(stereo_screen_class(270, false) == ScreenClass::Portrait);
	// The class and the view agree: in the chosen class every display rotation
	// shows the pair turned 0 or 180 (stereo), in the other a quarter (mono).
	for (bool natural_portrait : {false, true}) {
		for (Facing f : {Facing::Rear, Facing::Front}) {
			for (int32_t reported : {-1, 0, 90, 180, 270}) {
				for (uint32_t ew : {720u, 1280u}) {
					const uint32_t eh = ew == 720u ? 1280u : 720u;
					const int32_t s = effective_frame_orientation(reported, ew, eh, f, natural_portrait);
					const ScreenClass want = stereo_screen_class(s, natural_portrait);
					for (uint32_t r = 0; r < 4; r++) {
						const uint32_t rot = upright_rotation(reported, r, f, natural_portrait, ew, eh);
						ViewParams vp;
						vp.eye_w = ew;
						vp.eye_h = eh;
						vp.rotation_cw = rot;
						const bool stereo = compute_view_mapping(vp).stereo;
						CHECK(stereo == (screen_class_of(r, natural_portrait) == want));
					}
				}
			}
		}
	}
	// The phone held portrait: a portrait upright eye, stereo.
	{
		StreamIdentity phone{true, 1, Facing::Front, -1};
		ViewParams vp = view_for_stream(phone, 720, 1280, 0, true, 1080.0f / (2400.0f - 346.5f), 0.0f);
		const ViewMapping m = compute_view_mapping(vp);
		CHECK(vp.rotation_cw == 0 && vp.mirror);
		CHECK(m.stereo);
		CHECK_NEAR(m.upright_w, 720);
		CHECK_NEAR(m.upright_h, 1280);
		// Mirrored selfie: the displayed left eye shows the right lens (half 1), flipped.
		CHECK(m.eye[0].source_half == 1 && m.eye[1].source_half == 0);
	}

	float s = 0, t = 0;
	std::printf("upright: left eye samples the left half\n");
	{
		ViewMapping m = compute_view_mapping(base());
		CHECK(m.stereo);
		CHECK(m.eye[0].source_half == 0 && m.eye[1].source_half == 1);
		CHECK(sample_source(m.eye[0], 0.5f, 0.5f, &s, &t));
		CHECK_NEAR(s, 0.25);
		CHECK_NEAR(t, 0.5);
		CHECK(sample_source(m.eye[1], 0.0f, 0.0f, &s, &t));
		CHECK_NEAR(s, 0.5);
		CHECK_NEAR(t, 0.0);
	}

	std::printf("half turn: the halves swap and each eye is turned\n");
	{
		ViewParams p = base();
		p.rotation_cw = 180;
		ViewMapping m = compute_view_mapping(p);
		CHECK(m.eye[0].source_half == 1 && m.eye[1].source_half == 0);
		CHECK(sample_source(m.eye[0], 0.25f, 0.1f, &s, &t));
		CHECK_NEAR(s, 0.5 + 0.5 * 0.75); // half 1, column 1 - 0.25
		CHECK_NEAR(t, 0.9);
	}

	std::printf("quarter turn: no stereo, both eyes one lens\n");
	{
		ViewParams p = base();
		p.rotation_cw = 90;
		p.canvas_aspect = 720.0f / 1280.0f;
		ViewMapping m = compute_view_mapping(p);
		CHECK(!m.stereo);
		CHECK(m.eye[0].source_half == 0 && m.eye[1].source_half == 0);
		// Upright top-left came from the source's bottom-left (turned clockwise).
		CHECK(sample_source(m.eye[0], 0.0f, 0.0f, &s, &t));
		CHECK_NEAR(s, 0.0);
		CHECK_NEAR(t, 1.0);
	}

	std::printf("selfie mirror: each eye flipped AND the eyes swapped\n");
	{
		ViewParams p = base();
		p.mirror = true;
		ViewMapping m = compute_view_mapping(p);
		CHECK(m.eye[0].source_half == 1 && m.eye[1].source_half == 0);
		CHECK(sample_source(m.eye[0], 0.1f, 0.5f, &s, &t));
		CHECK_NEAR(s, 0.5 + 0.5 * 0.9);
	}

	std::printf("convergence: left view moves by -c/2, right by +c/2\n");
	{
		ViewParams p = base();
		p.convergence = 0.1f;
		ViewMapping m = compute_view_mapping(p);
		// A scene point at content x shows on the left tile at x - c/2.
		CHECK(sample_source(m.eye[0], 0.45f, 0.5f, &s, &t));
		CHECK_NEAR(s, 0.5 * 0.5); // content 0.5
		CHECK(sample_source(m.eye[1], 0.55f, 0.5f, &s, &t));
		CHECK_NEAR(s, 0.5 + 0.5 * 0.5);
		// So a point at disparity d = c (x_left - x_right = c) lands on the same
		// tile position in both eyes: zero on-screen disparity.
		const float xl = 0.55f, xr = xl - 0.1f; // content positions, d = 0.1
		float sl, sr;
		CHECK(sample_source(m.eye[0], xl - 0.05f, 0.5f, &sl, &t));
		CHECK(sample_source(m.eye[1], xr + 0.05f, 0.5f, &sr, &t));
		CHECK_NEAR(sl * 2.0, xl);
		CHECK_NEAR(sr * 2.0 - 1.0, xr);
		// The uncovered edge is black.
		CHECK(!sample_source(m.eye[0], 0.99f, 0.5f, &s, &t));
	}

	// Where a scene point at upright-eye position u (of upright eye k) lands on
	// the source frame (whole SBS UV), at a given turn.
	auto source_of = [](uint32_t rot, uint32_t k, float u, float v, float *s_, float *t_) {
		const uint32_t half = rot == 180 ? 1u - k : k;
		const float hs = rot == 180 ? 1.0f - u : u, ht = rot == 180 ? 1.0f - v : v;
		*s_ = 0.5f * ((float)half + hs);
		*t_ = ht;
	};
	// The canvas x at which displayed eye e shows source point s (row y fixed).
	auto canvas_x_of = [](const EyeSampling &e, float s_) {
		const float hs = 2.0f * s_ - (float)e.source_half;
		return (hs - e.a[2] - e.a[1] * 0.5f) / e.a[0];
	};

	std::printf("on-screen disparity is d - c, mirrored or not, at every half turn\n");
	for (uint32_t rot : {0u, 180u}) {
		for (bool mirror : {false, true}) {
			ViewParams p = base();
			p.rotation_cw = rot;
			p.mirror = mirror;
			p.canvas_aspect = 1.6f; // with the fill crop
			p.convergence = 0.04f;
			const ViewMapping m = compute_view_mapping(p);
			const float d = 0.07f, u0 = 0.55f, u1 = u0 - d; // x_right = x_left - d
			float s0, s1, t0, t1;
			source_of(rot, 0, u0, 0.5f, &s0, &t0);
			source_of(rot, 1, u1, 0.5f, &s1, &t1);
			// Which displayed eye shows which upright eye.
			const uint32_t shows_u0 = mirror ? 1 : 0;
			const float x0 = canvas_x_of(m.eye[shows_u0], s0);
			const float x1 = canvas_x_of(m.eye[1 - shows_u0], s1);
			const float xl = shows_u0 == 0 ? x0 : x1, xr = shows_u0 == 0 ? x1 : x0;
			const float on_screen = xl - xr; // displayed left minus displayed right, canvas widths
			std::printf("  turn %3u mirror %d: on-screen %.5f\n", rot, (int)mirror, on_screen);
			CHECK_NEAR(on_screen, (d - p.convergence) / m.visible_u);
			// and the samplers agree: each displayed eye reads that source point there
			float s, t;
			CHECK(sample_source(m.eye[shows_u0], x0, 0.5f, &s, &t));
			CHECK_NEAR(s, s0);
		}
	}

	std::printf("tap aim: the U0 point shown under the finger, mirrored or not, every turn; reticle round trip\n");
	for (uint32_t rot : {0u, 180u}) {
		for (bool mirror : {false, true}) {
			for (float x : {0.2f, 0.5f, 0.8f}) {
				ViewParams p = base();
				p.rotation_cw = rot;
				p.mirror = mirror;
				p.canvas_aspect = 1.6f;
				p.convergence = 0.04f;
				const ViewMapping m = compute_view_mapping(p);
				float u, v;
				canvas_to_upright_left(p, x, 0.3f, &u, &v);
				// The displayed eye that shows U0 samples U0's (u, v) at this point.
				float s, t, es, et;
				CHECK(sample_source(m.eye[mirror ? 1 : 0], x, 0.3f, &s, &t));
				source_of(rot, 0, u, v, &es, &et);
				CHECK_NEAR(s, es);
				CHECK_NEAR(t, et);
				float cx, cy;
				upright_left_to_canvas(p, u, v, &cx, &cy);
				CHECK_NEAR(cx, x);
				CHECK_NEAR(cy, 0.3);
			}
		}
	}

	std::printf("the common window (Review): both eyes fill the picture's rectangle with the region both have\n");
	{
		// 4:3 stills and 16:9 clips on a 16:10 canvas (pillarbox / letterbox),
		// a canvas of the picture's own shape, and a portrait window.
		struct Shape
		{
			uint32_t w, h;
			float canvas;
		};
		const Shape shapes[] = {{4096, 3072, 1.6f}, {1920, 1080, 1.6f}, {1600, 1000, 1.6f}, {1920, 1080, 0.625f}};
		for (const Shape &sh : shapes) {
			for (float c : {-0.05f, -0.02f, 0.0f, 0.03f, 0.10f, 0.15f}) {
				for (uint32_t rot : {0u, 180u}) {
					for (bool mirror : {false, true}) {
						ViewParams p;
						p.eye_w = sh.w;
						p.eye_h = sh.h;
						p.canvas_aspect = sh.canvas;
						p.fit = true;
						p.rotation_cw = rot;
						p.mirror = mirror;
						ViewParams plain = p; // the picture's rectangle, no shift, no crop
						const ViewMapping m0 = compute_view_mapping(plain);
						p.convergence = c;
						p.edge_crop = edge_crop_for(c);
						const ViewMapping m = compute_view_mapping(p);
						const float w = std::fabs(c);
						CHECK_NEAR(m.edge_crop, w);
						// A uniform enlargement by 1 / (1 - w): the shape is kept.
						CHECK_NEAR(m.visible_u, m0.visible_u * (1.0f - w));
						CHECK_NEAR(m.visible_v, m0.visible_v * (1.0f - w));
						// The picture's rectangle on the canvas is the one it had.
						const float hx = 0.5f / m0.visible_u, hy = 0.5f / m0.visible_v;
						CHECK_NEAR(m.eye[0].clip[0], hx);
						CHECK_NEAR(m.eye[0].clip[1], hy);
						CHECK_NEAR(m.eye[1].clip[0], hx);
						CHECK_NEAR(m.eye[1].clip[1], hy);
						// Every point: inside the rectangle BOTH eyes have
						// picture, outside it NEITHER has (nothing is seen by
						// one eye only).
						int both = 0, none = 0;
						for (int iy = 0; iy <= 40; iy++) {
							for (int ix = 0; ix <= 80; ix++) {
								const float x = ix / 80.0f, y = iy / 40.0f;
								const float dx = std::fabs(x - 0.5f) - hx, dy = std::fabs(y - 0.5f) - hy;
								if (std::fabs(dx) < 1e-3f || std::fabs(dy) < 1e-3f) {
									continue; // on the frame itself
								}
								float s, t;
								const bool l = sample_source(m.eye[0], x, y, &s, &t);
								const bool r = sample_source(m.eye[1], x, y, &s, &t);
								CHECK(l == r);
								CHECK(l == (dx < 0 && dy < 0));
								both += l && r;
								none += !l && !r;
							}
						}
						CHECK(both > 0);
						// The frame's edges are the common region's: across the
						// rectangle the two eyes together read content from
						// 0 to 1, each 1 - w of it, w cut from the height too.
						float sl0, sl1, sr0, sr1, t0, t1, tt;
						const float e = 1e-4f;
						CHECK(sample_source(m.eye[0], 0.5f - hx + e, 0.5f, &sl0, &tt));
						CHECK(sample_source(m.eye[0], 0.5f + hx - e, 0.5f, &sl1, &tt));
						CHECK(sample_source(m.eye[1], 0.5f - hx + e, 0.5f, &sr0, &tt));
						CHECK(sample_source(m.eye[1], 0.5f + hx - e, 0.5f, &sr1, &tt));
						// source s spans half the SBS frame per eye: back to 0..1 of the eye.
						auto in_eye = [](float s) { return s < 0.5f ? 2.0f * s : 2.0f * s - 1.0f; };
						const float l0 = in_eye(sl0), l1 = in_eye(sl1), r0 = in_eye(sr0), r1 = in_eye(sr1);
						CHECK(std::fabs(std::fabs(l1 - l0) - (1.0f - w)) < 1e-3f);
						CHECK(std::fabs(std::fabs(r1 - r0) - (1.0f - w)) < 1e-3f);
						const float lo = std::fmin(std::fmin(l0, l1), std::fmin(r0, r1));
						const float hi = std::fmax(std::fmax(l0, l1), std::fmax(r0, r1));
						CHECK(lo < 1e-3f && hi > 1.0f - 1e-3f);
						CHECK(sample_source(m.eye[0], 0.5f, 0.5f - hy + e, &tt, &t0));
						CHECK(sample_source(m.eye[0], 0.5f, 0.5f + hy - e, &tt, &t1));
						CHECK(std::fabs(std::fmin(t0, t1) - 0.5f * w) < 1e-3f);
						CHECK(std::fabs(std::fmax(t0, t1) - (1.0f - 0.5f * w)) < 1e-3f);
					}
				}
			}
		}
	}

	std::printf("the common window: on-screen disparity is (d - c) enlarged, a point at d = c stays on the glass\n");
	for (float c : {-0.04f, 0.06f}) {
		ViewParams p = base();
		p.canvas_aspect = 1.6f;
		p.fit = true;
		p.convergence = c;
		p.edge_crop = edge_crop_for(c);
		const ViewMapping m = compute_view_mapping(p);
		for (float d : {c, 0.09f}) {
			const float u0 = 0.55f, u1 = u0 - d;
			float s0, s1, t0, t1;
			source_of(0, 0, u0, 0.5f, &s0, &t0);
			source_of(0, 1, u1, 0.5f, &s1, &t1);
			const float on_screen = canvas_x_of(m.eye[0], s0) - canvas_x_of(m.eye[1], s1);
			CHECK_NEAR(on_screen, (d - c) / m.visible_u);
		}
	}

	std::printf("the common window: a tap aims at the point shown under it, and comes back (round trip)\n");
	for (float c : {-0.05f, 0.03f, 0.12f, 0.25f}) {
		for (uint32_t rot : {0u, 180u}) {
			for (bool mirror : {false, true}) {
				for (float x : {0.2f, 0.5f, 0.8f}) {
					ViewParams p = base();
					p.rotation_cw = rot;
					p.mirror = mirror;
					p.canvas_aspect = 1.6f;
					p.fit = true;
					p.convergence = c;
					p.edge_crop = edge_crop_for(c);
					const ViewMapping m = compute_view_mapping(p);
					float u, v;
					canvas_to_upright_left(p, x, 0.4f, &u, &v);
					float s, t, es, et;
					if (sample_source(m.eye[mirror ? 1 : 0], x, 0.4f, &s, &t)) {
						source_of(rot, 0, u, v, &es, &et);
						CHECK_NEAR(s, es);
						CHECK_NEAR(t, et);
					}
					float cx, cy;
					upright_left_to_canvas(p, u, v, &cx, &cy);
					CHECK_NEAR(cx, x);
					CHECK_NEAR(cy, 0.4);
				}
			}
		}
	}

	std::printf("the common window: the enlargement is limited; past it the frame narrows, the same in both eyes\n");
	{
		CHECK_NEAR(edge_crop_for(0.03f), 0.03);
		CHECK_NEAR(edge_crop_for(-0.03f), 0.03);
		CHECK_NEAR(edge_crop_for(0.0f), 0.0);
		CHECK_NEAR(edge_crop_for(0.30f), kEdgeCropMax);
		CHECK_NEAR(edge_crop_for(-0.40f), kEdgeCropMax);
		for (float c : {0.30f, -0.22f}) {
			ViewParams p;
			p.eye_w = 4096;
			p.eye_h = 3072;
			p.canvas_aspect = 1.6f;
			p.fit = true;
			const ViewMapping m0 = compute_view_mapping(p);
			p.convergence = c;
			p.edge_crop = 0.9f; // a caller's larger value is limited too
			const ViewMapping m = compute_view_mapping(p);
			CHECK_NEAR(m.edge_crop, kEdgeCropMax);
			CHECK_NEAR(m.visible_u, m0.visible_u * (1.0f - kEdgeCropMax));
			// Narrower than the picture's rectangle by (1 - |c|) / (1 - w).
			const float hx = 0.5f / m0.visible_u * (1.0f - std::fabs(c)) / (1.0f - kEdgeCropMax);
			CHECK_NEAR(m.eye[0].clip[0], hx);
			CHECK_NEAR(m.eye[1].clip[0], hx);
			CHECK_NEAR(m.eye[0].clip[1], 0.5f / m0.visible_v);
			for (int ix = 0; ix <= 200; ix++) {
				const float x = ix / 200.0f;
				if (std::fabs(std::fabs(x - 0.5f) - hx) < 1e-3f) {
					continue;
				}
				float s, t;
				const bool l = sample_source(m.eye[0], x, 0.5f, &s, &t), r = sample_source(m.eye[1], x, 0.5f, &s, &t);
				CHECK(l == r); // still nothing seen by one eye only
				CHECK(l == (std::fabs(x - 0.5f) < hx));
			}
		}
		// A value held above the shown |c| (a clip's largest) still fills the rectangle in both eyes.
		ViewParams p = base();
		p.canvas_aspect = 1.6f;
		p.fit = true;
		const ViewMapping m0 = compute_view_mapping(p);
		p.convergence = 0.02f;
		p.edge_crop = 0.08f;
		const ViewMapping m = compute_view_mapping(p);
		CHECK_NEAR(m.eye[0].clip[1], 0.5f / m0.visible_v);
		CHECK_NEAR(m.eye[0].clip[0], 0.5);
		float s, t;
		for (float x : {0.001f, 0.5f, 0.999f}) {
			CHECK(sample_source(m.eye[0], x, 0.5f, &s, &t) && sample_source(m.eye[1], x, 0.5f, &s, &t));
		}
	}

	std::printf("the common window is off unless asked for (edge_crop < 0), and after a quarter turn\n");
	{
		ViewParams p = base();
		p.canvas_aspect = 1.6f;
		p.convergence = 0.05f;
		ViewMapping m = compute_view_mapping(p);
		CHECK_NEAR(m.edge_crop, 0.0);
		CHECK_NEAR(m.eye[0].clip[0], 0.5);
		CHECK_NEAR(m.eye[0].clip[1], 0.5);
		CHECK_NEAR(m.visible_u, 1.6 / (1280.0 / 720.0));
		p.rotation_cw = 90;
		p.canvas_aspect = 720.0f / 1280.0f;
		p.edge_crop = 0.05f;
		m = compute_view_mapping(p);
		CHECK(!m.stereo);
		CHECK_NEAR(m.edge_crop, 0.0);
		CHECK_NEAR(m.visible_u, 1.0);
		CHECK_NEAR(m.eye[0].clip[0], 0.5);
	}

	std::printf("a quarter turn shows one lens in both eyes: no convergence shift\n");
	{
		ViewParams p = base();
		p.rotation_cw = 90;
		p.canvas_aspect = 720.0f / 1280.0f;
		p.convergence = 0.05f;
		ViewMapping m = compute_view_mapping(p);
		CHECK(!m.stereo);
		float sa, ta, sb, tb;
		CHECK(sample_source(m.eye[0], 0.5f, 0.5f, &sa, &ta));
		CHECK(sample_source(m.eye[1], 0.5f, 0.5f, &sb, &tb));
		CHECK_NEAR(sa, sb);
		CHECK_NEAR(ta, tb);
	}

	std::printf("fill + centre crop: 16:9 eyes on a 16:10 canvas\n");
	{
		ViewParams p = base();
		p.canvas_aspect = 1.6f;
		ViewMapping m = compute_view_mapping(p);
		CHECK_NEAR(m.visible_u, 1.6 / (1280.0 / 720.0));
		CHECK_NEAR(m.visible_v, 1.0);
		CHECK(sample_source(m.eye[0], 0.0f, 0.5f, &s, &t));
		CHECK_NEAR(s * 2.0, 0.5 - 0.5 * m.visible_u);
		// A square canvas cuts more of the sides; a very wide one cuts top and bottom.
		p.canvas_aspect = 1.0f;
		m = compute_view_mapping(p);
		CHECK_NEAR(m.visible_u, 720.0 / 1280.0);
		CHECK_NEAR(m.visible_v, 1.0);
		p.canvas_aspect = 3.2f;
		m = compute_view_mapping(p);
		CHECK_NEAR(m.visible_u, 1.0);
		CHECK_NEAR(m.visible_v, (1280.0 / 720.0) / 3.2);
	}

	std::printf("tap aim: the canvas centre is the left eye's centre plus c/2\n");
	{
		ViewParams p = base();
		p.convergence = 0.04f;
		float u, v;
		canvas_to_upright_left(p, 0.5f, 0.5f, &u, &v);
		CHECK_NEAR(u, 0.52);
		CHECK_NEAR(v, 0.5);
	}

	std::printf("a frame's view comes from ITS stream (flip): facing, mirror, turn, size\n");
	{
		// The tablet (portrait-natural) held landscape (ROTATION_90): the rear
		// pair reports 90, the front pair 270.
		StreamIdentity rear{true, 7, Facing::Rear, 90};
		StreamIdentity front{true, 8, Facing::Front, 270};
		ViewParams a = view_for_stream(rear, 1920, 1440, 1, true, 1.6f, 0.03f);
		CHECK(!a.mirror && a.rotation_cw == 0 && a.eye_w == 1920 && a.eye_h == 1440);
		CHECK_NEAR(a.convergence, 0.03);
		ViewParams b = view_for_stream(front, 1280, 720, 1, true, 1.6f, 0.0f);
		CHECK(b.mirror && b.rotation_cw == 0 && b.eye_w == 1280 && b.eye_h == 720);
		// Held the other way up: both turn by half, each by its own rule.
		CHECK(view_for_stream(rear, 1920, 1440, 3, true, 1.6f, 0).rotation_cw == 180);
		CHECK(view_for_stream(front, 1280, 720, 3, true, 1.6f, 0).rotation_cw == 180);
		// The bug this replaces: an old REAR frame drawn with the FRONT camera's
		// geometry is mirrored, and at 4:3 vs 16:9 cropped differently.
		ViewParams wrong = a;
		wrong.mirror = true;
		const ViewMapping good_m = compute_view_mapping(a), bad_m = compute_view_mapping(wrong);
		CHECK(good_m.eye[0].source_half == 0 && bad_m.eye[0].source_half == 1);
		ViewParams wrong_size = a;
		wrong_size.eye_w = 1280;
		wrong_size.eye_h = 720;
		CHECK(std::fabs(compute_view_mapping(wrong_size).visible_u - good_m.visible_u) > 0.05);
	}

	// ---- The viewfinder's fixed common window (kViewfinderEdgeCrop) ----
	// Over the canvas: no point is seen by ONE eye only; returns the share of
	// the canvas both eyes see.
	auto both_share = [](const ViewMapping &m) {
		int both = 0, n = 0;
		for (int iy = 0; iy <= 40; iy++) {
			for (int ix = 0; ix <= 160; ix++) {
				const float x = ix / 160.0f, y = iy / 40.0f;
				float s, t;
				const bool l = sample_source(m.eye[0], x, y, &s, &t);
				const bool r = sample_source(m.eye[1], x, y, &s, &t);
				if (l != r && std::fabs(std::fabs(x - 0.5f) - m.eye[0].clip[0]) > 1e-3f) {
					std::printf("  FAIL one eye only at %.4f,%.4f\n", x, y);
					g_fail++;
					return -1.0f;
				}
				both += l && r;
				n++;
			}
		}
		return (float)both / (float)n;
	};
	const StreamIdentity vf_rear{true, 3, Facing::Rear, 90};
	const StreamIdentity vf_front{true, 4, Facing::Front, 270};

	std::printf("viewfinder: a fixed edge crop of 0.04 (a 4.2 %% enlargement), whatever the convergence\n");
	{
		CHECK_NEAR(kViewfinderEdgeCrop, 0.04);
		CHECK(kViewfinderEdgeCrop <= kEdgeCropMax);
		// 4:3 rear eyes filling the tablet's 16:10 canvas (a vertical crop only).
		ViewParams plain = view_for_stream(vf_rear, 1920, 1440, 1, true, 1.6f, 0.0f);
		CHECK_NEAR(plain.edge_crop, kViewfinderEdgeCrop);
		plain.edge_crop = -1.0f;
		const ViewMapping m0 = compute_view_mapping(plain);
		CHECK_NEAR(m0.visible_u, 1.0);
		for (float c : {-0.05f, -0.04f, 0.0f, 0.01f, 0.03f, 0.04f, 0.10f, 0.30f}) {
			const ViewMapping m = compute_view_mapping(view_for_stream(vf_rear, 1920, 1440, 1, true, 1.6f, c));
			// The same enlargement for every c: the picture never pulses.
			CHECK_NEAR(m.edge_crop, kViewfinderEdgeCrop);
			CHECK_NEAR(m.visible_u, 0.96);
			CHECK_NEAR(m.visible_v, m0.visible_v * 0.96);
		}
		// Typical convergence (|c| <= 0.04): the whole canvas, both eyes, both
		// ways up, selfie mirror included.
		for (float c : {-0.04f, -0.02f, 0.0f, 0.02f, 0.04f}) {
			for (uint32_t rotation : {1u, 3u}) {
				for (const StreamIdentity *id : {&vf_rear, &vf_front}) {
					const ViewParams p = view_for_stream(*id, 1920, 1440, rotation, true, 1.6f, c);
					const ViewMapping m = compute_view_mapping(p);
					CHECK_NEAR(m.eye[0].clip[0], 0.5);
					CHECK_NEAR(m.eye[1].clip[0], 0.5);
					CHECK_NEAR(m.eye[0].clip[1], 0.5);
					CHECK(both_share(m) > 0.999f);
				}
			}
		}
		// Without the crop the same frame has a one-eye strip |c| wide (what this fixes).
		ViewParams off = view_for_stream(vf_rear, 1920, 1440, 1, true, 1.6f, 0.03f);
		off.edge_crop = -1.0f;
		const ViewMapping mo = compute_view_mapping(off);
		int mono = 0;
		for (int ix = 0; ix <= 1000; ix++) {
			float s, t;
			mono += sample_source(mo.eye[0], ix / 1000.0f, 0.5f, &s, &t) !=
			        sample_source(mo.eye[1], ix / 1000.0f, 0.5f, &s, &t);
		}
		CHECK(mono >= 25 && mono <= 35); // 3 % of the width
	}

	std::printf("viewfinder: past 0.04 both eyes narrow for the excess only, the enlargement unchanged\n");
	for (float c : {0.06f, 0.10f, 0.30f, -0.05f}) {
		for (const StreamIdentity *id : {&vf_rear, &vf_front}) {
			const ViewMapping m = compute_view_mapping(view_for_stream(*id, 1920, 1440, 1, true, 1.6f, c));
			CHECK_NEAR(m.visible_u, 0.96);
			const float hx = 0.5f * (1.0f - std::fabs(c)) / 0.96f;
			CHECK_NEAR(m.eye[0].clip[0], hx);
			CHECK_NEAR(m.eye[1].clip[0], hx);
			CHECK_NEAR(m.eye[0].clip[1], 0.5);
			const float share = both_share(m);
			CHECK(std::fabs(share - 2.0f * hx) < 0.01f);
		}
	}

	std::printf("viewfinder: a tap aims at the point shown under it, and the reticle comes back to it\n");
	for (float c : {-0.05f, 0.0f, 0.03f, 0.04f, 0.12f}) {
		for (uint32_t rotation : {1u, 3u}) {
			for (const StreamIdentity *id : {&vf_rear, &vf_front}) {
				const ViewParams p = view_for_stream(*id, 1920, 1440, rotation, true, 1.6f, c);
				const ViewMapping m = compute_view_mapping(p);
				for (float x : {0.05f, 0.3f, 0.5f, 0.92f}) {
					float u, v;
					canvas_to_upright_left(p, x, 0.35f, &u, &v);
					// The tapped point is what U0 shows there (the displayed left eye,
					// or the displayed right eye when mirrored).
					float s, t, es, et;
					if (sample_source(m.eye[p.mirror ? 1 : 0], x, 0.35f, &s, &t)) {
						source_of(p.rotation_cw, 0, u, v, &es, &et);
						CHECK_NEAR(s, es);
						CHECK_NEAR(t, et);
					}
					float cx, cy;
					upright_left_to_canvas(p, u, v, &cx, &cy);
					CHECK_NEAR(cx, x);
					CHECK_NEAR(cy, 0.35);
				}
				// The centre stays the centre; the edges are 4 % further in.
				float u, v;
				canvas_to_upright_left(p, 0.5f, 0.5f, &u, &v);
				CHECK(std::fabs(u - (0.5f + 0.5f * c)) < 1e-5f); // both ways (mirror: 1 - 0.5 + c / 2)
				canvas_to_upright_left(p, 1.0f, 0.5f, &u, &v);
				CHECK(std::fabs(std::fabs(u - 0.5f - 0.5f * c) - 0.48f) < 1e-5f);
			}
		}
	}

	std::printf("viewfinder: an eye wider than the canvas spends its spare width first (not cropped twice)\n");
	{
		// 16:9 front eyes on the 16:10 canvas: the fill crop already hides 10 %
		// of the width, more than 0.04 covers: no enlargement at all.
		const ViewMapping m0 = compute_view_mapping(view_for_stream(vf_front, 1280, 720, 1, true, 1.6f, 0.0f));
		CHECK_NEAR(m0.edge_crop, 0.0);
		CHECK_NEAR(m0.visible_u, 1.6 / (1280.0 / 720.0));
		for (float c : {-0.05f, 0.04f, 0.08f, 0.095f}) {
			const ViewMapping m = compute_view_mapping(view_for_stream(vf_front, 1280, 720, 1, true, 1.6f, c));
			CHECK_NEAR(m.edge_crop, 0.0);
			CHECK_NEAR(m.visible_u, m0.visible_u);
			CHECK_NEAR(m.eye[0].clip[0], 0.5); // the spare width covers |c| up to 0.10
			CHECK(both_share(m) > 0.999f);
		}
		{
			// Past the spare width: narrowed for the excess, still no one-eye strip.
			const ViewMapping m = compute_view_mapping(view_for_stream(vf_front, 1280, 720, 1, true, 1.6f, 0.15f));
			CHECK_NEAR(m.eye[0].clip[0], 0.5 * 0.85 / m0.visible_u);
			CHECK(both_share(m) > 0.0f);
		}
		// Slightly wider than the canvas (2 % spare): the enlargement is what is
		// left, so the shown width is 0.96 of the eye, as for a 4:3 eye.
		const uint32_t ew = 1632, eh = 1000;
		const float vu0 = 1.6f / (1632.0f / 1000.0f);
		const ViewMapping m = compute_view_mapping(view_for_stream(vf_rear, ew, eh, 1, true, 1.6f, 0.04f));
		CHECK_NEAR(m.edge_crop, 1.0 - 0.96 / vu0);
		CHECK(m.edge_crop > 0.015f && m.edge_crop < 0.025f);
		CHECK_NEAR(m.visible_u, 0.96);
		CHECK_NEAR(m.eye[0].clip[0], 0.5);
		CHECK(both_share(m) > 0.999f);
		// Review's fit is unchanged by this: its picture has no spare width.
		ViewParams r;
		r.eye_w = 1920;
		r.eye_h = 1080;
		r.canvas_aspect = 1.6f;
		r.fit = true;
		r.convergence = 0.04f;
		r.edge_crop = edge_crop_for(0.04f);
		CHECK_NEAR(compute_view_mapping(r).edge_crop, 0.04);
	}

	std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
	return g_fail ? 1 : 0;
}
