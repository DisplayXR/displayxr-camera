// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Synthetic rectified pairs for the depth meter: a textured background
 *         a few metres away plus a NEAR patch (a hand close to the lens) at a
 *         known disparity, a given share of the picture and a given texture.
 *         Disparity is the file sign (x_left - x_right) in eye widths.
 */
#pragma once

#include "convergence.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nearsynth {

enum class Tex
{
	Strong, //!< blocky random texture, luma 30..230 (a printed page, a patterned sleeve)
	Low,    //!< skin-like: smooth shading, a few luma of fine detail, plus the patch outline
	Flat,   //!< one luma: only the patch's outline can be matched
	Fingers, //!< Low skin in five vertical strips with the background between them (a spread hand)
};

inline uint32_t
hash3(int a, int b, uint32_t seed)
{
	uint32_t h = (uint32_t)a * 73856093u ^ (uint32_t)b * 19349663u ^ seed;
	h ^= h >> 13;
	h *= 0x5bd1e995u;
	h ^= h >> 15;
	return h;
}

//! Background: blocky random texture, tiles of @p tile_w px (one tile spans a
//! few grid cells), luma 130 +- 90 * @p contrast.
inline uint8_t
bg_at(int x, int y, int tile_w, float contrast = 1.0f)
{
	const int tx = (x >= 0 ? x : x - tile_w + 1) / tile_w;
	const int v = (int)(hash3(tx, y / 60, 0x1234u) % 181) - 90;
	return (uint8_t)std::lround(130.0 + v * (double)contrast);
}

//! Whether the patch covers patch-relative column @p xr of a patch @p pw wide.
inline bool
patch_covers(Tex t, int xr, int pw)
{
	if (t != Tex::Fingers) {
		return true;
	}
	const int band = (int)((int64_t)xr * 9 / std::max(1, pw));
	return (band % 2) == 0; // bands 0, 2, 4, 6, 8: five fingers, four gaps
}

inline uint8_t
patch_at(Tex t, int x, int y, int tile_w)
{
	switch (t) {
	case Tex::Strong: {
		const int tx = (x >= 0 ? x : x - tile_w + 1) / tile_w;
		return (uint8_t)(30 + hash3(tx, y / 60, 0xbeefu) % 200);
	}
	case Tex::Fingers:
	case Tex::Low: {
		// Skin: a slow shading ramp (a curved surface lit from one side) and
		// +-4 luma of fine detail, i.e. a std dev of a few luma after the grid's
		// area averaging: below or near the estimator's texture floor.
		const double shade = 150.0 + 18.0 * std::sin((double)x * 0.012) + 6.0 * std::sin((double)y * 0.004);
		const int n = (int)(hash3(x / 3, y / 5, 0x5eedu) % 9) - 4;
		return (uint8_t)std::lround(shade + n);
	}
	case Tex::Flat: return 150;
	}
	return 150;
}

struct Scene
{
	uint32_t eye_w = 720, eye_h = 1280; //!< the phone's upright front eye
	float bg_d = 0.005f;                //!< ~3 m on the phone (f/W 0.96, B 15.2 mm)
	float near_d = 0.0f;                //!< the patch's disparity; <= 0: no patch
	float coverage = 0.3f;              //!< share of the eye's area the patch covers (centred)
	float aspect = 0.8f;                //!< patch width / height in pixels
	Tex tex = Tex::Strong;
	float bg_contrast = 1.0f;           //!< 1: luma 40..220; lower = a duller, defocused room
};

/*!
 * Both upright eyes as Y8 planes (separate, pitch = eye_w). The left eye sees
 * a point at x, the right eye at x - d * W. The patch is a centred rectangle.
 */
inline void
render(const Scene &s, std::vector<uint8_t> &left, std::vector<uint8_t> &right)
{
	const int W = (int)s.eye_w, H = (int)s.eye_h;
	left.assign((size_t)W * H, 0);
	right.assign((size_t)W * H, 0);
	const int tile = std::max(4, W / 96); // ~2.7 grid cells per tile at any eye width
	const int bg_px = (int)std::lround(s.bg_d * W);
	const int d_px = (int)std::lround(s.near_d * W);
	const double area = std::max(0.0f, std::min(1.0f, s.coverage)) * (double)W * H;
	int pw = (int)std::lround(std::sqrt(area * s.aspect)), ph = (int)std::lround(std::sqrt(area / s.aspect));
	if (pw > W) {
		pw = W;
		ph = (int)std::lround(area / W);
	}
	if (ph > H) {
		ph = H;
		pw = std::min(W, (int)std::lround(area / H));
	}
	const int px0 = W / 2 - pw / 2, px1 = px0 + pw, py0 = H / 2 - ph / 2, py1 = py0 + ph;
	const bool has_patch = s.near_d > 0 && pw > 0 && ph > 0;
	for (int y = 0; y < H; y++) {
		uint8_t *l = &left[(size_t)y * W];
		uint8_t *r = &right[(size_t)y * W];
		const bool rows = has_patch && y >= py0 && y < py1;
		for (int x = 0; x < W; x++) {
			// Left eye: the patch occupies [px0, px1) in left-eye coordinates.
			const bool in_l = rows && x >= px0 && x < px1 && patch_covers(s.tex, x - px0, pw);
			l[x] = in_l ? patch_at(s.tex, x - px0, y, tile) : bg_at(x, y, tile, s.bg_contrast);
			// Right eye: everything d further LEFT; the background by bg_px.
			const int rx0 = px0 - d_px, rx1 = px1 - d_px;
			const bool in_r = rows && x >= rx0 && x < rx1 && patch_covers(s.tex, x - rx0, pw);
			r[x] = in_r ? patch_at(s.tex, x - rx0, y, tile) : bg_at(x + bg_px, y, tile, s.bg_contrast);
		}
	}
}

//! The two upright grids the app's probe gets.
inline void
grids(const Scene &s, std::vector<float> &gl, std::vector<float> &gr)
{
	std::vector<uint8_t> l, r;
	render(s, l, r);
	gl.assign(U_STEREO_AUTO_CELLS, 0.0f);
	gr.assign(U_STEREO_AUTO_CELLS, 0.0f);
	dxrcam::grid_from_y8(l.data(), s.eye_w, s.eye_w, s.eye_h, false, gl.data());
	dxrcam::grid_from_y8(r.data(), s.eye_w, s.eye_w, s.eye_h, false, gr.data());
}

} // namespace nearsynth
