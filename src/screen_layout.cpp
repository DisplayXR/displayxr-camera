// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Screen classes, atlas and tile sizes, see screen_layout.h.
 */

#include "screen_layout.h"

#include <algorithm>

namespace dxrcam {

uint32_t
needed_screen_classes(const std::vector<ListedCamera> &cams, bool natural_portrait, uint32_t fallback)
{
	uint32_t c = 0;
	for (const ListedCamera &cam : cams) {
		const int32_t s =
		    effective_frame_orientation(cam.orientation_deg, cam.eye_w, cam.eye_h, cam.facing, natural_portrait);
		c |= stereo_screen_class(s, natural_portrait) == ScreenClass::Portrait ? kClassPortrait : kClassLandscape;
	}
	return c != 0 ? c : fallback;
}

Extent
atlas_extent(const std::vector<ModeGrid> &modes, uint32_t big, uint32_t small, uint32_t classes)
{
	if (big == 0 || small == 0) {
		big = 2560;
		small = 1600;
	}
	if ((classes & (kClassLandscape | kClassPortrait)) == 0) {
		classes = kClassLandscape;
	}
	Extent e;
	for (const ScreenClass cls : {ScreenClass::Landscape, ScreenClass::Portrait}) {
		if ((classes & (cls == ScreenClass::Portrait ? kClassPortrait : kClassLandscape)) == 0) {
			continue;
		}
		const uint32_t pw = cls == ScreenClass::Portrait ? small : big;
		const uint32_t ph = cls == ScreenClass::Portrait ? big : small;
		e.w = std::max(e.w, pw);
		e.h = std::max(e.h, ph);
		for (const ModeGrid &m : modes) {
			e.w = std::max(e.w, (uint32_t)((float)m.cols * m.sx * (float)pw));
			e.h = std::max(e.h, (uint32_t)((float)m.rows * m.sy * (float)ph));
		}
	}
	return e;
}

Extent
tile_extent(const ModeGrid &m, uint32_t big, uint32_t small, ScreenClass cls, Extent atlas)
{
	const uint32_t cols = std::max(1u, m.cols), rows = std::max(1u, m.rows);
	Extent t;
	if (big == 0 || small == 0) {
		t.w = atlas.w / cols;
		t.h = atlas.h / rows;
		return t;
	}
	const uint32_t pw = cls == ScreenClass::Portrait ? small : big;
	const uint32_t ph = cls == ScreenClass::Portrait ? big : small;
	t.w = std::min((uint32_t)((float)pw * m.sx), atlas.w / cols);
	t.h = std::min((uint32_t)((float)ph * m.sy), atlas.h / rows);
	return t;
}

float
ui_tile_px_per_dp(uint32_t tile_w, uint32_t tile_h, uint32_t surface_w, uint32_t surface_h)
{
	if (surface_w == 0 || surface_h == 0) {
		// No window size yet: the tile stands for the surface.
		surface_w = tile_w;
		surface_h = tile_h;
	}
	if (surface_w == 0) {
		return 1.0f;
	}
	const float long_side = (float)std::max(surface_w, surface_h);
	return long_side / 1280.0f * (float)tile_w / (float)surface_w;
}

bool
runtime_stereo_matches_screen(uint32_t mode_views, uint32_t located, float eye_dx, float eye_dy)
{
	if (mode_views < 2) {
		return false;
	}
	if (located < 2) {
		return true;
	}
	const float ax = eye_dx < 0 ? -eye_dx : eye_dx, ay = eye_dy < 0 ? -eye_dy : eye_dy;
	return ax >= ay;
}

bool
wrong_3d_gate_update(Wrong3dGate &g, bool wrong_now, uint64_t now_ns)
{
	if (wrong_now == g.shown) {
		g.pending = false;
		return g.shown;
	}
	if (!g.pending) {
		g.pending = true;
		g.since_ns = now_ns;
	}
	const uint64_t need = wrong_now ? kWrong3dEnterNs : kWrong3dLeaveNs;
	if (now_ns - g.since_ns >= need) {
		g.shown = wrong_now;
		g.pending = false;
	}
	return g.shown;
}

int
start_screen_class(uint32_t needed_classes)
{
	if (needed_classes == kClassPortrait) {
		return (int)ScreenClass::Portrait;
	}
	if (needed_classes == kClassLandscape) {
		return (int)ScreenClass::Landscape;
	}
	return -1;
}

} // namespace dxrcam
