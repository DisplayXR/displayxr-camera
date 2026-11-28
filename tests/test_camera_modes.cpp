// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The stream mode choice (src/camera_modes.h).

#include "camera_modes.h"
#include "check.h"

using namespace dxrcam;

namespace {

ModeDesc
M(uint32_t w, uint32_t h, float rate, bool def, bool stream, bool still)
{
	ModeDesc m;
	m.w = w;
	m.h = h;
	m.max_rate = rate;
	m.is_default = def;
	m.stream = stream;
	m.still = still;
	return m;
}

// The tablet's rear pair as the runtime lists it (NP02J, spec v8, 2026-11-28).
std::vector<ModeDesc>
tablet_rear(float rate_1440, float rate_960)
{
	return {M(1280, 720, 0, true, true, true), M(1280, 960, rate_960, false, true, true),
	        M(1920, 1080, 0, false, true, false), M(1920, 1440, rate_1440, false, true, false),
	        M(4096, 3072, 0, false, false, true)};
}

void
test_rear_pair()
{
	// Always 1920x1440, whatever 1920x1440 or 1280x960 measured: unknown, a
	// full 29.8, the low-light 19.65 / 17.88 the tablet measured, 5 Hz.
	const float r1440[] = {0.0f, 29.8f, 24.0f, 19.65f, 17.88f, 5.0f};
	const float r960[] = {0.0f, 26.29f, 29.8f};
	for (float a : r1440) {
		for (float b : r960) {
			ModeChoice c = choose_stream_mode(tablet_rear(a, b));
			CHECK(c.found);
			CHECK(c.mode.w == 1920 && c.mode.h == 1440);
			CHECK(c.chain);
			std::vector<ModeDesc> r = rank_stream_modes(tablet_rear(a, b), {}, M(1280, 720, 0, true, true, true));
			CHECK(r.front().w == 1920 && r.front().h == 1440);
		}
	}
	// Order does not matter.
	std::vector<ModeDesc> m = tablet_rear(17.88f, 26.29f);
	std::vector<ModeDesc> r(m.rbegin(), m.rend());
	CHECK(choose_stream_mode(r).mode.h == 1440);
	// A STILL-only mode is never streamed, however large.
	CHECK(choose_stream_mode(m).mode.w != 4096);
}

void
test_front_pair()
{
	// The tablet's front pair: the 4:3 one, also when it measured slow.
	std::vector<ModeDesc> m = {M(1280, 720, 30, true, true, true), M(1280, 960, 0, false, true, true)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.mode.w == 1280 && c.mode.h == 960);
	CHECK(c.chain);
	m[1].max_rate = 12.0f;
	CHECK(choose_stream_mode(m).mode.h == 960);
	// The default itself is chosen without chaining when it is the largest.
	m = {M(1280, 960, 30, true, true, false), M(640, 480, 30, false, true, false)};
	c = choose_stream_mode(m);
	CHECK(c.mode.w == 1280 && !c.chain);
}

void
test_largest_always()
{
	// No width budget: a wider STREAM mode wins.
	std::vector<ModeDesc> m = {M(1280, 720, 30, true, true, false), M(1920, 1080, 30, false, true, false),
	                           M(3840, 2160, 30, false, true, false)};
	CHECK(choose_stream_mode(m).mode.w == 3840);
	// By area, not width: 1920x1440 beats 2560x1000.
	m = {M(2560, 1000, 30, false, true, false), M(1920, 1440, 30, false, true, false)};
	CHECK(choose_stream_mode(m).mode.h == 1440);
	// Same size twice: the one with the known higher rate.
	m = {M(1920, 1440, 0.0f, false, true, false), M(1920, 1440, 29.8f, false, true, false)};
	CHECK(choose_stream_mode(m).mode.max_rate > 29);
}

void
test_fallbacks()
{
	// Still-only modes are never streamed; none left = the default (not found).
	std::vector<ModeDesc> m = {M(4208, 3120, 0, false, false, true)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(!c.found);
	CHECK(!choose_stream_mode({}).found);
	// Zero sizes are ignored.
	m = {M(0, 0, 30, false, true, false), M(1280, 720, 30, true, true, false)};
	CHECK(choose_stream_mode(m).mode.w == 1280);
	CHECK(describe(M(1920, 1440, 0, false, true, true)) == "1920x1440 per eye rate ? STREAM STILL");
}

void
test_ranking()
{
	const ModeDesc def = M(1280, 720, 29.8f, true, true, true);
	std::vector<ModeDesc> m = tablet_rear(17.88f, 0);
	m[0] = def;
	std::vector<ModeDesc> r = rank_stream_modes(m, {}, def);
	// Largest first, the default last: 1920x1440, 1920x1080, 1280x960, 1280x720.
	CHECK(r.size() == 4);
	CHECK(r[0].w == 1920 && r[0].h == 1440);
	CHECK(r[1].w == 1920 && r[1].h == 1080);
	CHECK(r[2].w == 1280 && r[2].h == 960);
	CHECK(r.back().is_default && r.back().w == 1280 && r.back().h == 720);
	// A mode that cannot be opened is skipped: the next largest; the default stays last.
	r = rank_stream_modes(m, {M(1920, 1440, 0, false, true, true)}, def);
	CHECK(r.front().w == 1920 && r.front().h == 1080);
	CHECK(r.back().is_default);
	// Everything refused: the default alone.
	r = rank_stream_modes(m, {M(1920, 1440, 0, false, true, true), M(1280, 960, 0, false, true, true),
	                          M(1920, 1080, 0, false, true, true)},
	                      def);
	CHECK(r.size() == 1 && r[0].is_default);
	// No modes listed (a v7-like camera): the default alone.
	r = rank_stream_modes({}, {}, def);
	CHECK(r.size() == 1 && r[0].w == 1280);
	// No mode is ever listed twice.
	r = rank_stream_modes(m, {}, def);
	for (size_t i = 0; i < r.size(); i++) {
		for (size_t j = i + 1; j < r.size(); j++) {
			CHECK(!(r[i].w == r[j].w && r[i].h == r[j].h));
		}
	}
}

void
test_camera_path()
{
	PathFacts f;
	f.v8 = true;
	f.calibrated = true;
	f.rectifiable = true;
	CHECK(raw_path_possible(f));
	CHECK(choose_camera_path(f, true) == CameraPath::Raw);
	CHECK(choose_camera_path(f, false) == CameraPath::Rectified);
	// The reviewer's case: the app's rectifier refuses (a vertical pair) and
	// the runtime cannot rectify it either: NOT shown (it would be RAW).
	f.rectifiable = false;
	CHECK(choose_camera_path(f, false) == CameraPath::Unusable);
	CHECK(choose_camera_path(f, true) == CameraPath::Raw);
	// v7 runtime: only the runtime's rectification counts.
	PathFacts v7;
	v7.calibrated = true;
	v7.rectifiable = true;
	CHECK(!raw_path_possible(v7));
	CHECK(choose_camera_path(v7, true) == CameraPath::Rectified);
	v7.rectifiable = false;
	CHECK(choose_camera_path(v7, true) == CameraPath::Unusable);
	// Natively rectified / forced: never RAW.
	f.natively_rectified = true;
	f.rectifiable = true;
	CHECK(!raw_path_possible(f) && choose_camera_path(f, true) == CameraPath::Rectified);
	f.natively_rectified = false;
	f.force_rectified = true;
	CHECK(choose_camera_path(f, true) == CameraPath::Rectified);
	// Frames: RAW without its rectification is never shown.
	CHECK(frame_displayable(false, false));
	CHECK(frame_displayable(true, true));
	CHECK(!frame_displayable(true, false));
}

} // namespace

int
main()
{
	test_ranking();
	test_camera_path();
	test_rear_pair();
	test_front_pair();
	test_largest_always();
	test_fallbacks();
	return CHECK_DONE();
}
