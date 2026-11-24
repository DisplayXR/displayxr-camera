// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Stereo rectification, see stereo_rectify.h.
 */

#include "stereo_rectify.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dxrcam {

namespace {

constexpr double kPi = 3.14159265358979323846;

void
mat_mul(const double *a, const double *b, double *out)
{
	double r[9];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
		}
	}
	std::memcpy(out, r, sizeof(r));
}

void
mat_transpose(const double *a, double *out)
{
	double r[9];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			r[i * 3 + j] = a[j * 3 + i];
		}
	}
	std::memcpy(out, r, sizeof(r));
}

void
mat_vec(const double *a, const double *v, double *out)
{
	double r[3];
	for (int i = 0; i < 3; i++) {
		r[i] = a[i * 3] * v[0] + a[i * 3 + 1] * v[1] + a[i * 3 + 2] * v[2];
	}
	std::memcpy(out, r, sizeof(r));
}

//! a^T v
void
mat_t_vec(const double *a, const double *v, double *out)
{
	double r[3];
	for (int i = 0; i < 3; i++) {
		r[i] = a[i] * v[0] + a[3 + i] * v[1] + a[6 + i] * v[2];
	}
	std::memcpy(out, r, sizeof(r));
}

//! Rotation vector (axis * angle) -> matrix.
void
rodrigues(const double rv[3], double *m)
{
	const double th = std::sqrt(rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2]);
	if (th < 1e-15) {
		const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
		std::memcpy(m, id, sizeof(id));
		return;
	}
	const double x = rv[0] / th, y = rv[1] / th, z = rv[2] / th;
	const double c = std::cos(th), s = std::sin(th), C = 1 - c;
	const double r[9] = {c + x * x * C,     x * y * C - z * s, x * z * C + y * s, //
	                     y * x * C + z * s, c + y * y * C,     y * z * C - x * s, //
	                     z * x * C - y * s, z * y * C + x * s, c + z * z * C};
	std::memcpy(m, r, sizeof(r));
}

//! Matrix -> rotation vector, from the unit quaternion (robust at any angle).
void
rodrigues_inv(const double *m, double rv[3])
{
	// Shepperd's method for the quaternion, then axis * angle.
	double q[4]; // w x y z
	const double tr = m[0] + m[4] + m[8];
	if (tr > 0) {
		const double s = std::sqrt(tr + 1.0) * 2;
		q[0] = 0.25 * s;
		q[1] = (m[7] - m[5]) / s;
		q[2] = (m[2] - m[6]) / s;
		q[3] = (m[3] - m[1]) / s;
	} else if (m[0] > m[4] && m[0] > m[8]) {
		const double s = std::sqrt(1.0 + m[0] - m[4] - m[8]) * 2;
		q[0] = (m[7] - m[5]) / s;
		q[1] = 0.25 * s;
		q[2] = (m[1] + m[3]) / s;
		q[3] = (m[2] + m[6]) / s;
	} else if (m[4] > m[8]) {
		const double s = std::sqrt(1.0 + m[4] - m[0] - m[8]) * 2;
		q[0] = (m[2] - m[6]) / s;
		q[1] = (m[1] + m[3]) / s;
		q[2] = 0.25 * s;
		q[3] = (m[5] + m[7]) / s;
	} else {
		const double s = std::sqrt(1.0 + m[8] - m[0] - m[4]) * 2;
		q[0] = (m[3] - m[1]) / s;
		q[1] = (m[2] + m[6]) / s;
		q[2] = (m[5] + m[7]) / s;
		q[3] = 0.25 * s;
	}
	if (q[0] < 0) {
		for (double &v : q) {
			v = -v;
		}
	}
	const double sn = std::sqrt(q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	if (sn < 1e-15) {
		rv[0] = rv[1] = rv[2] = 0;
		return;
	}
	const double ang = 2.0 * std::atan2(sn, q[0]);
	for (int i = 0; i < 3; i++) {
		rv[i] = q[i + 1] / sn * ang;
	}
}

//! r_d(r) for the radial part along one ray: false when the model folds back
//! (the polynomial is past its maximum: outside where it describes the lens).
bool
radial_monotonic(const Lens &l, double r)
{
	if (l.model == LensModel::None || r < 1e-9) {
		return true;
	}
	auto rd = [&](double rr) {
		if (l.model == LensModel::Kb4) {
			const double th = std::atan(rr), t2 = th * th;
			return th * (1 + l.k[0] * t2 + l.k[1] * t2 * t2 + l.k[2] * t2 * t2 * t2 + l.k[3] * t2 * t2 * t2 * t2);
		}
		const double r2 = rr * rr, r4 = r2 * r2, r6 = r4 * r2;
		const double num = 1 + l.k[0] * r2 + l.k[1] * r4 + l.k[4] * r6;
		const double den =
		    l.model == LensModel::Radtan8 ? 1 + l.k[5] * r2 + l.k[6] * r4 + l.k[7] * r6 : 1.0;
		return den > 0 ? rr * num / den : -1.0;
	};
	const double a = rd(r), b = rd(r * 1.001);
	return a > 0 && b > a;
}

struct EyeLimit
{
	double theta_max = 0; //!< largest angle from the optical axis of the raw image's border (x 1.02)
};

struct Search
{
	const Rectification *r;
	EyeLimit lim[2];
	double aspect; //!< (H - 1) / (W - 1)
	uint32_t n;
};

//! Does the normalised rectified point (x, y) of eye e land inside its raw image?
bool
inside(const Search &s, uint32_t e, double x, double y)
{
	const Rectification &r = *s.r;
	const double p[3] = {x, y * r.vgain[e] + r.vshift[e], 1.0}; // the vertical correction, if any
	double q[3];
	mat_t_vec(r.rot[e], p, q);
	if (q[2] <= 1e-9) {
		return false;
	}
	// Angles, not normalised radii: they stay meaningful past 90 degrees (fisheye).
	const double theta = std::atan2(std::sqrt(q[0] * q[0] + q[1] * q[1]), q[2]);
	const double xn = q[0] / q[2], yn = q[1] / q[2];
	const double rn = std::sqrt(xn * xn + yn * yn);
	if (theta > s.lim[e].theta_max || !radial_monotonic(r.raw[e], rn)) {
		return false;
	}
	double xd, yd;
	lens_distort(r.raw[e], xn, yn, &xd, &yd);
	const double u = r.raw[e].fx * xd + r.raw[e].cx, v = r.raw[e].fy * yd + r.raw[e].cy;
	return u >= 0 && v >= 0 && u <= r.width - 1.0 && v <= r.height - 1.0;
}

//! The rectangle centred at (cx, cy) with half width hw (normalised), aspect s.aspect.
bool
rect_ok(const Search &s, double cx, double cy, double hw)
{
	const double hh = hw * s.aspect;
	for (uint32_t e = 0; e < 2; e++) {
		for (uint32_t i = 0; i <= s.n; i++) {
			const double t = -1.0 + 2.0 * i / s.n;
			if (!inside(s, e, cx + t * hw, cy - hh) || !inside(s, e, cx + t * hw, cy + hh) ||
			    !inside(s, e, cx - hw, cy + t * hh) || !inside(s, e, cx + hw, cy + t * hh)) {
				return false;
			}
		}
	}
	return true;
}

//! The largest half width at centre (cx, cy); 0 when even a tiny one fails.
double
max_half_width(const Search &s, double cx, double cy)
{
	if (!rect_ok(s, cx, cy, 1e-4)) {
		return 0;
	}
	double lo = 1e-4, hi = 0.25;
	while (rect_ok(s, cx, cy, hi)) {
		lo = hi;
		hi *= 2;
		if (hi > 64) {
			return lo;
		}
	}
	for (int i = 0; i < 40; i++) {
		const double mid = 0.5 * (lo + hi);
		(rect_ok(s, cx, cy, mid) ? lo : hi) = mid;
	}
	return lo;
}

void
place(Rectification *r)
{
	r->f = (r->width - 1.0) / (2.0 * r->half_w);
	r->cx = (r->width - 1.0) * 0.5 - r->centre_x * r->f;
	r->cy = (r->height - 1.0) * 0.5 - r->centre_y * r->f;
}

//! A ray in the lens' frame -> raw pixel (KB4 valid past 90 degrees).
bool
ray_to_pixel(const Lens &l, const double ray[3], double *u, double *v)
{
	double xd, yd;
	if (l.model == LensModel::Kb4) {
		const double rxy = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1]);
		const double th = std::atan2(rxy, ray[2]), t2 = th * th, t4 = t2 * t2;
		const double thd = th * (1 + l.k[0] * t2 + l.k[1] * t4 + l.k[2] * t4 * t2 + l.k[3] * t4 * t4);
		xd = rxy > 1e-15 ? ray[0] / rxy * thd : 0.0;
		yd = rxy > 1e-15 ? ray[1] / rxy * thd : 0.0;
	} else {
		if (ray[2] <= 1e-12) {
			return false;
		}
		lens_distort(l, ray[0] / ray[2], ray[1] / ray[2], &xd, &yd);
	}
	*u = l.fx * xd + l.cx;
	*v = l.fy * yd + l.cy;
	return true;
}

//! lens_undistort_ray, and whether that ray really lands back on (u, v): past
//! the fold of a polynomial model a border pixel is the image of no ray.
bool
undistort_ray_checked(const Lens &l, double u, double v, double ray[3])
{
	lens_undistort_ray(l, u, v, ray);
	double u2, v2;
	if (!ray_to_pixel(l, ray, &u2, &v2) || !(std::fabs(u2 - u) + std::fabs(v2 - v) < 0.01)) {
		return false;
	}
	// On the rising branch of the model only (a folded model also round-trips
	// on its falling branch).
	const double rxy = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1]);
	if (l.model == LensModel::Kb4) {
		const double th = std::atan2(rxy, ray[2]), t2 = th * th, t4 = t2 * t2;
		return 1 + 3 * l.k[0] * t2 + 5 * l.k[1] * t4 + 7 * l.k[2] * t4 * t2 + 9 * l.k[3] * t4 * t4 > 0;
	}
	return ray[2] > 0 && radial_monotonic(l, rxy / ray[2]);
}

} // namespace

void
lens_distort(const Lens &l, double x, double y, double *xd, double *yd)
{
	switch (l.model) {
	case LensModel::Radtan5:
	case LensModel::Radtan8: {
		const double *k = l.k;
		const double r2 = x * x + y * y, r4 = r2 * r2, r6 = r4 * r2;
		double radial = 1 + k[0] * r2 + k[1] * r4 + k[4] * r6;
		if (l.model == LensModel::Radtan8) {
			radial /= 1 + k[5] * r2 + k[6] * r4 + k[7] * r6;
		}
		*xd = x * radial + 2 * k[2] * x * y + k[3] * (r2 + 2 * x * x);
		*yd = y * radial + k[2] * (r2 + 2 * y * y) + 2 * k[3] * x * y;
		return;
	}
	case LensModel::Kb4: {
		const double r = std::sqrt(x * x + y * y);
		if (r < 1e-12) {
			*xd = x;
			*yd = y;
			return;
		}
		const double th = std::atan(r), t2 = th * th, t4 = t2 * t2;
		const double thd = th * (1 + l.k[0] * t2 + l.k[1] * t4 + l.k[2] * t4 * t2 + l.k[3] * t4 * t4);
		*xd = x * thd / r;
		*yd = y * thd / r;
		return;
	}
	default: *xd = x; *yd = y; return;
	}
}

void
lens_undistort_pixel(const Lens &l, double u, double v, double *x, double *y)
{
	const double x0 = (u - l.cx) / l.fx, y0 = (v - l.cy) / l.fy;
	switch (l.model) {
	case LensModel::Radtan5:
	case LensModel::Radtan8: {
		// Fixed-point iteration (OpenCV's), then Newton steps on the full model so
		// strong lenses converge too.
		double xx = x0, yy = y0;
		const double *k = l.k;
		for (int it = 0; it < 30; it++) {
			const double r2 = xx * xx + yy * yy;
			double num = 1 + ((k[4] * r2 + k[1]) * r2 + k[0]) * r2;
			double den = l.model == LensModel::Radtan8 ? 1 + ((k[7] * r2 + k[6]) * r2 + k[5]) * r2 : 1.0;
			if (!(num > 0) || !(den > 0)) {
				break;
			}
			const double dx = 2 * k[2] * xx * yy + k[3] * (r2 + 2 * xx * xx);
			const double dy = k[2] * (r2 + 2 * yy * yy) + 2 * k[3] * xx * yy;
			xx = (x0 - dx) * den / num;
			yy = (y0 - dy) * den / num;
		}
		for (int it = 0; it < 20; it++) {
			double fx, fy;
			lens_distort(l, xx, yy, &fx, &fy);
			const double ex = fx - x0, ey = fy - y0;
			if (std::fabs(ex) + std::fabs(ey) < 1e-15) {
				break;
			}
			const double h = 1e-7;
			double ax, ay, bx, by;
			lens_distort(l, xx + h, yy, &ax, &ay);
			lens_distort(l, xx, yy + h, &bx, &by);
			const double j00 = (ax - fx) / h, j10 = (ay - fy) / h, j01 = (bx - fx) / h, j11 = (by - fy) / h;
			const double det = j00 * j11 - j01 * j10;
			if (std::fabs(det) < 1e-12) {
				break;
			}
			xx -= (j11 * ex - j01 * ey) / det;
			yy -= (-j10 * ex + j00 * ey) / det;
		}
		*x = xx;
		*y = yy;
		return;
	}
	case LensModel::Kb4: {
		const double thd = std::sqrt(x0 * x0 + y0 * y0);
		if (thd < 1e-12) {
			*x = x0;
			*y = y0;
			return;
		}
		double th = thd;
		for (int it = 0; it < 50; it++) {
			const double t2 = th * th, t4 = t2 * t2, t6 = t4 * t2, t8 = t4 * t4;
			const double f = th * (1 + l.k[0] * t2 + l.k[1] * t4 + l.k[2] * t6 + l.k[3] * t8) - thd;
			const double df = 1 + 3 * l.k[0] * t2 + 5 * l.k[1] * t4 + 7 * l.k[2] * t6 + 9 * l.k[3] * t8;
			const double step = f / df;
			th -= step;
			if (std::fabs(step) < 1e-15) {
				break;
			}
		}
		const double s = std::tan(th) / thd;
		*x = x0 * s;
		*y = y0 * s;
		return;
	}
	default: *x = x0; *y = y0; return;
	}
}

void
lens_undistort_ray(const Lens &l, double u, double v, double ray[3])
{
	if (l.model == LensModel::Kb4) {
		const double x0 = (u - l.cx) / l.fx, y0 = (v - l.cy) / l.fy;
		const double thd = std::sqrt(x0 * x0 + y0 * y0);
		if (thd < 1e-12) {
			ray[0] = ray[1] = 0;
			ray[2] = 1;
			return;
		}
		double th = thd;
		for (int it = 0; it < 50; it++) {
			const double t2 = th * th, t4 = t2 * t2, t6 = t4 * t2, t8 = t4 * t4;
			const double f = th * (1 + l.k[0] * t2 + l.k[1] * t4 + l.k[2] * t6 + l.k[3] * t8) - thd;
			const double df = 1 + 3 * l.k[0] * t2 + 5 * l.k[1] * t4 + 7 * l.k[2] * t6 + 9 * l.k[3] * t8;
			const double step = f / df;
			th -= step;
			if (std::fabs(step) < 1e-15) {
				break;
			}
		}
		const double s = std::sin(th) / thd;
		ray[0] = x0 * s;
		ray[1] = y0 * s;
		ray[2] = std::cos(th);
		return;
	}
	double x, y;
	lens_undistort_pixel(l, u, v, &x, &y);
	const double n = std::sqrt(x * x + y * y + 1);
	ray[0] = x / n;
	ray[1] = y / n;
	ray[2] = 1 / n;
}

double
lens_hfov_deg(const Lens &l, uint32_t width)
{
	double a[3], b[3];
	if (!undistort_ray_checked(l, 0, l.cy, a) || !undistort_ray_checked(l, width - 1.0, l.cy, b)) {
		return 0.0; // the row's ends are past the model's fold: no ray, no field
	}
	return (std::atan2(b[0], b[2]) - std::atan2(a[0], a[2])) * 180.0 / kPi;
}

Lens
lens_rescaled(const Lens &l, uint32_t from_w, uint32_t from_h, uint32_t to_w, uint32_t to_h)
{
	if (from_w == 0 || from_h == 0 || (from_w == to_w && from_h == to_h)) {
		return l;
	}
	const double s = (double)to_w / (double)from_w;
	Lens o = l;
	o.fx = l.fx * s;
	o.fy = l.fy * s;
	o.cx = (l.cx + 0.5) * s - 0.5;
	o.cy = (l.cy + 0.5 - from_h * 0.5) * s + to_h * 0.5 - 0.5;
	return o;
}

void
extrinsics_from_right_pose(const float q[4], const float p_m[3], double R[9], double T_mm[3])
{
	// Q = the right camera's orientation in the left frame (x_left = Q x_right + p).
	double x = q[0], y = q[1], z = q[2], w = q[3];
	const double n = std::sqrt(x * x + y * y + z * z + w * w);
	if (n > 0) {
		x /= n, y /= n, z /= n, w /= n;
	} else {
		w = 1;
	}
	const double Q[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w), //
	                     2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w), //
	                     2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
	mat_transpose(Q, R); // x_right = Q^T (x_left - p) = R x_left + T, T = -R p
	const double p[3] = {p_m[0] * 1000.0, p_m[1] * 1000.0, p_m[2] * 1000.0};
	double Rp[3];
	mat_vec(R, p, Rp);
	for (int i = 0; i < 3; i++) {
		T_mm[i] = -Rp[i];
	}
}

bool
rect_to_raw(const Rectification &r, uint32_t eye, double u, double v, double *x, double *y)
{
	// Output row -> the uncorrected rectified row it samples (§5.9 split).
	const double p[3] = {(u - r.cx) / r.f, ((v - r.cy) / r.f) * r.vgain[eye] + r.vshift[eye], 1.0};
	double q[3];
	mat_t_vec(r.rot[eye], p, q);
	if (q[2] <= 1e-12) {
		return false;
	}
	double xd, yd;
	lens_distort(r.raw[eye], q[0] / q[2], q[1] / q[2], &xd, &yd);
	*x = r.raw[eye].fx * xd + r.raw[eye].cx;
	*y = r.raw[eye].fy * yd + r.raw[eye].cy;
	return true;
}

bool
raw_to_rect(const Rectification &r, uint32_t eye, double x, double y, double *u, double *v)
{
	double xn, yn;
	lens_undistort_pixel(r.raw[eye], x, y, &xn, &yn);
	const double p[3] = {xn, yn, 1.0};
	double q[3];
	mat_vec(r.rot[eye], p, q);
	if (q[2] <= 1e-12) {
		return false;
	}
	*u = r.f * q[0] / q[2] + r.cx;
	*v = r.f * ((q[1] / q[2] - r.vshift[eye]) / r.vgain[eye]) + r.cy;
	return true;
}

double
rotation_angle_between(const double a[9], const double b[9])
{
	double bt[9], d[9], rv[3];
	mat_transpose(b, bt);
	mat_mul(a, bt, d);
	rodrigues_inv(d, rv);
	return std::sqrt(rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2]);
}

void
rotation_from_quat(const float q[4], double R[9])
{
	double x = q[0], y = q[1], z = q[2], w = q[3];
	const double n = std::sqrt(x * x + y * y + z * z + w * w);
	if (n > 0) {
		x /= n, y /= n, z /= n, w /= n;
	} else {
		w = 1;
	}
	const double M[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w), //
	                     2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w), //
	                     2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
	std::memcpy(R, M, sizeof(M));
}

double
max_map_difference_px(const Rectification &a, const Rectification &b)
{
	if (a.width != b.width || a.height != b.height) {
		return 1e9;
	}
	double worst = 0;
	for (int j = 0; j <= 4; j++) {
		for (int i = 0; i <= 4; i++) {
			const double u = (a.width - 1.0) * i / 4, v = (a.height - 1.0) * j / 4;
			for (uint32_t e = 0; e < 2; e++) {
				double xa, ya, xb, yb;
				if (rect_to_raw(a, e, u, v, &xa, &ya) != rect_to_raw(b, e, u, v, &xb, &yb)) {
					return 1e9;
				}
				worst = std::max(worst, std::max(std::fabs(xa - xb), std::fabs(ya - yb)));
			}
		}
	}
	return worst;
}

bool
rectification_with_correction(const Rectification &base, double A, double B, Rectification *out, bool check)
{
	Rectification r = base;
	r.corrected = true;
	r.v_offset = A;
	r.v_slope = B;
	for (int e = 0; e < 2; e++) {
		const double s = e == 0 ? -1.0 : 1.0;
		r.vgain[e] = 1.0 + s * B / 2.0;
		r.vshift[e] = s * A / 2.0;
	}
	if (check && !rectification_border_valid(r)) {
		return false;
	}
	*out = r;
	return true;
}

bool
rectification_border_valid(const Rectification &r)
{
	const double wm = r.width - 1.0, hm = r.height - 1.0;
	for (uint32_t e = 0; e < 2; e++) {
		for (uint32_t i = 0; i < 2 * (r.width + r.height); i++) {
			double u, v;
			if (i < r.width) {
				u = i, v = 0;
			} else if (i < 2 * r.width) {
				u = i - r.width, v = hm;
			} else if (i < 2 * r.width + r.height) {
				u = 0, v = i - 2 * r.width;
			} else {
				u = wm, v = i - 2 * r.width - r.height;
			}
			double x, y;
			if (!rect_to_raw(r, e, u, v, &x, &y) || !(x >= 0 && y >= 0 && x <= wm && y <= hm)) {
				return false;
			}
		}
	}
	return true;
}

bool
compute_rectification(const RawCalibration &in,
                      uint32_t W,
                      uint32_t H,
                      const RectifyOptions &opt,
                      Rectification *out,
                      std::string *why)
{
	auto fail = [&](const char *w) {
		if (why != nullptr) {
			*why = w;
		}
		out->valid = false;
		return false;
	};
	*out = Rectification();
	if (!in.valid || W < 8 || H < 8) {
		return fail("no calibration or a tiny frame");
	}
	Rectification &r = *out;
	r.width = W;
	r.height = H;
	r.generation = in.generation;
	for (int e = 0; e < 2; e++) {
		r.raw[e] = lens_rescaled(in.eye[e], in.width, in.height, W, H);
		if (!(r.raw[e].fx > 0) || !(r.raw[e].fy > 0) || (uint32_t)r.raw[e].model > 3) {
			return fail("non-positive focal length or an unknown lens model");
		}
	}
	const double *T = in.T_mm;
	const double nt = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
	if (!(nt > 0)) {
		return fail("zero baseline");
	}
	r.baseline_mm = nt;

	// 1. Half of the relative rotation to each eye (Bouguet).
	double om[3], rr[9], rrt[9], t[3];
	rodrigues_inv(in.R, om);
	for (double &v : om) {
		v *= -0.5;
	}
	rodrigues(om, rr);
	mat_vec(rr, T, t);
	if (std::fabs(t[0]) < std::fabs(t[1])) {
		return fail("a vertical pair (baseline along y)");
	}
	if (t[0] > 0) {
		// x_right = R x_left + T with the right lens at -x: the halves are swapped.
		// The extension says the left half is the camera's own left lens (§4), so
		// this is a broken calibration, not a pair to flip silently.
		return fail("a reversed pair (the right lens is to the left of the left lens)");
	}
	// 2. Then the rotation that puts the baseline on the x axis.
	const double ux = t[0] > 0 ? 1.0 : -1.0;
	double ww[3] = {0, t[2] * ux, -t[1] * ux}; // t x (ux, 0, 0)
	const double nw = std::sqrt(ww[1] * ww[1] + ww[2] * ww[2]);
	if (nw > 0) {
		const double k = std::acos(std::min(1.0, std::fabs(t[0]) / nt)) / nw;
		ww[1] *= k;
		ww[2] *= k;
	}
	double wr[9];
	rodrigues(ww, wr);
	mat_transpose(rr, rrt);
	mat_mul(wr, rrt, r.rot[0]);
	mat_mul(wr, rr, r.rot[1]);
	if (in.vc.valid) {
		// The service's online vertical refinement (§5.9): its correction is
		// defined against ITS rotations, so the app takes those (and measures
		// how far they are from its own: they are the same Bouguet R1 / R2).
		double dev = 0;
		for (int e = 0; e < 2; e++) {
			double rt[9], d[9];
			mat_transpose(r.rot[e], rt);
			mat_mul(in.vc.rot[e], rt, d);
			double rv[3];
			rodrigues_inv(d, rv);
			dev = std::max(dev, std::sqrt(rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2]));
			std::memcpy(r.rot[e], in.vc.rot[e], sizeof(r.rot[e]));
		}
		if (!(dev < 0.05)) {
			return fail("the refinement's rotations disagree with the RAW calibration (> 3 deg)");
		}
		r.rot_deviation_rad = dev;
		r.corrected = true;
		r.v_offset = in.vc.A;
		r.v_slope = in.vc.B;
		for (int e = 0; e < 2; e++) {
			const double sgn = e == 0 ? -1.0 : 1.0;
			r.vgain[e] = 1.0 + sgn * in.vc.B / 2.0;
			r.vshift[e] = sgn * in.vc.A / 2.0;
		}
	}
	mat_vec(r.rot[1], T, r.t_rect);

	// 3. Where each raw image is valid: the undistorted radius of its border.
	Search s;
	s.r = &r;
	s.aspect = (H - 1.0) / (W - 1.0);
	s.n = std::max(8u, opt.search_samples);
	for (uint32_t e = 0; e < 2; e++) {
		double rm = 0;
		const uint32_t n = 64;
		for (uint32_t i = 0; i <= n; i++) {
			const double a = (W - 1.0) * i / n, b = (H - 1.0) * i / n;
			const double pts[4][2] = {{a, 0}, {a, H - 1.0}, {0, b}, {W - 1.0, b}};
			for (const auto &pt : pts) {
				double ray[3];
				if (!undistort_ray_checked(r.raw[e], pt[0], pt[1], ray)) {
					// Past the model's fold no ray reaches this border pixel: the
					// fold, not the border, bounds the angles (radial_monotonic
					// and the in-image test in inside() do it).
					rm = kPi;
					continue;
				}
				rm = std::max(rm, std::atan2(std::sqrt(ray[0] * ray[0] + ray[1] * ray[1]), ray[2]));
			}
		}
		s.lim[e].theta_max = rm * 1.02;
	}

	// 4. The widest rectangle of the output's aspect inside both eyes' valid
	//    regions: first centred on the principal point, then a compass search on
	//    the centre, kept only when it buys a measurably wider field.
	double best_hw = max_half_width(s, 0, 0), bcx = 0, bcy = 0;
	if (!(best_hw > 0)) {
		return fail("the rectified principal point is outside the valid region");
	}
	const double centred_hw = best_hw;
	double step = 0.05 * best_hw;
	while (step > 1e-4 * best_hw) {
		bool moved = false;
		const double dirs[4][2] = {{step, 0}, {-step, 0}, {0, step}, {0, -step}};
		for (const auto &d : dirs) {
			// Keep the principal point within opt.max_pp_offset of the image centre
			// (offset in pixels = centre * f, f = (W - 1) / (2 hw)).
			const double f_est = (W - 1.0) / (2.0 * best_hw);
			if (std::fabs(bcx + d[0]) * f_est > opt.max_pp_offset * W ||
			    std::fabs(bcy + d[1]) * f_est > opt.max_pp_offset * H) {
				continue;
			}
			const double hw = max_half_width(s, bcx + d[0], bcy + d[1]);
			if (hw > best_hw * (1 + 1e-6)) {
				best_hw = hw;
				bcx += d[0];
				bcy += d[1];
				moved = true;
				break;
			}
		}
		if (!moved) {
			step *= 0.5;
		}
	}
	if (best_hw < centred_hw * (1.0 + opt.off_centre_gain)) {
		best_hw = centred_hw;
		bcx = bcy = 0;
	}
	r.centre_x = bcx;
	r.centre_y = bcy;
	r.half_w = best_hw;
	r.half_h = best_hw * s.aspect;
	place(&r);

	// 5. The per-pixel check of the real map (the sampled search can miss a
	//    corner by a fraction of a pixel): zoom in a little until it holds.
	for (int it = 0; it < 400 && !rectification_border_valid(r); it++) {
		r.half_w /= 1.0005;
		r.half_h = r.half_w * s.aspect;
		place(&r);
	}
	if (!rectification_border_valid(r)) {
		return fail("no rectangle without black borders");
	}

	// Fields: the rectified pinhole's, and the raw lens' (from rays, so a
	// fisheye past 90 degrees off axis stays positive).
	r.rect_hfov_deg = (std::atan(r.centre_x + r.half_w) - std::atan(r.centre_x - r.half_w)) * 180.0 / kPi;
	r.raw_hfov_deg = lens_hfov_deg(r.raw[0], W);

	// Acceptance limits (RectifyOptions): a rectified PINHOLE cannot carry a
	// very wide lens. Past opt.max_hfov_deg its edges are magnified 1/cos^2
	// (4x at 120 deg) and the focal length shrinks until the centre of the
	// picture has lost most of the lens' resolution. The runtime's own
	// rectifier (u_stereo_rectify_compute) refuses such inputs too: its
	// principal point leaves the valid region, or the no-black-border zoom
	// does not converge. Refusing here sends the camera to the runtime's
	// rectified stream or, without one, makes it unusable (never shown raw).
	double raw_f = std::min(std::min(r.raw[0].fx, r.raw[0].fy), std::min(r.raw[1].fx, r.raw[1].fy));
	if (r.rect_hfov_deg > opt.max_hfov_deg) {
		return fail("the rectified field exceeds the pinhole limit (a lens too wide to rectify to a pinhole)");
	}
	if (r.f < opt.min_focal_ratio * raw_f) {
		return fail("the rectified focal length shrinks below the limit (a lens too wide to rectify to a pinhole)");
	}
	r.valid = true;
	return true;
}

void
rectify_uniforms(const Rectification &r, RectifyUniforms *u)
{
	std::memset(u, 0, sizeof(*u));
	u->rect[0] = (float)r.f;
	u->rect[1] = (float)r.cx;
	u->rect[2] = (float)r.cy;
	u->rect[3] = (float)r.width;
	u->size[0] = (float)r.height;
	u->size[1] = r.width > 0 ? 1.0f / (2.0f * (float)r.width) : 0.0f;
	u->size[2] = r.height > 0 ? 1.0f / (float)r.height : 0.0f;
	for (int e = 0; e < 2; e++) {
		RectifyUniforms::Eye &o = u->eye[e];
		const Lens &l = r.raw[e];
		o.k[0] = (float)l.fx;
		o.k[1] = (float)l.fy;
		o.k[2] = (float)l.cx;
		o.k[3] = (float)l.cy;
		o.model[0] = (float)(uint32_t)l.model;
		o.model[1] = (float)r.vgain[e];  // the vertical correction (1 = none)
		o.model[2] = (float)r.vshift[e]; // (0 = none)
		for (int i = 0; i < 4; i++) {
			o.d0[i] = (float)l.k[i];
			o.d1[i] = (float)l.k[4 + i];
		}
		// raw_from_rect = rot^T: row i of it is column i of rot.
		for (int i = 0; i < 3; i++) {
			float *row = i == 0 ? o.rt0 : (i == 1 ? o.rt1 : o.rt2);
			for (int j = 0; j < 3; j++) {
				row[j] = (float)r.rot[e][j * 3 + i];
			}
		}
	}
}

namespace glsl {
// The GLSL subset shaders/rectify_map.glsl uses, in C++ (float arithmetic).
struct vec3
{
	float x, y, z;
	vec3(float a, float b, float c) : x(a), y(b), z(c) {}
};
struct vec4
{
	float x, y, z, w;
	vec4(const float *v) : x(v[0]), y(v[1]), z(v[2]), w(v[3]) {}
};
inline float
sqrt(float v)
{
	return std::sqrt(v);
}
inline float
atan(float v)
{
	return std::atan(v);
}
#include "rectify_map.glsl"
} // namespace glsl

bool
shader_reference_map(const RectifyUniforms &u, uint32_t eye, float ru, float rv, float *rx, float *ry)
{
	// The very source the shaders compile (shaders/rectify_map.glsl).
	const RectifyUniforms::Eye &e = u.eye[eye];
	const glsl::vec3 o = glsl::dxr_rect_to_raw(glsl::vec4(u.rect), glsl::vec4(e.k), glsl::vec4(e.model),
	                                           glsl::vec4(e.d0), glsl::vec4(e.d1), glsl::vec4(e.rt0),
	                                           glsl::vec4(e.rt1), glsl::vec4(e.rt2), ru, rv);
	*rx = o.x;
	*ry = o.y;
	return o.z > 0.5f;
}

bool
build_luma_remap(const Rectification &r, uint32_t out_eye_w, LumaRemap *out)
{
	*out = LumaRemap();
	if (!r.valid || out_eye_w < 2 || r.width < 2 || 2 * r.width > 32767 || r.height > 32767) {
		return false;
	}
	const uint32_t w = std::min(out_eye_w, r.width);
	const uint32_t h = std::max(2u, (uint32_t)((uint64_t)r.height * w / r.width));
	out->eye_w = w;
	out->eye_h = h;
	out->raw_w = r.width;
	out->raw_h = r.height;
	out->generation = r.generation;
	out->taps.resize((size_t)2 * w * h);
	const double sx = (double)r.width / w, sy = (double)r.height / h;
	for (uint32_t j = 0; j < h; j++) {
		for (uint32_t e = 0; e < 2; e++) {
			for (uint32_t i = 0; i < w; i++) {
				LumaRemap::Tap &t = out->taps[(size_t)j * 2 * w + e * w + i];
				double x, y;
				// The full-resolution rectified pixel centre this sample stands for.
				const double u = (i + 0.5) * sx - 0.5, v = (j + 0.5) * sy - 0.5;
				if (!rect_to_raw(r, e, u, v, &x, &y) || !(x >= 0 && y >= 0 && x <= r.width - 1.0 && y <= r.height - 1.0)) {
					t.x = -1;
					t.y = 0;
					t.fx = t.fy = 0;
					continue;
				}
				int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
				int fx = (int)std::lround((x - x0) * 256.0), fy = (int)std::lround((y - y0) * 256.0);
				if (fx == 256) {
					x0++, fx = 0;
				}
				if (fy == 256) {
					y0++, fy = 0;
				}
				x0 = std::min(x0, (int)r.width - 2);
				y0 = std::min(y0, (int)r.height - 2);
				t.x = (int16_t)(x0 + (int)(e * r.width));
				t.y = (int16_t)y0;
				t.fx = (uint8_t)fx;
				t.fy = (uint8_t)fy;
			}
		}
	}
	return true;
}

void
apply_luma_remap(const LumaRemap &m, const uint8_t *raw, uint32_t pitch, uint8_t *out)
{
	const size_t n = m.taps.size();
	for (size_t k = 0; k < n; k++) {
		const LumaRemap::Tap &t = m.taps[k];
		if (t.x < 0) {
			out[k] = 0;
			continue;
		}
		const uint8_t *p = raw + (size_t)t.y * pitch + t.x;
		const uint32_t a = p[0] * (256 - t.fx) + p[1] * t.fx;
		const uint32_t b = p[pitch] * (256 - t.fx) + p[pitch + 1] * t.fx;
		out[k] = (uint8_t)((a * (256 - t.fy) + b * t.fy + 32768) >> 16);
	}
}

std::string
describe(const Rectification &r)
{
	char b[480];
	std::snprintf(b, sizeof(b),
	              "%ux%u per eye: f %.2f px, principal point (%.2f, %.2f) [centre (%.2f, %.2f)], baseline %.3f mm, "
	              "field %.2f of %.2f deg (raw left), centre offset (%.4f, %.4f), t_rect (%.3f %.3f %.3f) mm%s",
	              r.width, r.height, r.f, r.cx, r.cy, (r.width - 1) * 0.5, (r.height - 1) * 0.5, r.baseline_mm,
	              r.rect_hfov_deg, r.raw_hfov_deg, r.centre_x, r.centre_y, r.t_rect[0], r.t_rect[1], r.t_rect[2],
	              r.corrected ? "" : ", no vertical refinement");
	std::string out = b;
	if (r.corrected) {
		std::snprintf(b, sizeof(b),
		              ", vertical refinement A %+.6f (%+.2f px) B %+.6f, service rotations (%.1e rad from the app's)",
		              r.v_offset, r.v_offset * r.f, r.v_slope, r.rot_deviation_rad);
		out += b;
	}
	return out;
}

} // namespace dxrcam
