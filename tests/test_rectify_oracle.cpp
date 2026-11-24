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
#include <string>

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

//! Both rectifiers accept, or both refuse (the runtime's acceptance rules are
//! the reference for the app's limits).
void
acceptance(const char *name, const RawCalibration &c, bool expect)
{
	Rectification mine;
	std::string why;
	const bool a = compute_rectification(c, c.width, c.height, RectifyOptions(), &mine, &why);
	struct u_stereo_rectify_input in = oracle_input(c, c.width, c.height);
	struct u_stereo_rectify_result o;
	const bool b = u_stereo_rectify_compute(&in, &o);
	std::printf("  %-26s app %s, runtime %s%s%s\n", name, a ? "accepts" : "refuses", b ? "accepts" : "refuses",
	            a ? "" : ": ", a ? "" : why.c_str());
	CHECK(a == b);
	CHECK(a == expect);
}

RawCalibration
lenses(LensModel m, double f, const double *k, uint32_t w, uint32_t h)
{
	RawCalibration c = synth::make_rig(m);
	c.width = w;
	c.height = h;
	for (int e = 0; e < 2; e++) {
		c.eye[e].model = m;
		c.eye[e].fx = c.eye[e].fy = f - 2 * e;
		c.eye[e].cx = (w - 1) * 0.5 + 4 - 12 * e;
		c.eye[e].cy = (h - 1) * 0.5 - 3 + 12 * e;
		for (int i = 0; i < 8; i++) {
			c.eye[e].k[i] = k[i];
		}
	}
	return c;
}

} // namespace

int
main()
{
	std::printf("acceptance: the app's limits against the runtime's rules\n");
	{
		const double kw[8] = {0.02, -0.003, 0.0004, -0.00002};
		acceptance("kb4 wide f=430", lenses(LensModel::Kb4, 430, kw, 1920, 1440), false);
		const double kn[8] = {-0.012, 0.004, -0.001, 0.0002};
		acceptance("kb4 normal f=980", lenses(LensModel::Kb4, 980, kn, 1920, 1440), true);
		const double rs[8] = {-0.38, 0.17, 0.001, -0.001, -0.03};
		acceptance("radtan5 strong f=1480", lenses(LensModel::Radtan5, 1480, rs, 1920, 1440), true);
		// The tablet's rear pair as the runtime reported it (RAW, 1920x1440).
		RawCalibration d = synth::make_rig(LensModel::Radtan8);
		const double kl[8] = {0.10188, -0.01363, 0.00042, 0.00056, 1.45177, 0.0, 0.26257, 1.26138};
		const double kr[8] = {0.11866, -6.83627, 0.00087, 0.00103, 15.93155, 0.0, -6.41465, 15.46708};
		d.eye[0].fx = 1513.31, d.eye[0].fy = 1509.12, d.eye[0].cx = 950.93, d.eye[0].cy = 715.41;
		d.eye[1].fx = 1513.10, d.eye[1].fy = 1508.74, d.eye[1].cx = 957.05, d.eye[1].cy = 727.84;
		for (int i = 0; i < 8; i++) {
			d.eye[0].k[i] = kl[i];
			d.eye[1].k[i] = kr[i];
		}
		const float q[4] = {-0.004105f, 0.003983f, -0.000977f, 0.999983f}, pp[3] = {0.045154f, 0, 0};
		extrinsics_from_right_pose(q, pp, d.R, d.T_mm);
		acceptance("tablet rear pair (device)", d, true);
		const double vert[3] = {0.5, 25, 0};
		acceptance("vertical pair", synth::make_rig(LensModel::Radtan5, 1.0, nullptr, vert), false);
	}

	std::printf("vertical refinement: the app's corrected map vs the runtime's (v_offset / v_slope):\n");
	{
		for (LensModel m : {LensModel::Radtan5, LensModel::Radtan8, LensModel::Kb4}) {
			const RawCalibration base = synth::make_rig(m);
			const double A = 0.0021, B = -0.0035; // ~3 px, a row slope
			struct u_stereo_rectify_input in = oracle_input(base, 1920, 1440);
			in.v_offset = A;
			in.v_slope = B;
			struct u_stereo_rectify_result o;
			CHECK(u_stereo_rectify_compute(&in, &o));
			RawCalibration c = base;
			c.vc.valid = true;
			c.vc.A = A;
			c.vc.B = B;
			for (int e = 0; e < 2; e++) {
				for (int i = 0; i < 9; i++) {
					c.vc.rot[e][i] = o.rot[e][i / 3][i % 3]; // the service's R1 / R2
				}
			}
			Rectification r;
			std::string why;
			CHECK(compute_rectification(c, 1920, 1440, RectifyOptions(), &r, &why));
			// The same normalised (corrected) position through both maps lands on
			// the same raw pixel: the two pinholes differ, the geometry must not.
			double worst = 0;
			for (double y = -0.3; y <= 0.3; y += 0.05) {
				for (double x = -0.4; x <= 0.4; x += 0.05) {
					for (uint32_t e = 0; e < 2; e++) {
						double xa, ya, xb, yb;
						const bool a = rect_to_raw(r, e, r.f * x + r.cx, r.f * y + r.cy, &xa, &ya);
						const bool b = u_stereo_rectify_map_point(&o, e, o.f * x + o.cx, o.f * y + o.cy, &xb, &yb);
						CHECK(a && b);
						worst = std::max(worst, std::max(std::fabs(xa - xb), std::fabs(ya - yb)));
					}
				}
			}
			std::printf("  model %u: max raw-pixel difference %.2e px\n", (unsigned)m, worst);
			CHECK(worst < 1e-6);
		}
	}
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
