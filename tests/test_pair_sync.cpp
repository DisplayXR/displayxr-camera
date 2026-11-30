// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Capture waits for the two lenses (src/pair_sync.h).
#include "check.h"
#include "pair_sync.h"

using namespace dxrcam;

int
main()
{
	const int64_t ms = 1000000, s = 1000 * ms;
	// A start: frames 8 ms apart for 0.4 s, then lined up.
	{
		PairSync p;
		CHECK(!p.settling(0)); // nothing seen: nothing to wait for
		int64_t t = 10 * s;
		uint64_t i = 1;
		for (; t < 10 * s + 400 * ms; t += 17 * ms, i++) {
			p.on_frame(1, i, t, true, -8 * ms);
			CHECK(p.settling(t));
		}
		CHECK(p.gap_ns() == -8 * ms);
		p.on_frame(1, i, t, true, 0);
		CHECK(!p.settling(t));
		// The same frame seen again changes nothing.
		p.on_frame(1, i, t + ms, true, 9 * ms);
		CHECK(!p.settling(t + ms));
	}
	// Frames without per-eye times, and gaps inside the bound: in step.
	{
		PairSync p;
		p.on_frame(1, 1, s, false, 40 * ms);
		CHECK(!p.settling(s));
		CHECK(p.gap_ns() == 0);
		p.on_frame(1, 2, s + ms, true, 3 * ms);
		CHECK(!p.settling(s + ms));
		p.on_frame(1, 3, s + 2 * ms, true, -3 * ms);
		CHECK(!p.settling(s + 2 * ms));
		p.on_frame(1, 4, s + 3 * ms, true, 3 * ms + 1);
		CHECK(p.settling(s + 3 * ms));
	}
	// A source that never lines up is not waited for longer than kSettleNs
	// after the stream's first frame, whatever its frames report after that.
	{
		PairSync p;
		int64_t t = s;
		uint64_t i = 1;
		for (; t < s + PairSync::kSettleNs; t += 17 * ms, i++) {
			p.on_frame(7, i, t, true, 8 * ms);
			CHECK(p.settling(t));
		}
		CHECK(!p.settling(t));
		p.on_frame(7, i++, t, true, 0);
		p.on_frame(7, i++, t + 17 * ms, true, -12 * ms);
		CHECK(!p.settling(t + 17 * ms));
	}
	// Another stream starts from nothing.
	{
		PairSync p;
		p.on_frame(1, 5, s, true, 8 * ms);
		CHECK(p.settling(s));
		p.on_frame(2, 5, s + ms, false, 0);
		CHECK(!p.settling(s + ms));
		CHECK(p.generation() == 2);
	}
	return CHECK_DONE();
}
