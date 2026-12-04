// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Not a test: pictures of the common window (view_math.h), Review's
 *         (edgecrop_*) and the viewfinder's fixed one (viewfinder_*), drawn
 *         on the host through the real mapping (compute_view_mapping +
 *         sample_source, what shaders/preview.frag evaluates) on a synthetic
 *         pair. One PNG per case and variant ("before" = the picture as the
 *         shift leaves it, "after" = the common window):
 *           top:    the displayed left eye | the displayed right eye
 *           bottom: red-cyan overlay of the two | the same with every point
 *                   that ONE eye only has picture at painted magenta
 *         and one line per case with the share of the canvas seen by one eye.
 *
 *           edgecrop_render <output directory>
 */
#include "view_math.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace dxrcam;

namespace {

struct Rgb
{
	float r, g, b;
};

//! The synthetic scene as eye @p k (0 left, 1 right) sees it at content UV
//! (u, v): a far wall, a row of posts in the middle, one near ball, and a
//! frame painted on the picture's own border (so a crop is visible).
//! Disparity d = x_left - x_right (FORMAT.md sign): an object centred at u0 is
//! at u0 + d / 2 in the left eye and u0 - d / 2 in the right one.
Rgb
scene(uint32_t k, float u, float v, float aspect)
{
	const float sgn = k == 0 ? 0.5f : -0.5f;
	// The border of the stored picture: 1.2 % yellow, then a thin dark line.
	const float bx = std::fmin(u, 1.0f - u), by = std::fmin(v, 1.0f - v) / aspect;
	const float b = std::fmin(bx, by);
	if (b < 0.012f) {
		return {0.95f, 0.80f, 0.10f};
	}
	if (b < 0.016f) {
		return {0.05f, 0.05f, 0.05f};
	}
	// Near ball, d = 0.10.
	{
		const float x = u - sgn * 0.10f - 0.30f, y = (v - 0.62f) / aspect;
		if (x * x + y * y < 0.012f) {
			const float l = 0.6f + 0.4f * (0.11f - std::sqrt(x * x + y * y)) / 0.11f;
			return {0.95f * l, 0.35f * l, 0.25f * l};
		}
	}
	// Posts, d = 0.05, every 0.14 of the width.
	{
		const float x = u - sgn * 0.05f;
		const float m = x / 0.14f - std::floor(x / 0.14f);
		if (m < 0.16f && v > 0.30f) {
			const int i = (int)std::floor(x / 0.14f);
			return (i & 1) ? Rgb{0.20f, 0.60f, 0.85f} : Rgb{0.25f, 0.75f, 0.45f};
		}
	}
	// Far wall, d = 0.01: a checker with a gradient.
	{
		const float x = u - sgn * 0.01f;
		const int cx = (int)std::floor(x * 16.0f), cy = (int)std::floor(v * 16.0f / aspect);
		const float base = ((cx + cy) & 1) ? 0.62f : 0.48f;
		return {base * (0.7f + 0.3f * x), base * 0.9f, base * (1.0f - 0.3f * x)};
	}
}

struct Case
{
	const char *name;
	uint32_t eye_w, eye_h;
	float c;        //!< the convergence shown
	float held = -1; //!< >= 0: the edge crop is this (a clip's largest), not edge_crop_for(c)
	//! The viewfinder (fill, view_for_stream(): kViewfinderEdgeCrop) instead of Review (fit).
	bool viewfinder = false;
	bool front = false; //!< viewfinder: the front pair (selfie mirror)
};

uint8_t
u8(float x)
{
	return (uint8_t)std::lround(255.0f * std::fmin(1.0f, std::fmax(0.0f, x)));
}

} // namespace

int
main(int argc, char **argv)
{
	if (argc < 2) {
		std::printf("usage: edgecrop_render <output directory>\n");
		return 2;
	}
	const std::string dir = argv[1];
	const int W = 800, H = 500; // one eye's canvas, 16:10 (the tablet held landscape)
	const Case cases[] = {
	    {"still_4x3_c+0.08", 4096, 3072, 0.08f},
	    {"still_4x3_c-0.04", 4096, 3072, -0.04f},
	    {"still_4x3_c+0.25_limit", 4096, 3072, 0.25f},
	    {"clip_16x9_c+0.08", 1920, 1080, 0.08f},
	    {"clip_16x9_c+0.03_held0.08", 1920, 1080, 0.03f, 0.08f},
	    // The viewfinder: 4:3 rear eyes fill the 16:10 canvas (vertical crop
	    // only); 16:9 front eyes are wider than it (their spare width hides the
	    // strips first, so no enlargement).
	    {"rear_4x3_c+0.03", 1920, 1440, 0.03f, -1, true},
	    {"rear_4x3_c-0.04", 1920, 1440, -0.04f, -1, true},
	    {"rear_4x3_c+0.10_excess", 1920, 1440, 0.10f, -1, true},
	    {"front_16x9_c+0.04_wide", 1280, 720, 0.04f, -1, true, true},
	    {"front_16x9_c+0.14_wide_excess", 1280, 720, 0.14f, -1, true, true},
	};
	for (const Case &cs : cases) {
		for (int after = 0; after < 2; after++) {
			ViewParams p;
			if (cs.viewfinder) {
				// The tablet held landscape (ROTATION_90): rear reports 90, front 270.
				const StreamIdentity id{true, 1, cs.front ? Facing::Front : Facing::Rear, cs.front ? 270 : 90};
				p = view_for_stream(id, cs.eye_w, cs.eye_h, 1, true, (float)W / (float)H, cs.c);
				if (!after) {
					p.edge_crop = -1.0f;
				}
			} else {
				p.eye_w = cs.eye_w;
				p.eye_h = cs.eye_h;
				p.canvas_aspect = (float)W / (float)H;
				p.fit = true;
				p.convergence = cs.c;
				p.edge_crop = after ? (cs.held >= 0 ? cs.held : edge_crop_for(cs.c)) : -1.0f;
			}
			const ViewMapping m = compute_view_mapping(p);
			const float aspect = (float)cs.eye_w / (float)cs.eye_h;
			std::vector<uint8_t> img((size_t)(2 * W) * (size_t)(2 * H) * 3, 0);
			auto put = [&](int x, int y, Rgb c) {
				uint8_t *q = &img[((size_t)y * (size_t)(2 * W) + (size_t)x) * 3];
				q[0] = u8(c.r);
				q[1] = u8(c.g);
				q[2] = u8(c.b);
			};
			long mono = 0, both = 0;
			for (int y = 0; y < H; y++) {
				for (int x = 0; x < W; x++) {
					const float tx = (x + 0.5f) / W, ty = (y + 0.5f) / H;
					Rgb e[2] = {{0, 0, 0}, {0, 0, 0}};
					bool has[2];
					for (uint32_t k = 0; k < 2; k++) {
						float s, t;
						has[k] = sample_source(m.eye[k], tx, ty, &s, &t);
						if (has[k]) {
							// s is in the whole side-by-side frame: back to the eye.
							const uint32_t half = m.eye[k].source_half;
							e[k] = scene(half, 2.0f * s - (float)half, t, aspect);
						}
					}
					mono += has[0] != has[1];
					both += has[0] && has[1];
					put(x, y, e[0]);
					put(W + x, y, e[1]);
					auto lum = [](Rgb c) { return 0.3f * c.r + 0.59f * c.g + 0.11f * c.b; };
					const Rgb ana = {lum(e[0]), lum(e[1]), lum(e[1])};
					put(x, H + y, ana);
					put(W + x, H + y, has[0] != has[1] ? Rgb{1.0f, 0.0f, 1.0f} : ana);
				}
			}
			// Thin separators.
			for (int y = 0; y < 2 * H; y++) {
				put(W, y, {1, 1, 1});
			}
			for (int x = 0; x < 2 * W; x++) {
				put(x, H, {1, 1, 1});
			}
			const std::string path = dir + (cs.viewfinder ? "/viewfinder_" : "/edgecrop_") + cs.name + (after ? "_after.png" : "_before.png");
			if (!stbi_write_png(path.c_str(), 2 * W, 2 * H, 3, img.data(), 2 * W * 3)) {
				std::printf("cannot write %s\n", path.c_str());
				return 1;
			}
			std::printf("%-28s %-6s c %+.3f crop %.3f (x%.3f): one eye only %5.2f %% of the canvas, both %5.2f %%, frame "
			            "half-width %.4f  -> %s\n",
			            cs.name, after ? "after" : "before", cs.c, m.edge_crop, 1.0f / (1.0f - m.edge_crop),
			            100.0 * mono / (double)(W * H), 100.0 * both / (double)(W * H), m.eye[0].clip[0], path.c_str());
		}
	}
	return 0;
}
