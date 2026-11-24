// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// HOST TEST ONLY: the app's rectification against the runtime's own CPU
// rectifier (u_stereo_rectify, itself golden-tested against OpenCV 4.10) and
// the runtime's OpenCV fixtures. Built only when DXRCAM_RUNTIME_DIR names a
// runtime checkout (tests/CMakeLists.txt); the app never links the runtime.
//
// What must agree: the rectifying rotations (both are Bouguet's) and the
// geometry they imply. What differs by design: the focal length and the
// principal point (the app keeps the widest no-black-border field, the
// runtime OpenCV's alpha = 0 inner box with its corner-centroid centre).

#include "check.h"
#include "rectify_synth.h"
#include "stereo_rectify.h"

extern "C" {
#include "util/u_stereo_rectify.h"
}
#ifdef DXRCAM_HAVE_FIXTURES
#include "stereo_rectify_fixtures.h"
#endif

#include <cstdio>

using namespace dxrcam;

namespace {

struct u_stereo_rectify_input
oracle_input(const RawCalibration &c, uint32_t w, uint32_t h)
{
	struct u_stereo_rectify_input in = {};
	in.width = w;
	in.height = h;
	in.calib_width = c.width;
	in.calib_height = c.height;
	for (int e = 0; e < 2; e++) {
		in.eye[e].fx = c.eye[e].fx;
		in.eye[e].fy = c.eye[e].fy;
		in.eye[e].cx = c.eye[e].cx;
		in.eye[e].cy = c.eye[e].cy;
		in.eye[e].model = (uint32_t)c.eye[e].model;
		for (int k = 0; k < 8; k++) {
			in.eye[e].d[k] = c.eye[e].k[k];
		}
	}
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			in.R[i][j] = c.R[i * 3 + j];
		}
		in.T[i] = c.T_mm[i];
	}
	return in;
}

void
compare(const RawCalibration &c, uint32_t w, uint32_t h, const char *name, const double *cv_r1, const double *cv_r2)
{
	Rectification mine;
	std::string why;
	CHECK(compute_rectification(c, w, h, RectifyOptions(), &mine, &why));
	struct u_stereo_rectify_input in = oracle_input(c, w, h);
	struct u_stereo_rectify_result o;
	CHECK(u_stereo_rectify_compute(&in, &o));
	double drot = 0;
	for (int e = 0; e < 2; e++) {
		for (int i = 0; i < 9; i++) {
			drot = std::max(drot, std::fabs(mine.rot[e][i] - o.rot[e][i / 3][i % 3]));
		}
	}
	double dcv = 0;
	if (cv_r1 != nullptr) {
		for (int i = 0; i < 9; i++) {
			dcv = std::max(dcv, std::max(std::fabs(mine.rot[0][i] - cv_r1[i]), std::fabs(mine.rot[1][i] - cv_r2[i])));
		}
	}
	// Rows of the runtime's rectified images agree with the app's after mapping
	// through the two pinholes (same rotations => a pure scale + shift).
	double drow = 0;
	for (double v = 0; v < h; v += h / 7.0) {
		for (double u = 0; u < w; u += w / 9.0) {
			for (uint32_t e = 0; e < 2; e++) {
				double xr, yr, um, vm;
				if (!u_stereo_rectify_map_point(&o, e, u, v, &xr, &yr) || xr < 0 || yr < 0 || xr > w - 1 ||
				    yr > h - 1) {
					continue;
				}
				CHECK(raw_to_rect(mine, e, xr, yr, &um, &vm));
				const double y_norm_o = (v - o.cy) / o.f, y_norm_m = (vm - mine.cy) / mine.f;
				drow = std::max(drow, std::fabs(y_norm_o - y_norm_m) * mine.f);
			}
		}
	}
	char cvs[48] = "";
	if (cv_r1 != nullptr) {
		std::snprintf(cvs, sizeof(cvs), ", vs OpenCV %.1e", dcv);
	}
	std::printf("  %-16s rotations vs runtime %.1e%s; rows %.1e px; f app %.2f vs runtime %.2f (field %+.2f %%), "
	            "pp app (%.1f, %.1f) runtime (%.1f, %.1f)\n",
	            name, drot, cvs, drow, mine.f, o.f, 100.0 * (o.f / mine.f - 1.0), mine.cx, mine.cy, o.cx, o.cy);
	// 1e-8 rad: the fixtures' R is orthonormal to ~1e-10 only, and the two
	// rotation-vector extractions differ at that level (2e-7 px at f = 450).
	CHECK(drot < 1e-8);
	if (cv_r1 != nullptr) {
		CHECK(dcv < 1e-7); // OpenCV orthonormalises R by SVD first: 1.3e-8 on sim_distorted
	}
	CHECK(drow < 1e-6);
	// The app keeps at least the runtime's field (a smaller or equal f), give
	// or take the off-centre threshold (it keeps the principal point centred
	// unless that costs more than RectifyOptions::off_centre_gain of field),
	// and neither leaves a black border.
	CHECK(mine.f <= o.f * (1.0 + RectifyOptions().off_centre_gain + 1e-4));
	CHECK(rectification_border_valid(mine));
}

} // namespace

int
main()
{
	std::printf("app rectification vs the runtime's u_stereo_rectify:\n");
	for (LensModel m : {LensModel::None, LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
		const char *n = m == LensModel::None ? "synth none"
		                : m == LensModel::Radtan5 ? "synth radtan5"
		                : m == LensModel::Radtan8 ? "synth radtan8"
		                                          : "synth kb4";
		compare(synth::make_rig(m), 1920, 1440, n, nullptr, nullptr);
	}
#ifdef DXRCAM_HAVE_FIXTURES
	const struct stereo_rectify_fixture *fx[] = {&k_fixture_sim_distorted, &k_fixture_sr_like,
	                                            &k_fixture_radtan8_scaled};
	for (const auto *f : fx) {
		RawCalibration c;
		c.valid = true;
		c.width = f->calib_width ? f->calib_width : f->width;
		c.height = f->calib_height ? f->calib_height : f->height;
		for (int e = 0; e < 2; e++) {
			c.eye[e].fx = f->K[e][0];
			c.eye[e].fy = f->K[e][4];
			c.eye[e].cx = f->K[e][2];
			c.eye[e].cy = f->K[e][5];
			c.eye[e].model = (LensModel)f->model;
			for (int k = 0; k < 8; k++) {
				c.eye[e].k[k] = f->D[e][k];
			}
		}
		for (int i = 0; i < 9; i++) {
			c.R[i] = f->R[i];
		}
		for (int i = 0; i < 3; i++) {
			c.T_mm[i] = f->T[i];
		}
		compare(c, (uint32_t)f->width, (uint32_t)f->height, f->name, f->R1, f->R2);
	}
#endif
	return CHECK_DONE();
}
