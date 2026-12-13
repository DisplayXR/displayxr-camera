// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Capture metadata assembly: file names and EXIF times, distances, absent
// values stay absent, the timed sample's bits, the clip median, and a whole
// still written with dxrmedia (DisplayXR/displayxr-media) and read back.
#include "capture_meta.h"
#include "check.h"
#include "rectify_synth.h"

#include "dxrmedia/stills.h"
#include "dxrmedia/xmp.h"

#include "jpeg_encode.h"

#include <cmath>
#include <vector>

using namespace dxrcam;

// Through the app's own encoder (stb on the host): a side-by-side RGBA buffer,
// one eye per call, the way still_capture.cpp hands its read-back over.
static std::vector<uint8_t>
jpeg(int w, int h, uint8_t shade)
{
	std::vector<uint8_t> sbs((size_t)2 * w * h * 4, 255), out;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			uint8_t *p = &sbs[((size_t)y * 2 * w + x) * 4];
			p[0] = p[1] = p[2] = shade;
		}
	}
	bool platform = true;
	CHECK(encode_jpeg(sbs.data(), (uint32_t)w, (uint32_t)h, (uint32_t)(2 * w * 4), 90, &out, &platform));
	CHECK(!platform);
	return out;
}

static void
test_names()
{
	std::printf("file names and EXIF times\n");
	WallTime t;
	t.unix_s = 1795515072; // 2026-11-24 10:11:12 UTC
	t.utc_offset_min = 60;
	CHECK(exif_datetime(t) == "2026:11:24 11:11:12");
	CHECK(exif_offset(t) == "+01:00");
	CHECK(capture_file_name(t, false) == "DXR_20261124_111112.jpg");
	CHECK(capture_file_name(t, true) == "DXR_20261124_111112_sbs.mp4");
	CHECK(capture_file_name(t, false, 2) == "DXR_20261124_111112_2.jpg");
	t.utc_offset_min = -(8 * 60 + 30);
	CHECK(exif_datetime(t) == "2026:11:24 01:41:12");
	CHECK(exif_offset(t) == "-08:30");
	t.unix_s = 1795478400; // 2026-11-24 00:00:00 UTC
	t.utc_offset_min = -60;
	CHECK(exif_datetime(t) == "2026:11:23 23:00:00");
	t.unix_s = 0;
	t.utc_offset_min = 0;
	CHECK(exif_datetime(t) == "1970:01:01 00:00:00");
	std::printf("review #16: name variants keep the _sbs.mp4 suffix last\n");
	CHECK(name_variant("DXR_20261124_111112_sbs.mp4", 0) == "DXR_20261124_111112_sbs.mp4");
	CHECK(name_variant("DXR_20261124_111112_sbs.mp4", 3) == "DXR_20261124_111112_3_sbs.mp4");
	CHECK(name_variant("DXR_20261124_111112.jpg", 2) == "DXR_20261124_111112_2.jpg");
	CHECK(name_variant("noext", 1) == "noext_1");
}

static CaptureFacts
facts(Rectification *rect, RawCalibration *raw)
{
	const RawCalibration c = synth::make_rig(LensModel::Radtan5);
	std::string why;
	compute_rectification(c, c.width, c.height, RectifyOptions(), rect, &why);
	Rectification rc;
	rectification_with_correction(*rect, 0.0004, -0.001, &rc, false);
	*rect = rc;
	*raw = c;
	CaptureFacts f;
	f.make = "Maker";
	f.model = "Model";
	f.software = "DXR Camera test";
	f.time.unix_s = 1795515072;
	f.camera_name = "Built-in 3D camera";
	f.eye_w = 64;
	f.eye_h = 48;
	StoredWindow w;
	w.out_w = 64;
	w.out_h = 48;
	w.scale = 64.0 / 1920.0;
	f.stored = stored_pinhole(*rect, w, false);
	f.baseline_mm = rect->baseline_mm;
	f.rect = rect;
	f.raw = raw;
	f.calibration_generation = 3;
	f.conv.valid = true;
	f.conv.c = 0.02f;
	f.conv.source = 1;
	f.conv.range_valid = true;
	f.conv.near_d = 0.035f;
	f.conv.far_d = 0.004f;
	f.result.has_focus_distance = true;
	f.result.focus_d = 0.5f; // 2 m
	f.result.has_exposure = true;
	f.result.exposure_ns = 8333333;
	f.result.has_iso = true;
	f.result.iso = 200;
	f.result.has_eye_times = true;
	f.result.eye_ns[0] = 1000000000;
	f.result.eye_ns[1] = 1000250000;
	f.pixel_source = "still";
	f.lossy = 1;
	return f;
}

static void
test_meta()
{
	std::printf("stereo metadata: values, distances, absent stays absent\n");
	Rectification rect;
	RawCalibration raw;
	CaptureFacts f = facts(&rect, &raw);
	dxrmedia::StereoMeta s = stereo_meta_of(f);
	CHECK(s.eyeWidth == 64 && s.eyeHeight == 48);
	CHECK(s.convergence && *s.convergence == 0.02); // the float's shortest decimal, not 0.0199999995529651
	CHECK(s.disparityNear && *s.disparityNear == 0.035);
	CHECK(s.convergenceSource == "tap");
	// Z = f/W * B / c
	CHECK(s.convergenceDistanceMm && std::fabs(*s.convergenceDistanceMm - rect.f / 1920.0 * rect.baseline_mm / 0.02) < 1e-3);
	CHECK(s.focalFrac && std::fabs(*s.focalFrac - rect.f / 1920.0) < 1e-9);
	CHECK(s.focusDistanceMm && std::fabs(*s.focusDistanceMm - 2000.0) < 1e-6);
	CHECK(s.captureTimeRightNs && *s.captureTimeRightNs - *s.captureTimeLeftNs == 250000);
	CHECK(s.cameraName == "Built-in 3D camera" && s.pixelSource == "still" && s.sourceLossy == true);
	CHECK(s.calibrationSource == "unknown" && s.calibration.has_value());
	CHECK(s.calibration->source == "unknown");
	// Spec v8 reports where the calibration came from (UNKNOWN = 0 above).
	{
		CaptureFacts g = f;
		g.calibration_source = 2; // MEASURED (a served per-unit record, the calibration app)
		const dxrmedia::StereoMeta m = stereo_meta_of(g);
		CHECK(m.calibrationSource == "measured" && m.calibration && m.calibration->source == "measured");
		g.calibration_source = 1; // FACTORY
		CHECK(stereo_meta_of(g).calibrationSource == "factory");
		g.calibration_source = 7; // a value this build does not know
		CHECK(stereo_meta_of(g).calibrationSource == "unknown");
	}
	CHECK(s.calibration->rectified && s.calibration->rectified->verticalOffset &&
	      *s.calibration->rectified->verticalOffset == 0.0004);
	CHECK(s.calibration->raw && s.calibration->raw->left.model == "radtan5" && s.calibration->raw->left.coeffs.size() == 5);
	CHECK(s.calibration->rectified->size[0] == 64);

	std::printf("absent: invalid convergence, uncalibrated focus, infinity, unknown lossy, no calibration\n");
	CaptureFacts g = f;
	g.conv.valid = false;
	g.conv.range_valid = false;
	g.focus_calibration = 0;
	g.lossy = -1;
	g.result.has_eye_times = false;
	s = stereo_meta_of(g);
	CHECK(!s.convergence && !s.convergenceDistanceMm && s.convergenceSource.empty());
	CHECK(!s.disparityNear && !s.disparityFar);
	CHECK(!s.focusDistanceMm && !s.sourceLossy && !s.captureTimeLeftNs);
	g = f;
	g.result.focus_d = 0; // infinity: not a finite distance
	g.conv.c = 0;          // convergence at infinity: no distance
	s = stereo_meta_of(g);
	CHECK(!s.focusDistanceMm && s.convergence && !s.convergenceDistanceMm);
	g = f;
	g.rect = nullptr;
	g.raw = nullptr;
	g.stored = Pinhole();
	s = stereo_meta_of(g);
	CHECK(s.calibrationSource == "none" && !s.calibration && !s.focalFrac);
	dxrmedia::StillMeta sm = still_meta_of(f);
	CHECK(sm.exif.exposureTimeS && std::fabs(*sm.exif.exposureTimeS - 0.008333333) < 1e-9);
	CHECK(sm.exif.iso == 200u && sm.exif.subjectDistanceM && std::fabs(*sm.exif.subjectDistanceM - 2.0) < 1e-9);
	CHECK(!sm.exif.fNumber && !sm.exif.focalLengthMm);

	std::printf("a turned capture: eye times swap\n");
	const CaptureResult t = result_turned_180(f.result);
	CHECK(t.eye_ns[0] == f.result.eye_ns[1] && t.eye_ns[1] == f.result.eye_ns[0]);
}

static void
test_review()
{
	std::printf("review #11: no calibration, through the capture path: no pinhole facts in the file\n");
	Rectification rect;
	RawCalibration raw;
	CaptureFacts f = facts(&rect, &raw);
	const StoredGeometry g =
	    stored_geometry(nullptr, RectifiedCalibration(), 64, 48, full_window(64, 48), false); // a runtime-rectified frame, no calibration
	f.rect = nullptr;
	f.raw = nullptr;
	f.stored = g.stored;
	f.baseline_mm = g.baseline_mm;
	const dxrmedia::StereoMeta s = stereo_meta_of(f);
	CHECK(!s.focalFrac && !s.focalYFrac && !s.cxFrac && !s.cyFrac && !s.baselineMm);
	CHECK(!s.convergenceDistanceMm);
	CHECK(s.calibrationSource == "none" && !s.calibration);

	std::printf("review #9: the convergence snapshot rescaled; unknown scale = absent\n");
	ConvergenceSnapshot c;
	c.valid = c.range_valid = true;
	c.c = 0.02f;
	c.near_d = 0.04f;
	c.far_d = 0.001f;
	const ConvergenceSnapshot r = rescaled(c, 1.25);
	CHECK(r.valid && std::fabs(r.c - 0.025f) < 1e-7 && std::fabs(r.near_d - 0.05f) < 1e-7);
	const ConvergenceSnapshot u = rescaled(c, 0);
	CHECK(!u.valid && !u.range_valid);
}

static void
test_frame_meta()
{
	std::printf("timed metadata sample bits\n");
	Rectification rect;
	RawCalibration raw;
	CaptureFacts f = facts(&rect, &raw);
	dxrmedia::FrameMeta m = frame_meta_of(f.conv, f.result, 1, f.stored, f.baseline_mm);
	CHECK(m.convergenceValid && m.convergenceDistanceValid && m.disparityRangeValid && m.focusValid && m.exposureValid);
	CHECK(m.convergenceSource == dxrmedia::ConvergenceSource::Tap);
	CHECK(m.rightMinusLeftUs == 250);
	CHECK(std::fabs(m.exposureMs - 8.333333f) < 1e-4 && m.iso == 200);
	const auto enc = dxrmedia::encode_frame_meta(m);
	dxrmedia::FrameMeta back;
	CHECK(dxrmedia::decode_frame_meta(enc.data(), enc.size(), back));
	CHECK(back.convergence == m.convergence && back.flags == 0x3B);
	ConvergenceSnapshot none;
	CaptureResult nr;
	m = frame_meta_of(none, nr, 1, Pinhole(), 0);
	const auto e2 = dxrmedia::encode_frame_meta(m);
	CHECK(e2[2] == 0 && e2[3] == 0);
	none.valid = true;
	none.c = NAN;
	m = frame_meta_of(none, nr, 1, Pinhole(), 0);
	CHECK(!m.convergenceValid);
	f.result.has_iso = false; // exposure needs both
	m = frame_meta_of(f.conv, f.result, 0, f.stored, f.baseline_mm);
	CHECK(!m.exposureValid && !m.focusValid);
}

static void
test_median()
{
	std::printf("clip median\n");
	float m = 0;
	CHECK(!clip_median({}, &m));
	CHECK(clip_median({0.3f, 0.1f, 0.2f}, &m) && m == 0.2f);
	CHECK(clip_median({0.4f, 0.1f, 0.2f, 0.3f}, &m) && std::fabs(m - 0.25f) < 1e-7);
	CHECK(clip_median({NAN, 0.1f, INFINITY}, &m) && m == 0.1f);
}

static void
test_round_trip()
{
	std::printf("a still written with dxrmedia and read back\n");
	Rectification rect;
	RawCalibration raw;
	CaptureFacts f = facts(&rect, &raw);
	const std::vector<uint8_t> l = jpeg(64, 48, 90), r = jpeg(64, 48, 160);
	dxrmedia::StillInputs in;
	in.left = l;
	in.right = r;
	const dxrmedia::StillMeta meta = still_meta_of(f);
	std::vector<uint8_t> file;
	std::string err;
	dxrmedia::StillWriteReport rep;
	CHECK(dxrmedia::write_still(in, meta, file, &err, &rep));
	CHECK(rep.warnings.empty());
	const dxrmedia::StillFile back = dxrmedia::read_still(file);
	CHECK(back.status == dxrmedia::ReadStatus::Ours);
	CHECK(back.images.size() == 2);
	const auto &s = back.meta.stereo;
	CHECK(s.layout == "mpf-pair" && s.eyeWidth == 64);
	CHECK(s.convergence && *s.convergence == *meta.stereo.convergence);
	CHECK(s.cameraName == "Built-in 3D camera" && s.pixelSource == "still" && s.sourceLossy == true);
	CHECK(s.calibration && s.calibration->rectified && s.calibration->rectified->verticalSlope &&
	      *s.calibration->rectified->verticalSlope == -0.001);
	CHECK(back.meta.exif.dateTimeOriginal == "2026:11:24 10:11:12");
	CHECK(back.meta.exif.pixelXDimension == 64u);
	// FocalLengthIn35mmFilm (0xA405, displayxr-media v1.2.0): the camera states none, the
	// library derives it from dxr:FocalFrac and the stored eye, diagonal convention.
	CHECK(!meta.exif.focalLength35mm);
	CHECK(meta.stereo.focalFrac && back.meta.stereo.focalFrac);
	{
		const double w = 64, h = 48;
		const long want = std::lround(*meta.stereo.focalFrac * w * 43.2666 / std::sqrt(w * w + h * h));
		const auto got = back.meta.exif.focalLength35mm;
		CHECK(got && (long)*got == want && *got >= 10u && *got <= 200u);
	}
	{
		// A 4:3 eye with the tablet's FocalFrac near 0.8 reads as a ~28 mm lens.
		dxrmedia::StillMeta m2 = meta;
		m2.stereo.focalFrac = 0.8;
		std::vector<uint8_t> file2;
		CHECK(dxrmedia::write_still(in, m2, file2, &err));
		const auto got = dxrmedia::read_still(file2).meta.exif.focalLength35mm;
		CHECK(got && *got == 28u);
	}
}

static void
test_external_camera()
{
	std::printf("a camera plugged into the computer, uncalibrated: nothing invented\n");
	CaptureFacts f;
	f.eye_w = 3840;
	f.eye_h = 2160;
	f.external = true;
	f.rectified = false;
	f.camera_name = "USB stereo camera";
	f.pixel_source = "stream";
	f.conv.valid = true;
	f.conv.c = 0.02f;
	const dxrmedia::StereoMeta m = stereo_meta_of(f);
	CHECK(m.facing == "external");
	CHECK(m.rectified && !*m.rectified);
	CHECK(m.alignment.empty());
	CHECK(m.calibrationSource == "none");
	CHECK(!m.baselineMm && !m.focalFrac && !m.convergenceDistanceMm && !m.calibration);
	CHECK(m.convergence && std::fabs(*m.convergence - 0.02) < 1e-9);
	// Unchanged for the runtime's cameras.
	CaptureFacts r;
	const dxrmedia::StereoMeta k = stereo_meta_of(r);
	CHECK(k.facing == "rear" && k.rectified && *k.rectified && k.alignment == "parallel");
}

int
main()
{
	test_names();
	test_meta();
	test_review();
	test_frame_meta();
	test_median();
	test_round_trip();
	test_external_camera();
	return CHECK_DONE();
}
