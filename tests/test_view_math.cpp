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

	std::printf("convergence under the mirror keeps the on-screen disparity sign\n");
	{
		ViewParams p = base();
		p.mirror = true;
		p.convergence = 0.1f;
		ViewMapping m = compute_view_mapping(p);
		// Displayed left eye (the right lens, flipped) shows content from u + c/2 of the flipped picture.
		CHECK(sample_source(m.eye[0], 0.45f, 0.5f, &s, &t));
		CHECK_NEAR(s, 0.5 + 0.5 * (1.0 - 0.5));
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

	std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
	return g_fail ? 1 : 0;
}
