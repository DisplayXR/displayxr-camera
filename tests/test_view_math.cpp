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
	// Portrait-natural tablet, rear pair reported 90, held landscape both ways.
	CHECK(upright_rotation(90, 1, Facing::Rear, true) == 0);
	CHECK(upright_rotation(90, 3, Facing::Rear, true) == 180);
	CHECK(upright_rotation(90, 0, Facing::Rear, true) == 90);
	// Front pair reported 270.
	CHECK(upright_rotation(270, 1, Facing::Front, true) == 0);
	CHECK(upright_rotation(270, 3, Facing::Front, true) == 180);
	// Unknown: the CDD rule on a portrait-natural device.
	CHECK(upright_rotation(-1, 1, Facing::Rear, true) == 0);
	CHECK(upright_rotation(-1, 0, Facing::Rear, false) == 0);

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
		// Portrait-natural tablet held landscape (ROTATION_90): the rear pair
		// reports 90, the front pair 270.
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
