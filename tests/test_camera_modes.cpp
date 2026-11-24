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

void
test_rear_pair()
{
	// The tablet's rear pair as the plug-in lists it: a 16:9 default, 4:3
	// stream modes with unknown rates (0), 16:9 ones, and a 12 MP still.
	std::vector<ModeDesc> m = {
	    M(1280, 720, 29.8f, true, true, true), M(1280, 960, 0, false, true, true),
	    M(1920, 1080, 0, false, true, true),   M(1920, 1440, 0, false, true, true),
	    M(2560, 1920, 0, false, true, true),   M(3264, 2448, 0, false, true, true),
	    M(4208, 3120, 0, false, false, true),
	};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.found);
	CHECK(c.mode.w == 1920 && c.mode.h == 1440);
	CHECK(c.chain);
	// Order does not matter.
	std::vector<ModeDesc> r(m.rbegin(), m.rend());
	c = choose_stream_mode(r);
	CHECK(c.mode.w == 1920 && c.mode.h == 1440);
}

void
test_front_pair()
{
	// Two modes, no controls: the 4:3 one.
	std::vector<ModeDesc> m = {M(1280, 720, 30, true, true, false), M(1280, 960, 0, false, true, false)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.mode.w == 1280 && c.mode.h == 960);
	CHECK(c.chain);
}

void
test_aspect_rule()
{
	// 16:10 itself qualifies; 16:9 does not when a taller mode exists.
	std::vector<ModeDesc> m = {M(1920, 1080, 30, true, true, false), M(1920, 1200, 30, false, true, false)};
	CHECK(choose_stream_mode(m).mode.h == 1200);
	// Only 16:9 modes: the largest <= 1920.
	m = {M(1280, 720, 30, true, true, false), M(1920, 1080, 30, false, true, false),
	     M(3840, 2160, 30, false, true, false)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.mode.w == 1920 && c.mode.h == 1080);
	// The default itself is chosen without chaining.
	m = {M(1280, 960, 30, true, true, false), M(640, 480, 30, false, true, false)};
	c = choose_stream_mode(m);
	CHECK(c.mode.w == 1280 && !c.chain);
}

void
test_rates()
{
	// A known rate below 24 Hz is out; 0 (unknown) is in.
	std::vector<ModeDesc> m = {M(1280, 960, 29.8f, true, true, false), M(1920, 1440, 15.0f, false, true, false),
	                           M(1600, 1200, 0.0f, false, true, false)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.mode.w == 1600 && c.mode.h == 1200);
	// Same size twice: the one with the known higher rate.
	m = {M(1920, 1440, 0.0f, false, true, false), M(1920, 1440, 29.8f, false, true, false)};
	CHECK(choose_stream_mode(m).mode.max_rate > 29);
}

void
test_fallbacks()
{
	// Nothing <= 1920: the narrowest.
	std::vector<ModeDesc> m = {M(4000, 3000, 30, true, true, false), M(2560, 1920, 30, false, true, false)};
	ModeChoice c = choose_stream_mode(m);
	CHECK(c.mode.w == 2560);
	// Still-only modes are never streamed; none left = the default (not found).
	m = {M(4208, 3120, 0, false, false, true)};
	c = choose_stream_mode(m);
	CHECK(!c.found);
	CHECK(!choose_stream_mode({}).found);
	// Zero sizes are ignored.
	m = {M(0, 0, 30, false, true, false), M(1280, 720, 30, true, true, false)};
	CHECK(choose_stream_mode(m).mode.w == 1280);
	CHECK(describe(M(1920, 1440, 0, false, true, true)) == "1920x1440 per eye rate ? STREAM STILL");
}

} // namespace

int
main()
{
	test_rear_pair();
	test_front_pair();
	test_aspect_rule();
	test_rates();
	test_fallbacks();
	return CHECK_DONE();
}
