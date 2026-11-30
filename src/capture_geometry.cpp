// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Capture geometry, see capture_geometry.h.
 */

#include "capture_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dxrcam {

namespace {

// S = diag(-1, -1, 1): the half turn about the optical axis.
void
s_m_s(const double m[9], double out[9])
{
	// (S M S)_ij = s_i s_j M_ij
	static const double s[3] = {-1, -1, 1};
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			out[i * 3 + j] = s[i] * s[j] * m[i * 3 + j];
		}
	}
}

Lens
lens_turned(const Lens &l, uint32_t w, uint32_t h)
{
	Lens o = l;
	o.cx = (double)w - 1.0 - l.cx;
	o.cy = (double)h - 1.0 - l.cy;
	if (l.model == LensModel::Radtan5 || l.model == LensModel::Radtan8) {
		// Radial terms are even in (x, y); the tangential ones must change sign
		// for distort(-x, -y) = -distort(x, y).
		o.k[2] = -l.k[2];
		o.k[3] = -l.k[3];
	}
	return o;
}

uint32_t
align_down(uint32_t v, uint32_t a)
{
	return a > 1 ? v / a * a : v;
}

} // namespace

bool
still_rectification(const Rectification &view,
                    const RawCalibration &still_raw,
                    uint32_t w,
                    uint32_t h,
                    Rectification *out,
                    std::string *how)
{
	char b[200];
	if (!still_raw.valid || w == 0 || h == 0) {
		*how = "no RAW calibration for the still";
		return false;
	}
	if (view.valid && view.width > 0 && view.height > 0) {
		// The viewfinder's map at the still's size: same rotations, same
		// refinement, the pinhole scaled about the centre, the still's lenses.
		Rectification r = view;
		const double s = (double)w / (double)view.width;
		r.width = w;
		r.height = h;
		r.f = view.f * s;
		r.cx = (view.cx + 0.5) * s - 0.5;
		r.cy = (view.cy + 0.5 - view.height * 0.5) * s + h * 0.5 - 0.5;
		for (int e = 0; e < 2; e++) {
			r.raw[e] = lens_rescaled(still_raw.eye[e], still_raw.width, still_raw.height, w, h);
		}
		r.half_h = view.half_w * (double)h / (double)w; // informational
		if (rectification_border_valid(r)) {
			*out = r;
			std::snprintf(b, sizeof(b), "the viewfinder's rectification carried to %ux%u (f %.1f, refinement %s)", w, h,
			              r.f, r.corrected ? "applied" : "none");
			*how = b;
			return true;
		}
	}
	// The still's own field, with the viewfinder's rotations and refinement.
	RawCalibration rc = still_raw;
	rc.vc = VerticalCorrection();
	if (view.valid && view.corrected) {
		rc.vc.valid = true;
		rc.vc.A = view.v_offset;
		rc.vc.B = view.v_slope;
		std::memcpy(rc.vc.rot, view.rot, sizeof(rc.vc.rot));
	}
	std::string why;
	if (!compute_rectification(rc, w, h, RectifyOptions(), out, &why)) {
		*how = "the still's calibration does not rectify: " + why;
		return false;
	}
	std::snprintf(b, sizeof(b), "recomputed for %ux%u (the viewfinder's field leaves a border there; f %.1f)", w, h,
	              out->f);
	*how = b;
	return true;
}

Rectification
identity_rectification(const RectifiedCalibration &rc, uint32_t w, uint32_t h, bool *pinhole_known)
{
	Rectification r;
	r.valid = true;
	r.width = w;
	r.height = h;
	const double s = rc.eye_w > 0 ? (double)w / (double)rc.eye_w : 1.0;
	const bool have = rc.valid && rc.fx > 0 && rc.eye_w > 0 && rc.eye_h > 0;
	if (pinhole_known != nullptr) {
		*pinhole_known = have;
	}
	r.f = have ? rc.fx * s : (double)w; // any focal length maps a pinhole onto itself
	r.cx = have ? (rc.cx_left + 0.5) * s - 0.5 : (w - 1) * 0.5;
	r.cy = have ? (rc.cy + 0.5 - rc.eye_h * 0.5) * s + h * 0.5 - 0.5 : (h - 1) * 0.5;
	for (int e = 0; e < 2; e++) {
		r.raw[e].fx = r.f;
		r.raw[e].fy = r.f;
		r.raw[e].cx = r.cx;
		r.raw[e].cy = r.cy;
		r.raw[e].model = LensModel::None;
		const double I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
		std::memcpy(r.rot[e], I, sizeof(I));
	}
	r.baseline_mm = rc.baseline_mm;
	return r;
}

Rectification
rectification_turned_180(const Rectification &r)
{
	Rectification o = r;
	for (int e = 0; e < 2; e++) {
		const int src = 1 - e;
		o.raw[e] = lens_turned(r.raw[src], r.width, r.height);
		s_m_s(r.rot[src], o.rot[e]);
		o.vgain[e] = r.vgain[src];
		o.vshift[e] = -r.vshift[src];
	}
	o.cx = (double)r.width - 1.0 - r.cx;
	o.cy = (double)r.height - 1.0 - r.cy;
	o.centre_x = -r.centre_x;
	o.centre_y = -r.centre_y;
	o.v_offset = r.v_offset;
	o.v_slope = -r.v_slope;
	// t_rect = R2' T' in the turned frame: the baseline keeps its length and sign
	// (the new right eye is to the right of the new left one again).
	return o;
}

RawCalibration
raw_calibration_turned_180(const RawCalibration &c)
{
	RawCalibration o = c;
	for (int e = 0; e < 2; e++) {
		o.eye[e] = lens_turned(c.eye[1 - e], c.width, c.height);
	}
	// Old: x_r = R x_l + T. New left = S x_r, new right = S x_l:
	// x_r' = S R^T S x_l' - S R^T T.
	double rt[9];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			rt[i * 3 + j] = c.R[j * 3 + i];
		}
	}
	s_m_s(rt, o.R);
	double rtT[3] = {0, 0, 0};
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			rtT[i] += rt[i * 3 + j] * c.T_mm[j];
		}
	}
	o.T_mm[0] = rtT[0];   // -S: (-1,-1,1) * -1
	o.T_mm[1] = rtT[1];
	o.T_mm[2] = -rtT[2];
	if (c.vc.valid) {
		o.vc.B = -c.vc.B;
		s_m_s(c.vc.rot[1], o.vc.rot[0]);
		s_m_s(c.vc.rot[0], o.vc.rot[1]);
	}
	return o;
}

StoredWindow
aspect_window(uint32_t w, uint32_t h, double aspect, uint32_t align)
{
	StoredWindow s = full_window(w, h);
	if (w == 0 || h == 0 || !(aspect > 0) || !std::isfinite(aspect)) {
		return s;
	}
	const uint32_t a = std::max(1u, align);
	auto nearest = [a](double v) { return (uint32_t)std::llround(v / a) * a; };
	if ((double)w > aspect * (double)h) {
		// Wider than the shape: the sides go.
		const uint32_t ow = nearest(aspect * (double)h);
		if (ow >= a && ow + a <= w) {
			s.out_w = ow;
			s.crop_x = ((double)w - ow) * 0.5;
		}
	} else {
		// Taller: the top and the bottom go.
		const uint32_t oh = nearest((double)w / aspect);
		if (oh >= a && oh + a <= h) {
			s.out_h = oh;
			s.crop_y = ((double)h - oh) * 0.5;
		}
	}
	return s;
}

SbsLayout
choose_sbs_layout(uint32_t full_w, uint32_t full_h, const VideoLimits &lim, double crop_aspect)
{
	SbsLayout l;
	if (full_w == 0 || full_h == 0) {
		return l;
	}
	// The shape first (what the viewfinder showed), then the encoder's limits.
	const StoredWindow shape = aspect_window(full_w, full_h, crop_aspect, 2);
	const uint32_t eye_w = shape.out_w, eye_h = shape.out_h;
	const uint32_t a = std::max(1u, lim.align);
	double s = 1.0;
	s = std::min(s, (double)lim.max_w / (2.0 * eye_w));
	s = std::min(s, (double)lim.max_h / (double)eye_h);
	s = std::min(s, std::sqrt((double)lim.max_pixels / (2.0 * eye_w * (double)eye_h)));
	// One scale for both axes; the alignment's remainder is cropped, never stretched.
	const uint32_t ew = align_down((uint32_t)std::floor(eye_w * s + 1e-9), a);
	const uint32_t eh = align_down((uint32_t)std::floor(eye_h * s + 1e-9), a);
	if (ew == 0 || eh == 0) {
		return l;
	}
	l.valid = true;
	l.eye_w = ew;
	l.eye_h = eh;
	l.width = 2 * ew;
	l.height = eh;
	l.scaled = s < 1.0;
	l.window.out_w = ew;
	l.window.out_h = eh;
	l.window.scale = s;
	l.window.crop_x = shape.crop_x + ((double)eye_w - ew / s) * 0.5;
	l.window.crop_y = shape.crop_y + ((double)eye_h - eh / s) * 0.5;
	l.cropped = l.window.crop_x > 1e-6 || l.window.crop_y > 1e-6;
	return l;
}

EyeMap
stored_eye_map(uint32_t stored_eye, const StoredWindow &w, bool turn180)
{
	EyeMap m;
	m.src_eye = turn180 ? 1 - (stored_eye & 1) : (stored_eye & 1);
	const double k = w.scale > 0 ? 1.0 / w.scale : 1.0;
	// Stored pixel u -> rectified ru = crop + (u + 0.5) / scale - 0.5; a half turn
	// first maps u to (out_w - 1 - u) of the other eye.
	double ax = k, bx = w.crop_x + 0.5 * k - 0.5, ay = k, by = w.crop_y + 0.5 * k - 0.5;
	if (turn180) {
		ax = -k;
		bx = w.crop_x + ((double)w.out_w - 0.5) * k - 0.5;
		ay = -k;
		by = w.crop_y + ((double)w.out_h - 0.5) * k - 0.5;
	}
	m.ax = (float)ax;
	m.bx = (float)bx;
	m.ay = (float)ay;
	m.by = (float)by;
	return m;
}

Pinhole
stored_pinhole(const Rectification &r, const StoredWindow &w, bool turn180)
{
	Pinhole p;
	if (!r.valid || r.width == 0 || r.height == 0 || w.out_w == 0 || w.out_h == 0 || !(w.scale > 0)) {
		return p;
	}
	const double s = w.scale;
	p.valid = true;
	p.w = w.out_w;
	p.h = w.out_h;
	p.fx = r.f * s;
	p.fy = r.f * s;
	p.cx = (r.cx - w.crop_x + 0.5) * s - 0.5;
	p.cy = (r.cy - w.crop_y + 0.5) * s - 0.5;
	if (turn180) {
		p.cx = w.out_w - 1.0 - p.cx;
		p.cy = w.out_h - 1.0 - p.cy;
	}
	return p;
}

StoredGeometry
stored_geometry(const Rectification *app_rect,
                const RectifiedCalibration &runtime_cal,
                uint32_t rect_w,
                uint32_t rect_h,
                const StoredWindow &win,
                bool turn180)
{
	StoredGeometry g;
	if (app_rect != nullptr && app_rect->valid) {
		g.app_rectified = true;
		g.stored = stored_pinhole(*app_rect, win, turn180);
		g.source = stored_pinhole(*app_rect, full_window(app_rect->width, app_rect->height), false);
		g.baseline_mm = app_rect->baseline_mm > 0 ? app_rect->baseline_mm : 0;
		return g;
	}
	bool known = false;
	const Rectification id = identity_rectification(runtime_cal, rect_w, rect_h, &known);
	if (known) {
		g.stored = stored_pinhole(id, win, turn180);
		g.source = stored_pinhole(id, full_window(rect_w, rect_h), false);
		g.baseline_mm = runtime_cal.baseline_mm > 0 ? runtime_cal.baseline_mm : 0;
	}
	return g;
}

double
window_disparity_scale(const StoredWindow &w, uint32_t rect_w)
{
	if (w.out_w == 0 || rect_w == 0 || !(w.scale > 0)) {
		return 0;
	}
	return w.scale * (double)rect_w / (double)w.out_w;
}

double
disparity_scale(const Pinhole &from, const Pinhole &to)
{
	if (!from.valid || !to.valid || from.w == 0 || to.w == 0 || !(from.fx > 0) || !(to.fx > 0)) {
		return 0;
	}
	return (to.fx / to.w) / (from.fx / from.w);
}

} // namespace dxrcam
