// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Which camera frames a clip takes (src/clip_cadence.h).
#include "check.h"
#include "clip_cadence.h"

using namespace dxrcam;

static int
count(ClipCadence &c, double src_fps, int frames, int skip_every, int64_t *max_step)
{
	int n = 0;
	int64_t last = 0;
	*max_step = 0;
	for (int i = 0; i < frames; i++) {
		if (skip_every > 0 && i % skip_every == skip_every - 1) {
			continue; // a frame the loop never saw
		}
		const int64_t t = 1000000000LL + (int64_t)(i * 1e9 / src_fps);
		if (c.take(t)) {
			if (last != 0 && t - last > *max_step) {
				*max_step = t - last;
			}
			last = t;
			n++;
		}
	}
	return n;
}

int
main()
{
	ClipCadence c;
	int64_t mx = 0;
	// 59 and 60 a second into a 30 clip: every second frame, evenly.
	c.start(30);
	CHECK(count(c, 59.0, 590, 0, &mx) == 295);
	CHECK(mx < 34000000);
	c.start(30);
	CHECK(count(c, 60.0, 600, 0, &mx) == 300);
	CHECK(mx < 34000000);
	// A stream at 30 (the full-array mode): every frame.
	c.start(30);
	CHECK(count(c, 30.0, 300, 0, &mx) == 300);
	// A missed frame costs one longer step (51 ms), never a 17 ms one.
	c.start(30);
	const int n = count(c, 59.0, 590, 25, &mx);
	CHECK(n >= 280 && n <= 295);
	CHECK(mx < 52000000);
	// Every frame when no clip rate is set.
	c.start(0);
	CHECK(count(c, 59.0, 590, 0, &mx) == 590);
	// start() forgets the last clip.
	c.start(30);
	CHECK(c.take(5));
	return CHECK_DONE();
}
