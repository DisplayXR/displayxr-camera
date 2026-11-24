// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Synthetic stereo pairs with a known geometry, for the rectification tests.
// The ground truth is built forward (3D point -> each raw lens) with a lens
// model written HERE from the OpenCV / Kannala-Brandt formulas, on the point
// in the camera's own frame (KB4 through atan2(r, z), so it holds past 90
// degrees). It never calls the code under test (dxrcam::lens_distort & co).
#pragma once

#include "stereo_rectify.h"

#include <cmath>
#include <cstring>

namespace synth {

using dxrcam::Lens;
using dxrcam::LensModel;
using dxrcam::RawCalibration;

inline void
rot_from_rvec(const double rv[3], double *m)
{
	const double th = std::sqrt(rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2]);
	const double x = th > 0 ? rv[0] / th : 1, y = th > 0 ? rv[1] / th : 0, z = th > 0 ? rv[2] / th : 0;
	const double c = std::cos(th), s = std::sin(th), C = 1 - c;
	const double r[9] = {c + x * x * C,     x * y * C - z * s, x * z * C + y * s, y * x * C + z * s, c + y * y * C,
	                     y * z * C - x * s, z * x * C - y * s, z * y * C + x * s, c + z * z * C};
	std::memcpy(m, r, sizeof(r));
}

//! A rear-pair-like rig: 1920x1440 per eye, ~66 deg horizontal field, the
//! right lens 25 mm to the right of the left one with a small relative
//! rotation, both lenses with the given model.
inline RawCalibration
make_rig(LensModel model, double strength = 1.0, const double rvec[3] = nullptr, const double centre_mm[3] = nullptr)
{
	RawCalibration c;
	c.valid = true;
	c.width = 1920;
	c.height = 1440;
	Lens l;
	l.model = model;
	l.fx = 1480;
	l.fy = 1482;
	l.cx = 963.5;
	l.cy = 716.0;
	Lens r = l;
	r.fx = 1471;
	r.fy = 1473;
	r.cx = 951.25;
	r.cy = 728.5;
	switch (model) {
	case LensModel::Radtan5: {
		const double kl[5] = {-0.11, 0.045, 0.0009, -0.0006, -0.008};
		const double kr[5] = {-0.10, 0.040, -0.0005, 0.0007, -0.006};
		for (int i = 0; i < 5; i++) {
			l.k[i] = kl[i] * strength;
			r.k[i] = kr[i] * strength;
		}
		break;
	}
	case LensModel::Radtan8: {
		const double kl[8] = {0.21, -0.05, 0.0006, 0.0003, 0.01, 0.43, 0.02, 0.004};
		const double kr[8] = {0.19, -0.04, -0.0004, 0.0005, 0.008, 0.40, 0.015, 0.003};
		for (int i = 0; i < 8; i++) {
			l.k[i] = kl[i] * strength;
			r.k[i] = kr[i] * strength;
		}
		break;
	}
	case LensModel::Kb4: {
		l.fx = r.fx = 980;
		l.fy = r.fy = 981;
		const double kl[4] = {-0.012, 0.004, -0.001, 0.0002};
		const double kr[4] = {-0.010, 0.003, -0.0008, 0.0001};
		for (int i = 0; i < 4; i++) {
			l.k[i] = kl[i] * strength;
			r.k[i] = kr[i] * strength;
		}
		break;
	}
	default: break;
	}
	c.eye[0] = l;
	c.eye[1] = r;
	const double rv0[3] = {0.012, -0.021, 0.006};
	const double c0[3] = {25.0, 0.6, -0.4};
	rot_from_rvec(rvec ? rvec : rv0, c.R);
	const double *C = centre_mm ? centre_mm : c0;
	// x_right = R (x_left - C) = R x_left + T, T = -R C.
	for (int i = 0; i < 3; i++) {
		c.T_mm[i] = -(c.R[i * 3] * C[0] + c.R[i * 3 + 1] * C[1] + c.R[i * 3 + 2] * C[2]);
	}
	return c;
}

//! Project a point given in a camera's own frame (any unit) to its raw pixel.
//! Independent of src/stereo_rectify.cpp.
inline bool
project(const Lens &l, const double p[3], double *u, double *v)
{
	const double X = p[0], Y = p[1], Z = p[2];
	const double *k = l.k;
	double xd, yd;
	if (l.model == LensModel::Kb4) {
		const double rxy = std::hypot(X, Y);
		const double th = std::atan2(rxy, Z);
		const double t2 = th * th;
		const double thd = th * (1 + k[0] * t2 + k[1] * t2 * t2 + k[2] * t2 * t2 * t2 + k[3] * t2 * t2 * t2 * t2);
		xd = rxy > 1e-15 ? X / rxy * thd : 0.0;
		yd = rxy > 1e-15 ? Y / rxy * thd : 0.0;
	} else {
		if (Z <= 0) {
			return false;
		}
		const double a = X / Z, b = Y / Z;
		if (l.model == LensModel::None) {
			xd = a;
			yd = b;
		} else {
			const double r2 = a * a + b * b;
			double rad = 1 + k[0] * r2 + k[1] * r2 * r2 + k[4] * r2 * r2 * r2;
			if (l.model == LensModel::Radtan8) {
				rad = rad / (1 + k[5] * r2 + k[6] * r2 * r2 + k[7] * r2 * r2 * r2);
			}
			xd = a * rad + 2 * k[2] * a * b + k[3] * (r2 + 2 * a * a);
			yd = b * rad + k[2] * (r2 + 2 * b * b) + 2 * k[3] * a * b;
		}
	}
	*u = l.fx * xd + l.cx;
	*v = l.fy * yd + l.cy;
	return true;
}

//! A left-frame point -> the right camera's frame.
inline void
to_right(const RawCalibration &c, const double p[3], double out[3])
{
	for (int i = 0; i < 3; i++) {
		out[i] = c.R[i * 3] * p[0] + c.R[i * 3 + 1] * p[1] + c.R[i * 3 + 2] * p[2] + c.T_mm[i];
	}
}

//! A direction (point at infinity) -> the right camera's frame (rotation only).
inline void
dir_to_right(const RawCalibration &c, const double d[3], double out[3])
{
	for (int i = 0; i < 3; i++) {
		out[i] = c.R[i * 3] * d[0] + c.R[i * 3 + 1] * d[1] + c.R[i * 3 + 2] * d[2];
	}
}

} // namespace synth
