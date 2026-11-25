// SPDX-License-Identifier: Apache-2.0
// A metadata fixture with every field set, and field-by-field comparisons.
#pragma once

#include "dxrmedia/metadata.h"
#include "dxrmedia/xmp.h"
#include "test_util.h"

#include <cmath>

inline dxrmedia::Calibration full_calibration() {
	dxrmedia::Calibration c;
	dxrmedia::CalibrationRaw r;
	r.size = {{4032, 3024}};
	r.left = {2950.125, 2951.5, 2016.25, 1511.75, "radtan8", {0.1, -0.25, 0.001, -0.0005, 0.05, 0.2, -0.1, 0.03}};
	r.right = {2948.0, 2949.0, 2010.5, 1509.0, "radtan8", {0.09, -0.24, 0.0012, -0.0004, 0.04, 0.19, -0.09, 0.02}};
	r.rRightFromLeft = {{0.9999, -0.0012, 0.0101, 0.0013, 0.99999, -0.0034, -0.0101, 0.0034, 0.99994}};
	r.tRightFromLeftMm = {{-24.97, 0.12, -0.3}};
	c.raw = r;
	dxrmedia::CalibrationRectified q;
	q.size = {{3840, 2160}};
	q.fx = 2800.5;
	q.fy = 2800.5;
	q.cxLeft = 1920.25;
	q.cxRight = 1918.75;
	q.cy = 1080.5;
	q.rLeft = {{1, 0.001, 0, -0.001, 1, 0, 0, 0, 1}};
	q.rRight = {{1, 0, 0.002, 0, 1, 0, -0.002, 0, 1}};
	q.verticalOffset = -0.000375;
	q.verticalSlope = 0.0012;
	c.rectified = q;
	c.source = "measured";
	c.sourceId = "rec 2026-11-24T10:00:00Z \"quoted\" & <tagged>";
	return c;
}

inline dxrmedia::StillMeta full_meta() {
	dxrmedia::StillMeta m;
	m.exif.make = "ACME";
	m.exif.model = "StereoPad 2";
	m.exif.software = "DisplayXR Camera 0.1.0";
	m.exif.dateTimeOriginal = "2026:11:24 10:11:12";
	m.exif.offsetTimeOriginal = "+01:00";
	m.exif.exposureTimeS = 1.0 / 120.0;
	m.exif.iso = 400;
	m.exif.focalLengthMm = 4.25;
	m.exif.fNumber = 1.8;
	m.exif.subjectDistanceM = 1.5;
	m.exif.pixelXDimension = 320;
	m.exif.pixelYDimension = 180;
	auto& s = m.stereo;
	s.eyeWidth = 320;
	s.eyeHeight = 180;
	s.rectified = true;
	s.alignment = "parallel";
	s.convergence = 0.0125;
	s.convergenceDistanceMm = 1500.5;
	s.convergenceSource = "tap";
	s.disparityNear = 0.031;
	s.disparityFar = 0.0021;
	s.baselineMm = 24.97;
	s.focalFrac = 0.729296875;
	s.focalYFrac = 0.7293;
	s.cxFrac = 0.5000651;
	s.cyFrac = 0.4995;
	s.facing = "rear";
	s.focusDistanceMm = 1480;
	s.captureTimeLeftNs = 1234567890123456789LL;
	s.captureTimeRightNs = 1234567890123498765LL;
	s.calibrationSource = "measured";
	s.cameraName = "Built-in 3D camera";
	s.pixelSource = "still";
	s.sourceLossy = true;
	s.calibration = full_calibration();
	s.disparityMapNear = 0.035;
	s.disparityMapFar = 0.0;
	s.disparityMapEye = "left";
	return m;
}

inline bool same_lens(const dxrmedia::LensIntrinsics& a, const dxrmedia::LensIntrinsics& b) {
	return a.fx == b.fx && a.fy == b.fy && a.cx == b.cx && a.cy == b.cy && a.model == b.model &&
	       a.coeffs == b.coeffs;
}

inline void check_calibration_equal(const dxrmedia::Calibration& a, const dxrmedia::Calibration& b) {
	CHECK(a.raw.has_value() == b.raw.has_value());
	if (a.raw && b.raw) {
		CHECK(a.raw->size == b.raw->size);
		CHECK(same_lens(a.raw->left, b.raw->left));
		CHECK(same_lens(a.raw->right, b.raw->right));
		CHECK(a.raw->rRightFromLeft == b.raw->rRightFromLeft);
		CHECK(a.raw->tRightFromLeftMm == b.raw->tRightFromLeftMm);
	}
	CHECK(a.rectified.has_value() == b.rectified.has_value());
	if (a.rectified && b.rectified) {
		const auto &x = *a.rectified, &y = *b.rectified;
		CHECK(x.size == y.size);
		CHECK(x.fx == y.fx && x.fy == y.fy && x.cxLeft == y.cxLeft && x.cxRight == y.cxRight && x.cy == y.cy);
		CHECK(x.rLeft == y.rLeft);
		CHECK(x.rRight == y.rRight);
		CHECK(x.verticalOffset == y.verticalOffset && x.verticalSlope == y.verticalSlope);
	}
	CHECK(a.source == b.source);
	CHECK(a.sourceId == b.sourceId);
}

// Exact equality of every dxr field (numbers round-trip exactly through text).
inline void check_stereo_equal(const dxrmedia::StereoMeta& a, const dxrmedia::StereoMeta& b) {
	CHECK(a.eyeWidth == b.eyeWidth);
	CHECK(a.eyeHeight == b.eyeHeight);
	CHECK(a.rectified == b.rectified);
	CHECK(a.alignment == b.alignment);
	CHECK(a.convergence == b.convergence);
	CHECK(a.convergenceDistanceMm == b.convergenceDistanceMm);
	CHECK(a.convergenceSource == b.convergenceSource);
	CHECK(a.disparityNear == b.disparityNear);
	CHECK(a.disparityFar == b.disparityFar);
	CHECK(a.baselineMm == b.baselineMm);
	CHECK(a.focalFrac == b.focalFrac);
	CHECK(a.focalYFrac == b.focalYFrac);
	CHECK(a.cxFrac == b.cxFrac);
	CHECK(a.cyFrac == b.cyFrac);
	CHECK(a.facing == b.facing);
	CHECK(a.focusDistanceMm == b.focusDistanceMm);
	CHECK(a.captureTimeLeftNs == b.captureTimeLeftNs);
	CHECK(a.captureTimeRightNs == b.captureTimeRightNs);
	CHECK(a.calibrationSource == b.calibrationSource);
	CHECK(a.cameraName == b.cameraName);
	CHECK(a.pixelSource == b.pixelSource);
	CHECK(a.sourceLossy == b.sourceLossy);
	CHECK(a.calibration.has_value() == b.calibration.has_value());
	if (a.calibration && b.calibration) check_calibration_equal(*a.calibration, *b.calibration);
	CHECK(a.disparityMapNear == b.disparityMapNear);
	CHECK(a.disparityMapFar == b.disparityMapFar);
	CHECK(a.disparityMapEye == b.disparityMapEye);
}

inline bool near_rel(double a, double b, double rel = 1e-6) {
	return std::fabs(a - b) <= rel * std::max(std::fabs(a), std::fabs(b));
}

inline void check_exif_equal(const dxrmedia::ExifMeta& w, const dxrmedia::ExifMeta& r) {
	CHECK(w.make == r.make);
	CHECK(w.model == r.model);
	CHECK(w.software == r.software);
	CHECK(w.dateTimeOriginal == r.dateTimeOriginal);
	CHECK(w.offsetTimeOriginal == r.offsetTimeOriginal);
	CHECK(r.exposureTimeS && near_rel(*w.exposureTimeS, *r.exposureTimeS));
	CHECK(w.iso == r.iso);
	CHECK(r.focalLengthMm && near_rel(*w.focalLengthMm, *r.focalLengthMm));
	CHECK(r.fNumber && near_rel(*w.fNumber, *r.fNumber));
	CHECK(r.subjectDistanceM && near_rel(*w.subjectDistanceM, *r.subjectDistanceM));
	CHECK(w.pixelXDimension == r.pixelXDimension);
	CHECK(w.pixelYDimension == r.pixelYDimension);
	CHECK(r.orientation && *r.orientation == 1);
}

// Serialisers that must succeed in the test (a failure is a test failure).
inline std::string ser(const dxrmedia::StereoMeta& m) {
	std::string p, e;
	const bool ok = dxrmedia::xmp_serialize(m, p, &e);
	CHECK_MSG(ok, e);
	return p;
}
inline std::string cal_json(const dxrmedia::Calibration& c) {
	std::string j, e;
	const bool ok = dxrmedia::calibration_to_json(c, j, &e);
	CHECK_MSG(ok, e);
	return j;
}
