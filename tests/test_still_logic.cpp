// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Still decisions: the GPU job is never read back unless the GPU finished it,
// an unsubmitted frame records it again (review #1); runtime still requests
// are released once, on their own stream (#13); a still that cannot be used
// falls back to the stream frame (#10).
#include "check.h"
#include "still_logic.h"

using namespace dxrcam;
using S = GpuJobGate::State;

int
main()
{
	std::printf("review #1: GPU job gate\n");
	{
		GpuJobGate g;
		CHECK(g.post() && !g.post());
		CHECK(g.begin_record() && g.state() == S::InFlight);
		CHECK(!g.gpu_done() && !g.readable()); // a recorded job the GPU never ran is NOT done
		g.submitted(false);                     // render_and_submit did not submit
		CHECK(g.state() == S::Ready);           // ... so it is recorded again
		CHECK(g.begin_record());
		g.submitted(true);
		CHECK(!g.cancel());                     // submitted: wait for it, never abandon
		CHECK(g.gpu_done() && g.readable());
	}
	{
		GpuJobGate g; // the app left the foreground: no frame records it
		g.post();
		CHECK(g.cancel() && g.state() == S::Cancelled && !g.readable());
		CHECK(!g.begin_record()); // a late frame does not record a cancelled job
	}
	{
		GpuJobGate g; // recorded, then the frame was dropped, then the worker gives up
		g.post();
		g.begin_record();
		g.submitted(false);
		CHECK(g.cancel() && !g.readable());
	}

	std::printf("review #13: still requests released exactly once, on their stream\n");
	{
		StillRequests r;
		r.requested(7, 100);
		CHECK(r.on_ready(7, 200) == StillRequests::OnReady::Ignore); // another stream's id 7
		CHECK(r.on_ready(7, 100) == StillRequests::OnReady::Acquire && r.stream() == 100);
		CHECK(r.generation() == 0);
		r.requested(8, 300, 42); // review 2 #4: the generation of the stream it was REQUESTED on
		CHECK(r.generation() == 42 && r.stream() == 300);
		r.done();
		CHECK(!r.outstanding());
	}
	{
		StillRequests r;
		r.requested(9, 100);
		uint64_t id = 0, st = 0;
		CHECK(r.cancel(&id, &st) && id == 9 && st == 100); // released now, once
		CHECK(!r.cancel(&id, &st));                        // never twice
		CHECK(r.on_ready(9, 100) == StillRequests::OnReady::Ignore); // the late ready: not released again
		CHECK(!r.on_failed(9, 100));
		r.requested(10, 100);
		CHECK(r.on_failed(10, 100) && !r.outstanding());
	}

	std::printf("review #10: which pixels a still is made from\n");
	{
		StillChoice c = choose_still_source(true, true, true, true, "");
		CHECK(c.source == StillSource::FullResolution && c.why.empty());
		c = choose_still_source(true, true, false, true, ""); // rectification / allocation failed
		CHECK(c.source == StillSource::StreamFrame && c.why.find("rectified") != std::string::npos);
		c = choose_still_source(true, false, true, true, "");
		CHECK(c.source == StillSource::StreamFrame && c.why.find("another stream") != std::string::npos);
		c = choose_still_source(false, false, false, true, "the runtime reported the still failed");
		CHECK(c.source == StillSource::StreamFrame && c.why == "the runtime reported the still failed");
		c = choose_still_source(false, false, false, false, "x");
		CHECK(c.source == StillSource::None);
	}
	std::printf("2026-11-28: the still is waited for while the runtime takes it\n");
	{
		const int64_t s = 1000000000LL;
		// The dark-scene still (6.44 s) and well past it: still waiting, in front.
		CHECK(still_wait_verdict(0, false) == StillWait::Wait);
		CHECK(still_wait_verdict(6 * s, false) == StillWait::Wait);
		CHECK(still_wait_verdict(6440000000LL, false) == StillWait::Wait);
		CHECK(still_wait_verdict(19 * s, false) == StillWait::Wait);
		// The safety net for a runtime that never answers.
		CHECK(still_wait_verdict(kStillMaxWaitNs, false) == StillWait::RuntimeSilent);
		CHECK(kStillMaxWaitNs >= 3 * 6440000000LL);
		// The tear-down ends it at once.
		CHECK(still_wait_verdict(0, true) == StillWait::TearingDown);
		CHECK(still_wait_verdict(3 * s, true) == StillWait::TearingDown);
		CHECK(std::string(still_wait_why(StillWait::TearingDown)) == "the app is closing");
		CHECK(std::string(still_wait_why(StillWait::RuntimeSilent)).find("20 s") != std::string::npos);
		// The notice: not for a fast still, then for as long as it waits.
		CHECK(!still_wait_notice(true, 100000000LL));
		CHECK(still_wait_notice(true, kStillNoticeAfterNs));
		CHECK(still_wait_notice(true, 6 * s));
		CHECK(!still_wait_notice(false, 6 * s));
	}
	return CHECK_DONE();
}
