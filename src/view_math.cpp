// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Viewfinder geometry, see view_math.h.
 */

#include "view_math.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

namespace {

//! An affine form f(x, y) = cx*x + cy*y + c0.
struct Lin
{
	float cx, cy, c0;
};

Lin
lin(float cx, float cy, float c0)
{
	return Lin{cx, cy, c0};
}

Lin
one_minus(const Lin &l)
{
	return Lin{-l.cx, -l.cy, 1.0f - l.c0};
}

uint32_t
norm_deg(int32_t d)
{
	d %= 360;
	if (d < 0) {
		d += 360;
	}
	// Snap to the nearest quarter turn: the field is 0/90/180/270 by contract.
	return (uint32_t)(((d + 45) / 90) % 4) * 90u;
}

} // namespace

int32_t
effective_frame_orientation(int32_t reported_deg, uint32_t eye_w, uint32_t eye_h, Facing facing, bool natural_portrait)
{
	if (reported_deg >= 0) {
		return (int32_t)norm_deg(reported_deg);
	}
	// Unknown: the eye's long axis follows the device's long axis.
	const bool eye_portrait = eye_h > eye_w;
	const bool eye_landscape = eye_w > eye_h;
	const bool matches = natural_portrait ? !eye_landscape : !eye_portrait;
	if (matches) {
		return 0;
	}
	return facing == Facing::Front ? 270 : 90;
}

uint32_t
upright_rotation(int32_t frame_orientation_deg,
                 uint32_t display_rotation,
                 Facing facing,
                 bool natural_portrait,
                 uint32_t eye_w,
                 uint32_t eye_h)
{
	const int32_t s = effective_frame_orientation(frame_orientation_deg, eye_w, eye_h, facing, natural_portrait);
	const int32_t r = (int32_t)(display_rotation & 3u) * 90;
	// Android Camera2: rear (S - R), front (S + R), R = the display rotation.
	return norm_deg(facing == Facing::Front ? s + r : s - r);
}

ScreenClass
screen_class_of(uint32_t display_rotation, bool natural_portrait)
{
	const bool natural = (display_rotation & 1u) == 0; // ROTATION_0 / ROTATION_180
	return (natural == natural_portrait) ? ScreenClass::Portrait : ScreenClass::Landscape;
}

ScreenClass
stereo_screen_class(int32_t frame_orientation_deg, bool natural_portrait)
{
	const uint32_t s = norm_deg(frame_orientation_deg < 0 ? 0 : frame_orientation_deg);
	const bool baseline_along_natural_x = s == 0 || s == 180;
	// Natural x is horizontal at display rotations 0/2 (the natural class).
	return screen_class_of(baseline_along_natural_x ? 0u : 1u, natural_portrait);
}

float
edge_crop_for(float c)
{
	const float a = std::fabs(c);
	return a < kEdgeCropMax ? a : kEdgeCropMax;
}

ViewMapping
compute_view_mapping(const ViewParams &p)
{
	ViewMapping m = {};
	const bool quarter = p.rotation_cw == 90 || p.rotation_cw == 270;
	m.stereo = !quarter;
	m.upright_w = (float)(quarter ? p.eye_h : p.eye_w);
	m.upright_h = (float)(quarter ? p.eye_w : p.eye_h);
	const float content_aspect = (m.upright_h > 0.0f) ? m.upright_w / m.upright_h : 1.0f;
	// The picture is laid out in p.area of the canvas (the whole of it by default).
	const bool has_area = p.area.w > 0.0f && p.area.h > 0.0f;
	const float ax = has_area ? p.area.x : 0.0f, ay = has_area ? p.area.y : 0.0f;
	const float aw = has_area ? p.area.w : 1.0f, ah = has_area ? p.area.h : 1.0f;
	const float canvas = p.canvas_aspect > 0.0f ? p.canvas_aspect * aw / ah : content_aspect;
	// Fill + centre crop: the picture covers the canvas, the excess is cut evenly.
	// Fit (Review): the picture inside the canvas, the rest of the canvas black.
	if ((content_aspect > canvas) != p.fit) {
		m.visible_u = canvas / content_aspect;
		m.visible_v = 1.0f;
	} else {
		m.visible_u = 1.0f;
		m.visible_v = content_aspect / canvas;
	}
	// The common window (view_math.h): enlarge about the centre by 1 / (1 - w)
	// inside the rectangle the picture has on the canvas, and never draw
	// outside that rectangle (the enlarged picture would otherwise spill into
	// the letterbox, in one eye). Past what w covers the rectangle is
	// narrowed to where both eyes have picture: |X| (1 - w) visible_u <= (1 - |c|) / 2.
	float clip_x = 0.5f, clip_y = 0.5f;
	if (m.stereo && p.edge_crop >= 0.0f) {
		// Cover |c| = k: the shown width visible_u (1 - w) must be 1 - k. A fill
		// crop that already hides width (visible_u < 1: an eye wider than the
		// canvas) covers that much of the shift itself, so the enlargement is
		// only what is left (none when the spare width covers k). Review's fit
		// (visible_u >= 1) gets w = k.
		const float k = std::min(p.edge_crop, kEdgeCropMax);
		const float w = std::max(0.0f, 1.0f - (1.0f - k) / std::min(1.0f, m.visible_u));
		const float both = std::max(0.0f, 1.0f - std::fabs(p.convergence));
		clip_x = std::min(0.5f, 0.5f * std::min(1.0f, both / (1.0f - w)) / m.visible_u);
		clip_y = std::min(0.5f, 0.5f / m.visible_v);
		m.visible_u *= 1.0f - w;
		m.visible_v *= 1.0f - w;
		m.edge_crop = w;
	}

	for (uint32_t e = 0; e < 2; e++) {
		// 1. Tile -> displayed content (fill + crop), then the convergence shift:
		//    the displayed LEFT view moves by -c/2, i.e. it shows content from
		//    u + c/2; the right view the opposite.
		// Both eyes show one lens after a quarter turn: no stereo, no shift.
		const float conv = m.stereo ? p.convergence : 0.0f;
		const float shift = (e == 0 ? 0.5f : -0.5f) * conv;
		//    (the tile's x, y first taken into the picture's area.)
		Lin u = lin(m.visible_u / aw, 0.0f, 0.5f - 0.5f * m.visible_u + shift - m.visible_u * ax / aw);
		const Lin v = lin(0.0f, m.visible_v / ah, 0.5f - 0.5f * m.visible_v - m.visible_v * ay / ah);

		// 2. Displayed eye -> upright eye. A mirror flips the picture AND swaps
		//    the eyes (each lens is now seen by the other eye).
		uint32_t upright_eye = e;
		if (p.mirror) {
			u = one_minus(u);
			upright_eye = 1u - e;
		}

		// 3. Upright eye -> source half (the turn applied to the whole frame).
		Lin s, t;
		uint32_t half = upright_eye;
		switch (p.rotation_cw) {
		case 180:
			half = 1u - upright_eye;
			s = one_minus(u);
			t = one_minus(v);
			break;
		case 90: // source (s, t) -> upright (1 - t, s)
			half = 0;
			s = v;
			t = one_minus(u);
			break;
		case 270: // source (s, t) -> upright (t, 1 - s)
			half = 0;
			s = one_minus(v);
			t = u;
			break;
		default:
			s = u;
			t = v;
			break;
		}
		EyeSampling &out = m.eye[e];
		out.a[0] = s.cx;
		out.a[1] = s.cy;
		out.a[2] = s.c0;
		out.a[3] = t.cx;
		out.a[4] = t.cy;
		out.a[5] = t.c0;
		out.source_half = half;
		// clip_x / clip_y are fractions of the area: into tile units, about its centre.
		out.clip[0] = clip_x * aw;
		out.clip[1] = clip_y * ah;
		out.clip_c[0] = ax + 0.5f * aw;
		out.clip_c[1] = ay + 0.5f * ah;
	}
	return m;
}

void
canvas_to_upright_left(const ViewParams &p, float cx, float cy, float *u, float *v)
{
	const ViewMapping m = compute_view_mapping(p);
	const float c = m.stereo ? p.convergence : 0.0f;
	if (p.area.w > 0.0f && p.area.h > 0.0f) {
		cx = (cx - p.area.x) / p.area.w;
		cy = (cy - p.area.y) / p.area.h;
	}
	const float cu = 0.5f + (cx - 0.5f) * m.visible_u; // displayed content position
	// The upright LEFT eye U0 as it is shown at this canvas point. Unmirrored it
	// is the displayed left eye, which shows content from cu + c/2. Mirrored,
	// U0 is the displayed RIGHT eye (flipped), which shows U0 at 1 - (cu - c/2).
	*u = p.mirror ? 1.0f - cu + 0.5f * c : cu + 0.5f * c;
	*v = 0.5f + (cy - 0.5f) * m.visible_v;
}

void
upright_left_to_canvas(const ViewParams &p, float u, float v, float *cx, float *cy)
{
	const ViewMapping m = compute_view_mapping(p);
	const float c = m.stereo ? p.convergence : 0.0f;
	const float cu = p.mirror ? 1.0f - u + 0.5f * c : u - 0.5f * c;
	*cx = 0.5f + (cu - 0.5f) / m.visible_u;
	*cy = 0.5f + (v - 0.5f) / m.visible_v;
	if (p.area.w > 0.0f && p.area.h > 0.0f) {
		*cx = p.area.x + *cx * p.area.w;
		*cy = p.area.y + *cy * p.area.h;
	}
}

ViewParams
view_for_stream(const StreamIdentity &id,
                uint32_t eye_w,
                uint32_t eye_h,
                uint32_t display_rotation,
                bool natural_portrait,
                float canvas_aspect,
                float convergence)
{
	ViewParams p;
	p.eye_w = eye_w;
	p.eye_h = eye_h;
	p.rotation_cw = upright_rotation(id.orientation_deg, display_rotation, id.facing, natural_portrait, eye_w, eye_h);
	p.canvas_aspect = canvas_aspect;
	p.mirror = id.facing == Facing::Front;
	p.convergence = convergence;
	p.edge_crop = kViewfinderEdgeCrop; // fixed: never follows c (the picture would pulse)
	return p;
}

bool
sample_source(const EyeSampling &e, float x, float y, float *s, float *t)
{
	const float hs = e.a[0] * x + e.a[1] * y + e.a[2];
	const float ht = e.a[3] * x + e.a[4] * y + e.a[5];
	if (std::fabs(x - e.clip_c[0]) > e.clip[0] || std::fabs(y - e.clip_c[1]) > e.clip[1]) {
		return false;
	}
	if (hs < 0.0f || hs > 1.0f || ht < 0.0f || ht > 1.0f) {
		return false;
	}
	*s = 0.5f * ((float)e.source_half + hs);
	*t = ht;
	return true;
}

} // namespace dxrcam
