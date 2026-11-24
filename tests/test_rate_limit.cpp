// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The trailing-edge rate limit (src/rate_limit.h): a fast drag never sends
// more than one value per interval, and its last value always goes out.
#include "check.h"
#include "rate_limit.h"

using namespace dxrcam;

int
main()
{
	// A 1 s drag at 60 Hz, no End phase (the system cancelled nothing; the
	// UI simply stopped changing), polled every frame.
	TrailingLimiter l(0.25);
	int sent = 0;
	float last_sent = -1, value = 0;
	double t = 0;
	for (int i = 0; i < 60; i++, t += 1.0 / 60) {
		value = (float)i;
		if (l.offer(t, false)) {
			sent++;
			last_sent = value;
		}
		if (l.due(t)) {
			sent++;
			last_sent = value;
		}
	}
	for (int i = 0; i < 30; i++, t += 1.0 / 60) { // the finger rests: polling only
		if (l.due(t)) {
			sent++;
			last_sent = value;
		}
	}
	CHECK(last_sent == 59.0f); // the final value went out (trailing edge)
	CHECK(sent >= 4 && sent <= 6); // ~1 per 250 ms
	CHECK(!l.pending());
	// An End phase sends at once, even inside the interval.
	TrailingLimiter e(0.25);
	CHECK(e.offer(0.0, false));
	CHECK(!e.offer(0.05, false));
	CHECK(e.offer(0.06, true));
	CHECK(!e.pending());
	CHECK(!e.due(1.0));
	return CHECK_DONE();
}
