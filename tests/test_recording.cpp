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

static void
test_review()
{
	std::printf("review #6: audio timestamps from one anchor, never backwards\n");
	{
		AudioClock c;
		CHECK(!c.anchored());
		CHECK(c.anchor(0, 1000 * MS, 48000));
		// A later report (or the wall clock after a failed report) never moves it.
		CHECK(!c.anchor(48000, 999 * MS, 48000));
		int64_t prev = -1;
		bool mono = true;
		for (int64_t f = 0; f < 48000 * 3; f += 960) {
			const int64_t t = c.time_of(f);
			mono = mono && t > prev;
			prev = t;
		}
		CHECK(mono);
		CHECK(c.time_of(48000) == 2000 * MS);
	}
	std::printf("review #14: encoder budget: a lost present or a dropped input never blocks the clip\n");
	{
		EncoderBudget b(3, 500 * MS);
		int64_t t = 0;
		for (int i = 0; i < 3; i++) {
			CHECK(b.can_submit(t));
			b.on_presented(true, t);
			t += 33 * MS;
		}
		CHECK(!b.can_submit(t)); // 3 waiting
		b.on_output(t);
		CHECK(b.can_submit(t));
		b.on_presented(false, t); // a failed present: not counted
		CHECK(b.in_flight() == 2 && b.can_submit(t));
		b.on_presented(true, t);
		// The encoder drops these inputs: no output ever. Within 0.5 s it resyncs.
		t += 100 * MS;
		CHECK(!b.can_submit(t));
		t += 500 * MS;
		CHECK(b.can_submit(t) && b.in_flight() == 0 && b.resyncs() == 1);
	}
	std::printf("review #5: dequeue results\n");
	CHECK(classify_dequeue(0) == DequeueKind::Buffer && classify_dequeue(5) == DequeueKind::Buffer);
	CHECK(classify_dequeue(-1) == DequeueKind::TryAgain);
	CHECK(classify_dequeue(-2) == DequeueKind::FormatChanged);
	CHECK(classify_dequeue(-3) == DequeueKind::BuffersChanged);
	CHECK(classify_dequeue(-10000) == DequeueKind::Error && classify_dequeue(-4) == DequeueKind::Error);
	std::printf("review #4: a clip follows one stream\n");
	{
		ClipGuard g;
		g.start(5, 0);
		CHECK(g.on_frame(true, 5, 10 * MS) == ClipGuard::Action::Record);
		CHECK(g.on_frame(false, 0, 20 * MS) == ClipGuard::Action::Skip);
		CHECK(!g.on_tick(true, 30 * MS));
		CHECK(g.on_frame(true, 6, 40 * MS) == ClipGuard::Action::Stop); // a restart: stop at the last good frame
		CHECK(g.stopped() && g.on_frame(true, 5, 50 * MS) == ClipGuard::Action::Stop);
		ClipGuard h;
		h.start(5, 0);
		h.on_frame(true, 5, 10 * MS);
		CHECK(!h.on_tick(false, 1000 * MS));
		CHECK(h.on_tick(false, 1600 * MS)); // the camera stopped streaming for 1.5 s
	}
	std::printf("review #12: a scene cut waits for the next recorded frame\n");
	{
		SceneCutLatch l;
		l.on_render(true);  // seen on a render frame that recorded nothing
		l.on_render(false);
		CHECK(l.take() && !l.take());
	}
}

static void
test_review2()
{
	using S = RecorderStateMachine::State;
	std::printf("review 2 #1: a stop during the setup is never lost\n");
	{
		RecorderStateMachine m;
		CHECK(m.start() && m.state() == S::Starting && !m.start());
		// The window the review found: the setup checked the flag, started its
		// threads, then the stop came, then the setup reported done.
		CHECK(!m.abort_if_cancelled());                                  // checked before the threads: no stop yet
		CHECK(m.stop() == RecorderStateMachine::Stop::CancelStart);      // the stop lands now
		CHECK(m.stop() == RecorderStateMachine::Stop::Ignored);          // review 2 #6: once, not every tick
		CHECK(m.setup_done(true) == RecorderStateMachine::Ready::Finish); // -> the caller runs the finish
		CHECK(m.state() == S::Finishing);
		CHECK(m.stop() == RecorderStateMachine::Stop::Ignored && !m.start());
		m.finished();
		CHECK(m.state() == S::Idle && m.start()); // the next clip can start
	}
	{
		RecorderStateMachine m; // a stop before the threads start: abort cleanly
		m.start();
		m.stop();
		CHECK(m.abort_if_cancelled() && m.state() == S::Idle);
		CHECK(m.setup_done(true) == RecorderStateMachine::Ready::Abort);
	}
	{
		RecorderStateMachine m; // the ordinary path
		m.start();
		CHECK(m.setup_done(true) == RecorderStateMachine::Ready::Run && m.state() == S::Recording);
		CHECK(m.pause() && m.state() == S::Paused && m.resume());
		CHECK(m.stop() == RecorderStateMachine::Stop::Finish && m.stop() == RecorderStateMachine::Stop::Ignored);
		RecorderStateMachine f;
		f.start();
		CHECK(f.setup_done(false) == RecorderStateMachine::Ready::Abort && f.state() == S::Idle);
	}
	std::printf("review 2 #3: a muxer start that fails with the metadata track gets one retry without it\n");
	CHECK(muxer_after_start(true, true, false) == MuxerNext::Started);
	CHECK(muxer_after_start(false, true, false) == MuxerNext::RetryWithoutMetadata);
	CHECK(muxer_after_start(false, false, true) == MuxerNext::Failed);
	CHECK(muxer_after_start(false, true, true) == MuxerNext::Failed);  // one retry only
	CHECK(muxer_after_start(false, false, false) == MuxerNext::Failed);
}

static void
test_preroll()
{
	std::printf("device run: sound captured before the timeline starts goes in (no ~150 ms silent lead)\n");
	AudioPreroll p(1000 * MS);
	RecordingTimeline t;
	// The microphone runs from the setup; chunks of 20 ms from t = 0.
	for (int i = 0; i < 100; i++) {
		AudioChunk c;
		c.capture_ns = i * 20 * MS;
		c.mono.assign(960, (int16_t)i);
		p.push(std::move(c));
		CHECK(p.take(t).empty()); // not started: nothing yet ...
	}
	CHECK(p.held() <= 51); // ... and at most 1 s held
	// The first frame was captured at 1.85 s, rendered (timeline start) ~150 ms later.
	t.start(1850 * MS);
	const auto out = p.take(t);
	CHECK(!out.empty() && p.held() == 0);
	CHECK(out.front().second.capture_ns == 1860 * MS); // the first chunk at or after the start
	CHECK(out.front().first == 1860 * MS);
	CHECK(out.back().second.capture_ns == 1980 * MS);
	bool mono = true;
	for (size_t i = 1; i < out.size(); i++) {
		mono = mono && out[i].first > out[i - 1].first;
	}
	CHECK(mono);
	// Paused: what is captured during the pause is dropped.
	t.pause(2100 * MS);
	AudioChunk c;
	c.capture_ns = 2120 * MS;
	p.push(c);
	CHECK(p.take(t).empty() && p.held() == 0);
}

int
main()
{
	test_preroll();
	test_review2();
	test_review();
	test_timeline();
	test_queue();
	test_audio();
	return CHECK_DONE();
}
