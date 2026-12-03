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
	CHECK(c.short_steps() == 0); // one missed frame now and then: no short step
	// A loop that keeps missing frames (the rear camera's first seconds, a busy
	// device): the clip makes up lost time with short steps instead of giving
	// half of what the loop saw.
	{
		// Loop steps of 1, 2, 2, 2, 3 camera frames, over and over: 30 seen a second.
		static const int steps[] = {1, 2, 2, 2, 3};
		ClipCadence a;
		a.start(30);
		int taken = 0, seen = 0, shorts = 0, longs = 0;
		int64_t t = 1000000000LL, last = 0;
		for (int i = 0; i < 1500; i++) {
			t += steps[i % 5] * 16949153LL;
			seen++;
			if (a.take(t)) {
				if (last != 0 && t - last < 20000000) {
					shorts++;
				}
				if (last != 0 && t - last > 60000000) {
					longs++;
				}
				last = t;
				taken++;
			}
		}
		// The rule without the count took 1200 of these 1500 (24 a second); now
		// more, with the 17 ms steps it had refused, and never above the clip's rate.
		const double fps = taken / ((t - 1000000000LL) / 1e9);
		CHECK(taken > 1350);
		CHECK(fps <= 30.5);
		CHECK(shorts > 0 && (uint64_t)shorts == a.short_steps());
		CHECK(longs == 0);
	}
	{
		// A stall of 200 ms, then the stream at 59: two short steps at most, then every second frame.
		ClipCadence a;
		a.start(30);
		int64_t t = 1000000000LL;
		for (int i = 0; i < 60; i++, t += 16949153LL) {
			a.take(t);
		}
		t += 200000000LL;
		int taken = 0;
		for (int i = 0; i < 59; i++, t += 16949153LL) {
			taken += a.take(t) ? 1 : 0;
		}
		CHECK(a.short_steps() >= 1 && a.short_steps() <= 2);
		CHECK(taken >= 30 && taken <= 32);
	}
	{
		// A clip never runs above its rate on a stream that is on time, whatever came before.
		ClipCadence a;
		a.start(30);
		int64_t t = 1000000000LL;
		a.take(t);
		t += 500000000LL; // a long stall
		a.take(t);
		int taken = 0;
		for (int i = 0; i < 590; i++) {
			t += 16949153LL;
			taken += a.take(t) ? 1 : 0;
		}
		CHECK(taken <= 298);
	}
	// A capture time that goes back (another clock, a restart): taken, the count dropped.
	c.start(30);
	CHECK(c.take(2000000000LL));
	CHECK(c.take(1000000000LL));
	CHECK(!c.take(1010000000LL));
	// Every frame when no clip rate is set.
	c.start(0);
	CHECK(count(c, 59.0, 590, 0, &mx) == 590);
	// start() forgets the last clip.
	c.start(30);
	CHECK(c.take(5));
	return CHECK_DONE();
}
