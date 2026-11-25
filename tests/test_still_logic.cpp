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
		c = choose_still_source(false, false, false, true, "no still within 2.5 s");
		CHECK(c.source == StillSource::StreamFrame && c.why == "no still within 2.5 s");
		c = choose_still_source(false, false, false, false, "x");
		CHECK(c.source == StillSource::None);
	}
	return CHECK_DONE();
}
