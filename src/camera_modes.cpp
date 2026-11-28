// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Stream mode choice, see camera_modes.h.
 */

#include "camera_modes.h"

#include <cstdio>

namespace dxrcam {

namespace {

uint64_t
area(const ModeDesc &m)
{
	return (uint64_t)m.w * m.h;
}

//! a is a better pick than b among equals: larger, then a known higher rate, then the default.
bool
better(const ModeDesc &a, const ModeDesc &b)
{
	if (area(a) != area(b)) {
		return area(a) > area(b);
	}
	if (a.max_rate != b.max_rate) {
		return a.max_rate > b.max_rate;
	}
	return a.is_default && !b.is_default;
}

} // namespace

std::string
describe(const ModeDesc &m)
{
	char b[96];
	char rate[16];
	if (m.max_rate > 0) {
		std::snprintf(rate, sizeof(rate), "%.2f Hz", m.max_rate);
	} else {
		std::snprintf(rate, sizeof(rate), "rate ?");
	}
	std::snprintf(b, sizeof(b), "%ux%u per eye %s%s%s%s", m.w, m.h, rate, m.is_default ? " DEFAULT" : "",
	              m.stream ? " STREAM" : "", m.still ? " STILL" : "");
	return b;
}

ModeChoice
choose_stream_mode(const std::vector<ModeDesc> &modes)
{
	ModeChoice c;
	const ModeDesc *pick = nullptr;
	for (const ModeDesc &m : modes) {
		if (!m.stream || m.w == 0 || m.h == 0) {
			continue;
		}
		// No rate floor and no width cap: the largest, always (camera_modes.h).
		if (pick == nullptr || better(m, *pick)) {
			pick = &m;
		}
	}
	if (pick == nullptr) {
		c.why = "no STREAM mode: the default";
		return c;
	}
	c.found = true;
	c.mode = *pick;
	c.chain = !pick->is_default;
	c.why = "largest STREAM mode: " + describe(*pick);
	return c;
}

std::vector<ModeDesc>
rank_stream_modes(const std::vector<ModeDesc> &modes,
                  const std::vector<ModeDesc> &refused,
                  const ModeDesc &default_mode)
{
	auto same = [](const ModeDesc &a, const ModeDesc &b) { return a.w == b.w && a.h == b.h; };
	std::vector<ModeDesc> left;
	for (const ModeDesc &m : modes) {
		bool out = m.is_default || same(m, default_mode);
		for (const ModeDesc &r : refused) {
			out = out || same(m, r);
		}
		if (!out) {
			left.push_back(m);
		}
	}
	std::vector<ModeDesc> ranked;
	for (;;) {
		// The default competes too: once it is the best left, the rest are worse.
		std::vector<ModeDesc> pool = left;
		ModeDesc d = default_mode;
		d.is_default = true;
		pool.push_back(d);
		const ModeChoice c = choose_stream_mode(pool);
		if (!c.found || c.mode.is_default) {
			break;
		}
		ranked.push_back(c.mode);
		for (size_t i = 0; i < left.size(); i++) {
			if (same(left[i], c.mode)) {
				left.erase(left.begin() + (long)i);
				break;
			}
		}
	}
	ModeDesc d = default_mode;
	d.is_default = true;
	ranked.push_back(d);
	return ranked;
}

bool
raw_path_possible(const PathFacts &f)
{
	return f.v8 && !f.force_rectified && f.calibrated && !f.natively_rectified;
}

CameraPath
choose_camera_path(const PathFacts &f, bool app_accepts)
{
	if (raw_path_possible(f) && app_accepts) {
		return CameraPath::Raw;
	}
	return f.rectifiable ? CameraPath::Rectified : CameraPath::Unusable;
}

} // namespace dxrcam
