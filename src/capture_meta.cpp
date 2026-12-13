// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Capture metadata, see capture_meta.h.
 */

#include "capture_meta.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace dxrcam {

namespace {

// Civil date from days since 1970-01-01 (Howard Hinnant's algorithm): no
// dependency on the process' time zone or locale.
void
civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const unsigned doe = (unsigned)(z - era * 146097);
	const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t yy = (int64_t)yoe + era * 400;
	const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const unsigned mp = (5 * doy + 2) / 153;
	*d = doy - (153 * mp + 2) / 5 + 1;
	*m = mp < 10 ? mp + 3 : mp - 9;
	*y = (int)(yy + (*m <= 2));
}

struct Local
{
	int y;
	unsigned mo, d, h, mi, s;
};

Local
local_of(const WallTime &t)
{
	const int64_t s = t.unix_s + (int64_t)t.utc_offset_min * 60;
	int64_t days = s / 86400, rem = s % 86400;
	if (rem < 0) {
		rem += 86400;
		days -= 1;
	}
	Local l;
	civil_from_days(days, &l.y, &l.mo, &l.d);
	l.h = (unsigned)(rem / 3600);
	l.mi = (unsigned)(rem % 3600 / 60);
	l.s = (unsigned)(rem % 60);
	return l;
}

// A float as the double its shortest decimal spells (0.012f -> 0.012, not
// 0.012000000104308128): the file then carries the value the app had.
double
from_float(float f)
{
	if (!std::isfinite(f)) {
		return f;
	}
	char b[32];
	for (int p = 6; p <= 9; p++) {
		std::snprintf(b, sizeof(b), "%.*g", p, (double)f);
		const double d = std::strtod(b, nullptr);
		if ((float)d == f) {
			return d;
		}
	}
	return f;
}

bool
finite_pos(double v)
{
	return std::isfinite(v) && v > 0;
}

} // namespace

WallTime
wall_time_now()
{
	WallTime w;
	const time_t now = time(nullptr);
	w.unix_s = (int64_t)now;
	struct tm lt = {};
#ifdef _WIN32
	// No tm_gmtoff: the offset is the local civil time read as if it were UTC,
	// less the time itself (daylight saving included).
	if (localtime_s(&lt, &now) == 0) {
		w.utc_offset_min = (int32_t)((_mkgmtime(&lt) - now) / 60);
	}
#else
	if (localtime_r(&now, &lt) != nullptr) {
		w.utc_offset_min = (int32_t)(lt.tm_gmtoff / 60);
	}
#endif
	return w;
}

std::string
exif_datetime(const WallTime &t)
{
	const Local l = local_of(t);
	char b[32];
	std::snprintf(b, sizeof(b), "%04d:%02u:%02u %02u:%02u:%02u", l.y, l.mo, l.d, l.h, l.mi, l.s);
	return b;
}

std::string
exif_offset(const WallTime &t)
{
	const int32_t m = t.utc_offset_min;
	const int32_t a = m < 0 ? -m : m;
	char b[16];
	std::snprintf(b, sizeof(b), "%c%02d:%02d", m < 0 ? '-' : '+', a / 60, a % 60);
	return b;
}

std::string
name_variant(const std::string &name, uint32_t n)
{
	if (n == 0) {
		return name;
	}
	static const std::string kSbs = "_sbs.mp4";
	size_t cut = std::string::npos;
	if (name.size() > kSbs.size() && name.compare(name.size() - kSbs.size(), kSbs.size(), kSbs) == 0) {
		cut = name.size() - kSbs.size(); // the layout suffix stays last
	} else {
		cut = name.rfind('.');
	}
	if (cut == std::string::npos) {
		cut = name.size();
	}
	return name.substr(0, cut) + "_" + std::to_string(n) + name.substr(cut);
}

std::string
capture_file_name(const WallTime &t, bool video, uint32_t n)
{
	const Local l = local_of(t);
	char b[64];
	std::snprintf(b, sizeof(b), "DXR_%04d%02u%02u_%02u%02u%02u", l.y, l.mo, l.d, l.h, l.mi, l.s);
	return name_variant(std::string(b) + (video ? "_sbs.mp4" : ".jpg"), n);
}

ConvergenceSnapshot
rescaled(const ConvergenceSnapshot &c, double k)
{
	ConvergenceSnapshot o = c;
	if (!(k > 0) || !std::isfinite(k)) {
		o.valid = false;
		o.range_valid = false;
		o.c = o.near_d = o.far_d = 0;
		return o;
	}
	o.c = (float)(c.c * k);
	o.near_d = (float)(c.near_d * k);
	o.far_d = (float)(c.far_d * k);
	return o;
}

bool
distance_mm_of(float c, const Pinhole &p, double baseline_mm, double *mm)
{
	if (!p.valid || p.w == 0 || !finite_pos(p.fx) || !finite_pos(baseline_mm) || !(std::isfinite(c) && c > 1e-6f)) {
		return false;
	}
	*mm = p.fx * baseline_mm / ((double)c * p.w);
	return std::isfinite(*mm);
}

const char *
calibration_source_name(uint32_t xr_source)
{
	switch (xr_source) {
	case 1: return "factory";  // XR_STEREO_CAMERA_CALIBRATION_SOURCE_FACTORY_DXR
	case 2: return "measured"; // XR_STEREO_CAMERA_CALIBRATION_SOURCE_MEASURED_DXR
	default: return "unknown";
	}
}

dxrmedia::Calibration
calibration_of(const CaptureFacts &f)
{
	dxrmedia::Calibration c;
	static const char *kModel[] = {"none", "radtan5", "radtan8", "kb4"};
	auto lens = [](const Lens &l) {
		dxrmedia::LensIntrinsics o;
		o.fx = l.fx;
		o.fy = l.fy;
		o.cx = l.cx;
		o.cy = l.cy;
		const uint32_t m = std::min(3u, (uint32_t)l.model);
		o.model = kModel[m];
		const size_t n = m == 1 ? 5 : (m == 2 ? 8 : (m == 3 ? 4 : 0));
		o.coeffs.assign(l.k, l.k + n);
		return o;
	};
	// RAW: the lenses at the size the frames had (the rectification's own
	// copy, rescaled to that size), extrinsics from the RAW calibration.
	if (f.rect != nullptr && f.rect->valid && f.raw != nullptr && f.raw->valid) {
		dxrmedia::CalibrationRaw r;
		r.size = {{(int)f.rect->width, (int)f.rect->height}};
		r.left = lens(f.rect->raw[0]);
		r.right = lens(f.rect->raw[1]);
		for (int i = 0; i < 9; i++) {
			r.rRightFromLeft[i] = f.raw->R[i];
		}
		for (int i = 0; i < 3; i++) {
			r.tRightFromLeftMm[i] = f.raw->T_mm[i];
		}
		c.raw = r;
	}
	if (f.stored.valid) {
		dxrmedia::CalibrationRectified q;
		q.size = {{(int)f.stored.w, (int)f.stored.h}};
		q.fx = f.stored.fx;
		q.fy = f.stored.fy;
		q.cxLeft = f.stored.cx;
		q.cxRight = f.stored.cx; // one principal point: parallel, zero disparity at infinity
		q.cy = f.stored.cy;
		if (f.rect != nullptr && f.rect->valid) {
			for (int i = 0; i < 9; i++) {
				q.rLeft[i] = f.rect->rot[0][i];
				q.rRight[i] = f.rect->rot[1][i];
			}
			if (f.rect->corrected) {
				q.verticalOffset = f.rect->v_offset;
				q.verticalSlope = f.rect->v_slope;
			}
		}
		c.rectified = q;
	}
	c.source = calibration_source_name(f.calibration_source); // spec v8 reports it; older runtimes: unknown
	char b[96];
	std::snprintf(b, sizeof(b), "runtime calibration generation %u", f.calibration_generation);
	c.sourceId = b;
	return c;
}

dxrmedia::StereoMeta
stereo_meta_of(const CaptureFacts &f)
{
	dxrmedia::StereoMeta s;
	if (f.eye_w > 0) {
		s.eyeWidth = (int)f.eye_w;
		s.eyeHeight = (int)f.eye_h;
	}
	s.rectified = f.rectified;
	if (f.rectified) {
		s.alignment = "parallel";
	}
	if (f.conv.valid && std::isfinite(f.conv.c)) {
		s.convergence = from_float(f.conv.c);
		static const char *kSrc[] = {"auto", "tap", "manual"};
		s.convergenceSource = kSrc[std::min<uint8_t>(f.conv.source, 2)];
		double mm;
		if (distance_mm_of(f.conv.c, f.stored, f.baseline_mm, &mm)) {
			s.convergenceDistanceMm = mm;
		}
	}
	if (f.conv.range_valid && std::isfinite(f.conv.near_d) && std::isfinite(f.conv.far_d)) {
		s.disparityNear = from_float(f.conv.near_d);
		s.disparityFar = from_float(f.conv.far_d);
	}
	if (finite_pos(f.baseline_mm)) {
		s.baselineMm = f.baseline_mm;
	}
	if (f.stored.valid && f.stored.w > 0 && f.stored.h > 0) {
		s.focalFrac = f.stored.fx / f.stored.w;
		s.focalYFrac = f.stored.fy / f.stored.w;
		s.cxFrac = f.stored.cx / f.stored.w;
		s.cyFrac = f.stored.cy / f.stored.h;
	}
	s.facing = f.external ? "external" : (f.front ? "front" : "rear");
	if (f.result.has_focus_distance && f.focus_calibration != 0 && finite_pos(f.result.focus_d)) {
		s.focusDistanceMm = 1000.0 / f.result.focus_d;
	}
	if (f.result.has_eye_times) {
		s.captureTimeLeftNs = f.result.eye_ns[0];
		s.captureTimeRightNs = f.result.eye_ns[1];
	}
	s.cameraName = f.camera_name;
	s.pixelSource = f.pixel_source;
	if (f.lossy >= 0) {
		s.sourceLossy = f.lossy == 1;
	}
	const bool have_cal = (f.rect != nullptr && f.rect->valid) || f.stored.valid;
	s.calibrationSource = have_cal ? calibration_source_name(f.calibration_source) : "none";
	if (have_cal) {
		s.calibration = calibration_of(f);
	}
	return s;
}

dxrmedia::StillMeta
still_meta_of(const CaptureFacts &f)
{
	dxrmedia::StillMeta m;
	m.exif.make = f.make;
	m.exif.model = f.model;
	m.exif.software = f.software;
	m.exif.dateTimeOriginal = exif_datetime(f.time);
	m.exif.offsetTimeOriginal = exif_offset(f.time);
	if (f.result.has_exposure && f.result.exposure_ns > 0) {
		m.exif.exposureTimeS = (double)f.result.exposure_ns / 1e9;
	}
	if (f.result.has_iso && f.result.iso > 0) {
		m.exif.iso = f.result.iso;
	}
	if (f.result.has_focus_distance && f.focus_calibration != 0 && finite_pos(f.result.focus_d)) {
		m.exif.subjectDistanceM = 1.0 / f.result.focus_d;
	}
	m.stereo = stereo_meta_of(f);
	return m;
}

dxrmedia::FrameMeta
frame_meta_of(const ConvergenceSnapshot &conv,
              const CaptureResult &result,
              uint32_t focus_calibration,
              const Pinhole &stored,
              double baseline_mm)
{
	dxrmedia::FrameMeta m;
	if (conv.valid && std::isfinite(conv.c)) {
		m.convergenceValid = true;
		m.convergence = conv.c;
		m.convergenceSource = (dxrmedia::ConvergenceSource)std::min<uint8_t>(conv.source, 2);
		double mm;
		if (distance_mm_of(conv.c, stored, baseline_mm, &mm) && mm < 3.0e38) {
			m.convergenceDistanceValid = true;
			m.convergenceDistanceMm = (float)mm;
		}
	}
	if (conv.range_valid && std::isfinite(conv.near_d) && std::isfinite(conv.far_d)) {
		m.disparityRangeValid = true;
		m.disparityNear = conv.near_d;
		m.disparityFar = conv.far_d;
	}
	m.sceneCut = conv.scene_cut;
	if (result.has_focus_distance && focus_calibration != 0 && finite_pos(result.focus_d)) {
		m.focusValid = true;
		m.focusDistanceMm = 1000.0f / result.focus_d;
	}
	if (result.has_exposure && result.has_iso && result.exposure_ns > 0) {
		m.exposureValid = true;
		m.exposureMs = (float)(result.exposure_ns / 1e6);
		m.iso = (uint16_t)std::min<uint32_t>(result.iso, 65535);
	}
	if (result.has_eye_times) {
		m.rightMinusLeftUs = dxrmedia::saturate_delta_us(result.eye_ns[1] - result.eye_ns[0]);
	}
	return m;
}

bool
clip_median(std::vector<float> v, float *out)
{
	v.erase(std::remove_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x); }), v.end());
	if (v.empty()) {
		return false;
	}
	const size_t n = v.size(), mid = n / 2;
	std::nth_element(v.begin(), v.begin() + mid, v.end());
	float m = v[mid];
	if (n % 2 == 0) {
		const float lo = *std::max_element(v.begin(), v.begin() + mid);
		m = 0.5f * (lo + m);
	}
	*out = m;
	return true;
}

CaptureResult
result_turned_180(const CaptureResult &r)
{
	CaptureResult o = r;
	o.eye_ns[0] = r.eye_ns[1];
	o.eye_ns[1] = r.eye_ns[0];
	return o;
}

} // namespace dxrcam
