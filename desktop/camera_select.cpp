// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Camera choice, see camera_select.h.
 */

#include "camera_select.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace dxrcam {

namespace {

std::string
lower(const std::string &s)
{
	std::string o(s);
	for (char &c : o) {
		c = (char)std::tolower((unsigned char)c);
	}
	return o;
}

bool
has(const std::string &hay, const char *needle)
{
	return hay.find(needle) != std::string::npos;
}

int
rate_score(int fps, int want)
{
	if (want > 0 && fps == want) {
		return 1000000;
	}
	return fps <= 60 ? 1000 + fps : 1000 - fps;
}

} // namespace

int
format_fps(const CameraFormat &f)
{
	return f.fps_den <= 0 ? 0 : (f.fps_num + f.fps_den / 2) / f.fps_den;
}

bool
is_denied_camera_name(const std::string &name, const std::string &extra)
{
	const std::string n = lower(name);
	for (const char *b : {"tracking", "infrared", "depth"}) {
		if (has(n, b)) {
			return true;
		}
	}
	// "IR" as a word: "Integrated IR Camera", "HD IR-Webcam", not "Air Camera".
	const auto letter = [&](size_t i) { return i < n.size() && std::isalnum((unsigned char)n[i]) != 0; };
	for (size_t i = n.find("ir"); i != std::string::npos; i = n.find("ir", i + 1)) {
		if ((i == 0 || !letter(i - 1)) && !letter(i + 2)) {
			return true;
		}
	}
	const std::string e = lower(extra);
	for (size_t start = 0; start <= e.size();) {
		size_t end = e.find(';', start);
		if (end == std::string::npos) {
			end = e.size();
		}
		std::string tok = e.substr(start, end - start);
		while (!tok.empty() && tok.front() == ' ') {
			tok.erase(tok.begin());
		}
		while (!tok.empty() && tok.back() == ' ') {
			tok.pop_back();
		}
		if (!tok.empty() && n.find(tok) != std::string::npos) {
			return true;
		}
		start = end + 1;
	}
	return false;
}

bool
looks_stereo(const CameraDevice &d)
{
	const std::string n = lower(d.name);
	if (has(n, "spatiallabs eyes") || has(n, "stereo")) {
		return true;
	}
	for (const CameraFormat &f : d.formats) {
		if (f.h > 0 && (float)f.w / (float)f.h >= 2.4f) {
			return true;
		}
	}
	return false;
}

int64_t
FrameClock::stamp(int64_t system_ns, int64_t now_ns)
{
	constexpr int64_t kLostNs = 1000000000LL;
	const int64_t way = now_ns - system_ns;
	// A frame a second off the others has another clock (macOS numbers the first from 0): start over.
	if (!started_ || way < least_ - kLostNs || way > least_ + kLostNs) {
		started_ = true;
		least_ = way;
	}
	least_ = std::min(least_, way);
	int64_t t = system_ns + least_;
	if (t <= last_ && last_ - t < kLostNs) {
		t = last_ + 1; // the clock was just set back a little: the order stays
	}
	last_ = t;
	return t;
}

int64_t
picture_delay_ns(const std::string &name, const char *override_ms)
{
	if (override_ms != nullptr && *override_ms != '\0') {
		char *end = nullptr;
		const double ms = std::strtod(override_ms, &end);
		if (*end == '\0' && ms >= 0 && ms <= 1000) {
			return (int64_t)(ms * 1e6);
		}
	}
#if defined(_WIN32)
	constexpr int64_t kEyesNs = 90000000LL; // 3840x2160 at 60; at 30 it is 210 ms
#else
	constexpr int64_t kEyesNs = 120000000LL; // macOS, 3840x2160 at 30, of which 36 ms are USB and the decoder
#endif
	return has(lower(name), "spatiallabs eyes") ? kEyesNs : 0;
}

int
default_camera(const std::vector<CameraDevice> &devs, const std::string &remembered)
{
	for (size_t i = 0; i < devs.size() && !remembered.empty(); i++) {
		if (!devs[i].denied && devs[i].name == remembered) {
			return (int)i;
		}
	}
	for (size_t i = 0; i < devs.size(); i++) {
		if (!devs[i].denied && looks_stereo(devs[i])) {
			return (int)i;
		}
	}
	return -1;
}

int
select_camera(const std::vector<CameraDevice> &devs, const std::string &selector, const std::string &remembered)
{
	const std::string sel = lower(selector);
	if (sel.empty() || sel == "auto") {
		return default_camera(devs, remembered);
	}
	if (sel.find_first_not_of("0123456789") == std::string::npos) {
		const long want = std::strtol(sel.c_str(), nullptr, 10);
		long k = 0;
		for (size_t i = 0; i < devs.size(); i++) {
			if (!devs[i].denied && k++ == want) {
				return (int)i;
			}
		}
		return -1;
	}
	for (size_t i = 0; i < devs.size(); i++) {
		if (!devs[i].denied && lower(devs[i].name).find(sel) != std::string::npos) {
			return (int)i;
		}
	}
	return -1;
}

bool
choose_format(const CameraDevice &d, int want_fps, CameraFormat *out)
{
	const CameraFormat *best = nullptr;
	long long best_area = 0;
	int best_rate = 0;
	for (const CameraFormat &f : d.formats) {
		if (f.mjpg || f.w < 4 || f.h < 2) {
			continue;
		}
		const long long area = (long long)f.w * f.h;
		const int rate = rate_score(format_fps(f), want_fps);
		if (best == nullptr || area > best_area || (area == best_area && rate > best_rate) ||
		    (area == best_area && rate == best_rate && f.nv12 && !best->nv12)) {
			best = &f;
			best_area = area;
			best_rate = rate;
		}
	}
	if (best == nullptr) {
		return false;
	}
	*out = *best;
	return true;
}

OpenFailure
classify_open_error(const std::string &error)
{
	const std::string e = lower(error);
	if (has(e, "80070005") || has(e, "denied") || has(e, "not authorized") || has(e, "permission")) {
		return OpenFailure::Denied;
	}
	// ERROR_SHARING_VIOLATION, ERROR_BUSY, MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED,
	// MF_E_HW_MFT_FAILED_START_STREAMING ("a lack of hardware resources").
	if (has(e, "80070020") || has(e, "800700aa") || has(e, "c00d3ea3") || has(e, "c00d3704") || has(e, "in use") ||
	    has(e, "being used") || has(e, "busy") || has(e, "hardware resources")) {
		return OpenFailure::InUse;
	}
	return OpenFailure::Other;
}

} // namespace dxrcam
