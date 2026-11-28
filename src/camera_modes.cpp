// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Stream mode choice, see camera_modes.h.
 */

#include "camera_modes.h"

#include <algorithm>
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

bool
same_field_of_view(uint32_t aw, uint32_t ah, uint32_t bw, uint32_t bh)
{
	if (aw == 0 || ah == 0 || bw == 0 || bh == 0) {
		return false;
	}
	// aw / ah == bw / bh within 0.5 %: |aw*bh - bw*ah| <= 0.005 * bw*ah.
	const double x = (double)aw * bh, y = (double)bw * ah;
	return (x > y ? x - y : y - x) <= 0.005 * (x > y ? x : y);
}

ModeChoice
choose_smooth_mode(const std::vector<ModeDesc> &modes)
{
	ModeChoice c;
	const ModeChoice full = choose_stream_mode(modes);
	if (!full.found) {
		c.why = "no STREAM mode: no Smooth";
		return c;
	}
	const ModeDesc *pick = nullptr;
	for (const ModeDesc &m : modes) {
		if (!m.stream || area(m) >= area(full.mode) || !same_field_of_view(m, full.mode)) {
			continue; // not smaller, or a crop
		}
		if (pick == nullptr || better(m, *pick)) {
			pick = &m;
		}
	}
	if (pick == nullptr) {
		c.why = "no smaller STREAM mode of the full field of view: no Smooth";
		return c;
	}
	c.found = true;
	c.mode = *pick;
	c.chain = !pick->is_default;
	c.why = "Smooth: the next smaller STREAM mode of the full field of view: " + describe(*pick);
	return c;
}

ModeChoice
choose_stream_mode(const std::vector<ModeDesc> &modes, StreamSize size)
{
	if (size == StreamSize::Smooth) {
		ModeChoice c = choose_smooth_mode(modes);
		if (c.found) {
			return c;
		}
	}
	return choose_stream_mode(modes);
}

ModeChoice
choose_still_mode(const std::vector<ModeDesc> &modes, const ModeDesc &stream)
{
	ModeChoice c;
	const ModeDesc *pick = nullptr;
	for (const ModeDesc &m : modes) {
		if (!m.still || area(m) <= area(stream) || !same_field_of_view(m, stream)) {
			continue; // not larger than the stream frame, or a crop of it
		}
		if (pick == nullptr || area(m) > area(*pick)) {
			pick = &m;
		}
	}
	if (pick == nullptr) {
		c.why = "no STILL mode larger than the stream with its field of view: Fast photos only";
		return c;
	}
	c.found = true;
	c.mode = *pick;
	c.why = "Full photo: " + describe(*pick);
	return c;
}

std::vector<ModeDesc>
rank_stream_modes(const std::vector<ModeDesc> &modes,
                  const std::vector<ModeDesc> &refused,
                  const ModeDesc &default_mode,
                  StreamSize size)
{
	auto same = [](const ModeDesc &a, const ModeDesc &b) { return a.w == b.w && a.h == b.h; };
	ModeDesc d = default_mode;
	d.is_default = true;
	d.stream = true;
	// The reference field of view and the target, over every listed mode plus
	// the default (a refused mode still defines what "full" is).
	std::vector<ModeDesc> all;
	for (const ModeDesc &m : modes) {
		if (!m.is_default && !same(m, d)) {
			all.push_back(m);
		}
	}
	all.push_back(d);
	const ModeChoice full = choose_stream_mode(all);
	const ModeChoice target = choose_stream_mode(all, size);
	std::vector<ModeDesc> ranked;
	if (full.found && target.found) {
		std::vector<ModeDesc> lower, higher;
		for (const ModeDesc &m : all) {
			// The default comes last, below; a crop never.
			bool out = m.is_default || !m.stream || m.w == 0 || m.h == 0 || !same_field_of_view(m, full.mode);
			for (const ModeDesc &r : refused) {
				out = out || same(m, r);
			}
			if (out) {
				continue;
			}
			(area(m) <= area(target.mode) ? lower : higher).push_back(m);
		}
		std::sort(lower.begin(), lower.end(), [](const ModeDesc &a, const ModeDesc &b) { return better(a, b); });
		std::sort(higher.begin(), higher.end(), [](const ModeDesc &a, const ModeDesc &b) { return better(b, a); });
		ranked.insert(ranked.end(), lower.begin(), lower.end());
		ranked.insert(ranked.end(), higher.begin(), higher.end());
	}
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
