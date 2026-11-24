// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Recording timing: pauses cut out of media time and the timer, metadata
// samples matched to the encoder's output frames (drops, gaps), audio helpers.
#include "check.h"
#include "recording.h"

#include <vector>

using namespace dxrcam;

static const int64_t MS = 1000000;

static void
test_timeline()
{
	std::printf("timeline: start, pause, resume\n");
	RecordingTimeline t;
	int64_t m = 0;
	CHECK(!t.media_ns(5 * MS, &m));
	CHECK(t.elapsed_s(5 * MS) == 0);
	t.start(1000 * MS);
	CHECK(!t.media_ns(999 * MS, &m)); // captured before the start
	CHECK(t.media_ns(1500 * MS, &m) && m == 1500 * MS);
	CHECK_NEAR(t.elapsed_s(3000 * MS), 2.0, 1e-9);
	t.pause(3000 * MS);
	t.pause(3100 * MS); // ignored
	CHECK(t.paused());
	CHECK_NEAR(t.elapsed_s(9000 * MS), 2.0, 1e-9); // frozen while paused
	CHECK(!t.media_ns(4000 * MS, &m));
	t.resume(5000 * MS);
	CHECK(!t.paused());
	CHECK_NEAR(t.elapsed_s(6000 * MS), 3.0, 1e-9);
	CHECK(t.media_ns(5000 * MS, &m) && m == 3000 * MS); // the pause is cut out
	CHECK(t.media_ns(2999 * MS, &m) && m == 2999 * MS);
	CHECK(t.paused_total_ns() == 2000 * MS);
	t.pause(7000 * MS);
	t.resume(7500 * MS);
	CHECK(t.media_ns(8000 * MS, &m) && m == 5500 * MS);
	CHECK_NEAR(t.elapsed_s(8000 * MS), 4.5, 1e-9); // 7 s since the start, 2.5 s paused
	// Media times stay increasing across a pause.
	int64_t a, b;
	CHECK(t.media_ns(2990 * MS, &a) && t.media_ns(5010 * MS, &b) && b > a);
}

static dxrmedia::FrameMeta
meta(float c)
{
	dxrmedia::FrameMeta m;
	m.convergenceValid = true;
	m.convergence = c;
	return m;
}

static void
test_queue()
{
	std::printf("metadata queue: one sample per encoded frame, by timestamp\n");
	FrameMetaQueue q(12000);
	const int64_t T = 33333;
	for (int i = 0; i < 10; i++) {
		CHECK(q.push(1000000 + i * T, meta(0.01f * i)));
	}
	CHECK(!q.push(1000000 + 9 * T, meta(1))); // not after the previous one
	bool ok = false;
	dxrmedia::FrameMeta m = q.take(1000000, &ok);
	CHECK(ok && m.convergence == 0.0f);
	// The encoder dropped frames 1 and 2.
	m = q.take(1000000 + 3 * T, &ok);
	CHECK(ok && std::fabs(m.convergence - 0.03f) < 1e-7);
	CHECK(q.dropped() == 2);
	// An output a little off its input time (rounding to us) still matches.
	m = q.take(1000000 + 4 * T + 3, &ok);
	CHECK(ok && std::fabs(m.convergence - 0.04f) < 1e-7);
	// An output with no input near it: an empty sample (all validity bits clear).
	m = q.take(1000000 + 4 * T + 20000, &ok);
	CHECK(!ok && !m.convergenceValid && q.unmatched() == 1);
	m = q.take(1000000 + 5 * T, &ok);
	CHECK(ok && std::fabs(m.convergence - 0.05f) < 1e-7);
	CHECK(q.size() == 4);
	// Bounded.
	FrameMetaQueue big;
	for (int i = 0; i < 400; i++) {
		big.push(i * T, meta(0));
	}
	CHECK(big.size() == 256 && big.dropped() == 144);
}

static void
test_audio()
{
	std::printf("audio: mono -> stereo in place, frame times\n");
	std::vector<int16_t> buf = {1, -2, 3, 0, 0, 0};
	mono_to_stereo(buf.data(), 3, buf.data());
	CHECK(buf == (std::vector<int16_t>{1, 1, -2, -2, 3, 3}));
	CHECK(audio_frame_time_ns(48000, 5 * 1000000000LL, 96000, 48000) == 6 * 1000000000LL);
	CHECK(audio_frame_time_ns(48000, 5 * 1000000000LL, 47520, 48000) == 5 * 1000000000LL - 10 * MS);
	CHECK(audio_frame_time_ns(0, 7, 100, 0) == 7);
}

int
main()
{
	test_timeline();
	test_queue();
	test_audio();
	return CHECK_DONE();
}
