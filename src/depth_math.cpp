// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Metric depth helpers, see depth_math.h.
 */

#include "depth_math.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dxrcam {

namespace {

//! f * B in pixel-metres over the eye width: d = D * k_fb.
float
fb_over_w(const RectifiedCalibration &c)
{
	if (!c.valid || c.eye_w == 0 || !(c.fx > 0) || !(c.baseline_mm > 0)) {
		return 0;
	}
	return c.fx * (c.baseline_mm / 1000.0f) / (float)c.eye_w;
}

} // namespace

float
dioptres_from_disparity(float d, const RectifiedCalibration &c)
{
	const float k = fb_over_w(c);
	return (k > 0 && d > 0) ? d / k : 0.0f;
}

float
disparity_from_dioptres(float dioptres, const RectifiedCalibration &c)
{
	return std::max(0.0f, dioptres) * fb_over_w(c);
}

float
metres_from_dioptres(float dioptres)
{
	return dioptres > 0 ? 1.0f / dioptres : INFINITY;
}

float
dioptres_from_metres(float m)
{
	return (m > 0 && std::isfinite(m)) ? 1.0f / m : 0.0f;
}

float
step_back_distance_m(float near_d,
                     float far_d,
                     float c,
                     float front,
                     float behind,
                     float cap,
                     const RectifiedCalibration &k,
                     float max_near_d)
{
	float best = c;
	if (behind > 0 && behind < 1.0f) {
		float reach = far_d + behind;
		if (cap > 0) {
			reach = std::min(reach, cap);
		}
		best = std::max(c, reach);
	}
	float d_ok = best + front;
	if (max_near_d > 0) {
		d_ok = std::min(d_ok, max_near_d);
	}
	if (d_ok >= near_d) {
		d_ok = c + front;
	}
	const float dio = dioptres_from_disparity(d_ok, k);
	return dio > 0 ? 1.0f / dio : 0.0f;
}

FormatCalibration
format_calibration(const RectifiedCalibration &c)
{
	FormatCalibration f;
	if (!c.valid || c.eye_w == 0 || c.eye_h == 0) {
		return f;
	}
	f.focal_frac = c.fx / (float)c.eye_w;
	f.focal_y_frac = c.fy / (float)c.eye_w;
	f.cx_frac = (c.cx_left + 0.5f) / (float)c.eye_w;
	f.cy_frac = (c.cy + 0.5f) / (float)c.eye_h;
	f.baseline_mm = c.baseline_mm;
	return f;
}

SubjectPoints
subject_points(float u, float v, uint32_t rot, float d, uint32_t W, uint32_t H, const Rectification *rect)
{
	SubjectPoints p;
	if (W == 0 || H == 0 || (rot != 0 && rot != 180)) {
		return p;
	}
	// Rectified pixel centres of the subject in each source eye.
	double xl, xr, y;
	if (rot == 0) {
		xl = u * (double)W - 0.5;
		y = v * (double)H - 0.5;
		xr = xl - d * (double)W; // d = x_left - x_right
	} else {
		// Turned half a turn: the upright left eye is the source's right half, turned.
		xr = (1.0 - u) * (double)W - 0.5;
		y = (1.0 - v) * (double)H - 0.5;
		xl = xr + d * (double)W;
	}
	const double xs[2] = {xl, xr};
	for (uint32_t e = 0; e < 2; e++) {
		double x = xs[e], yy = y;
		if (rect != nullptr && rect->valid && !rect_to_raw(*rect, e, xs[e], y, &x, &yy)) {
			return SubjectPoints();
		}
		p.x[e] = (float)x;
		p.y[e] = (float)yy;
	}
	p.valid = true;
	return p;
}

std::string
format_exposure(int64_t ns, uint32_t iso)
{
	std::string e;
	if (ns > 0) {
		char b[32];
		const double s = (double)ns / 1e9;
		if (s >= 0.5) {
			std::snprintf(b, sizeof(b), "%.1f s", s);
		} else {
			// Shutter-speed style: 1/N s, N rounded to two significant figures
			// above 100 (1/120, 1/1000), to the unit below (1/30 for 33.25 ms).
			double n = 1.0 / s;
			if (n >= 100) {
				const double p = std::pow(10.0, std::floor(std::log10(n)) - 1);
				n = std::round(n / p) * p;
			} else {
				n = std::round(n);
			}
			std::snprintf(b, sizeof(b), "1/%.0f s", n);
		}
		e = b;
	}
	if (iso > 0) {
		char b[24];
		std::snprintf(b, sizeof(b), "ISO %u", iso);
		e += (e.empty() ? "" : " \xC2\xB7 ") + std::string(b);
	}
	return e;
}

float
gradient_energy(const uint8_t *p, uint32_t pitch, uint32_t pw, uint32_t ph, int x0, int y0, int w, int h, float *mean_out)
{
	if (mean_out != nullptr) {
		*mean_out = 0;
	}
	if (p == nullptr || pw < 2 || ph < 2) {
		return 0;
	}
	const int xa = std::max(0, x0), ya = std::max(0, y0);
	const int xb = std::min((int)pw - 1, x0 + w), yb = std::min((int)ph - 1, y0 + h);
	if (xb <= xa || yb <= ya) {
		return 0;
	}
	double sum = 0, lum = 0;
	for (int y = ya; y < yb; y++) {
		const uint8_t *r = p + (size_t)y * pitch, *rn = r + pitch;
		for (int x = xa; x < xb; x++) {
			const int gx = (int)r[x + 1] - (int)r[x], gy = (int)rn[x] - (int)r[x];
			sum += (double)(gx * gx + gy * gy);
			lum += r[x];
		}
	}
	const double n = (double)(xb - xa) * (yb - ya);
	if (mean_out != nullptr) {
		*mean_out = (float)(lum / n);
	}
	return (float)(sum / n);
}

float
meter_label_cutoff_m(const RectifiedCalibration &k)
{
	if (!k.valid || k.fx <= 0 || k.baseline_mm <= 0 || k.eye_w == 0) {
		return 0.0f;
	}
	return kLabelMaxRelErr * k.fx * (k.baseline_mm / 1000.0f) / kLabelDisparityErrPx;
}

std::string
meter_distance_label(float d, const RectifiedCalibration &k, bool at_least_this_near)
{
	const float cutoff = meter_label_cutoff_m(k);
	if (cutoff <= 0 || !std::isfinite(d)) {
		return std::string();
	}
	const float dpx = d * (float)k.eye_w;
	if (dpx <= kLabelDisparityErrPx) {
		return "\xE2\x88\x9E"; // U+221E
	}
	const float z = k.fx * (k.baseline_mm / 1000.0f) / dpx;
	char buf[32];
	const char *pre = at_least_this_near ? "< " : "";
	if (z > cutoff) {
		if (cutoff >= 1.0f) {
			std::snprintf(buf, sizeof(buf), "> %d m", (int)std::floor(cutoff));
		} else {
			std::snprintf(buf, sizeof(buf), "> %d cm", 10 * (int)std::floor(cutoff * 10.0f));
		}
		return buf;
	}
	const int cm = (int)std::lround(z * 100.0f);
	if (cm < 100) {
		std::snprintf(buf, sizeof(buf), "%s%d cm", pre, std::max(cm, 1));
	} else if (z <= 3.0f) {
		const float half = std::round(z * 2.0f) / 2.0f;
		if (half == std::floor(half)) {
			std::snprintf(buf, sizeof(buf), "%s%d m", pre, (int)half);
		} else {
			std::snprintf(buf, sizeof(buf), "%s%.1f m", pre, half);
		}
	} else {
		std::snprintf(buf, sizeof(buf), "%s%d m", pre, (int)std::lround(z));
	}
	return buf;
}

std::string
meter_distance_label_m(float z_m, const RectifiedCalibration &k)
{
	if (meter_label_cutoff_m(k) <= 0 || std::isnan(z_m) || z_m <= 0) {
		return std::string();
	}
	// INFINITY -> 0 disparity -> "∞".
	const float d = std::isinf(z_m) ? 0.0f : k.fx * (k.baseline_mm / 1000.0f) / z_m / (float)k.eye_w;
	return meter_distance_label(d, k);
}

std::string
meter_screen_label(float c, bool c_valid, const RectifiedCalibration &k)
{
	return c_valid ? meter_distance_label(c, k) : std::string();
}

} // namespace dxrcam
