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

int
main()
{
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

	std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
	return g_fail ? 1 : 0;
}
