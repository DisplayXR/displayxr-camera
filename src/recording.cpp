// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Recording timing, see recording.h.
 */

#include "recording.h"

#include <climits>

namespace dxrcam {

void
RecordingTimeline::start(int64_t now_ns)
{
	started_ = true;
	paused_ = false;
	start_ns_ = now_ns;
	pauses_.clear();
}

void
RecordingTimeline::pause(int64_t now_ns)
{
	if (!started_ || paused_) {
		return;
	}
	paused_ = true;
	pauses_.push_back({now_ns, INT64_MAX});
}

void
RecordingTimeline::resume(int64_t now_ns)
{
	if (!started_ || !paused_) {
		return;
	}
	paused_ = false;
	pauses_.back().to = now_ns < pauses_.back().from ? pauses_.back().from : now_ns;
}

int64_t
RecordingTimeline::paused_total_ns() const
{
	int64_t t = 0;
	for (const Pause &p : pauses_) {
		if (p.to != INT64_MAX) {
			t += p.to - p.from;
		}
	}
	return t;
}

double
RecordingTimeline::elapsed_s(int64_t now_ns) const
{
	if (!started_) {
		return 0;
	}
	int64_t end = now_ns;
	if (paused_) {
		end = pauses_.back().from;
	}
	const int64_t e = end - start_ns_ - paused_total_ns();
	return e > 0 ? (double)e / 1e9 : 0.0;
}

bool
RecordingTimeline::media_ns(int64_t t, int64_t *media) const
{
	if (!started_ || t < start_ns_) {
		return false;
	}
	int64_t cut = 0;
	for (const Pause &p : pauses_) {
		if (t >= p.from && t < p.to) {
			return false; // captured while paused
		}
		if (t >= p.to) {
			cut += p.to - p.from;
		}
	}
	*media = t - cut;
	return true;
}

bool
FrameMetaQueue::push(int64_t pts_us, const dxrmedia::FrameMeta &m)
{
	if (have_last_ && pts_us <= last_pts_) {
		return false;
	}
	have_last_ = true;
	last_pts_ = pts_us;
	q_.push_back({pts_us, m});
	while (q_.size() > 256) { // an encoder that never answers: bounded
		q_.pop_front();
		dropped_++;
	}
	return true;
}

dxrmedia::FrameMeta
FrameMetaQueue::take(int64_t pts_us, bool *matched)
{
	while (!q_.empty() && q_.front().pts_us < pts_us - tol_) {
		q_.pop_front();
		dropped_++;
	}
	if (!q_.empty() && q_.front().pts_us <= pts_us + tol_) {
		dxrmedia::FrameMeta m = q_.front().m;
		q_.pop_front();
		*matched = true;
		return m;
	}
	*matched = false;
	unmatched_++;
	return dxrmedia::FrameMeta();
}

bool
RecorderStateMachine::start()
{
	if (s_ != State::Idle) {
		return false;
	}
	s_ = State::Starting;
	cancel_ = false;
	return true;
}

RecorderStateMachine::Stop
RecorderStateMachine::stop()
{
	switch (s_) {
	case State::Starting:
		if (cancel_) {
			return Stop::Ignored;
		}
		cancel_ = true;
		return Stop::CancelStart;
	case State::Recording:
	case State::Paused: s_ = State::Finishing; return Stop::Finish;
	default: return Stop::Ignored;
	}
}

bool
RecorderStateMachine::abort_if_cancelled()
{
	if (s_ == State::Starting && cancel_) {
		s_ = State::Idle;
		cancel_ = false;
		return true;
	}
	return false;
}

RecorderStateMachine::Ready
RecorderStateMachine::setup_done(bool ok)
{
	if (s_ != State::Starting) {
		return Ready::Abort;
	}
	if (!ok) {
		s_ = State::Idle;
		cancel_ = false;
		return Ready::Abort;
	}
	if (cancel_) {
		s_ = State::Finishing; // the encoders run: finish what (little) there is
		cancel_ = false;
		return Ready::Finish;
	}
	s_ = State::Recording;
	return Ready::Run;
}

bool
RecorderStateMachine::pause()
{
	if (s_ != State::Recording) {
		return false;
	}
	s_ = State::Paused;
	return true;
}

bool
RecorderStateMachine::resume()
{
	if (s_ != State::Paused) {
		return false;
	}
	s_ = State::Recording;
	return true;
}

void
RecorderStateMachine::finished()
{
	if (s_ == State::Finishing) {
		s_ = State::Idle;
	}
}

MuxerNext
muxer_after_start(bool start_ok, bool had_metadata_track, bool is_retry)
{
	if (start_ok) {
		return MuxerNext::Started;
	}
	return had_metadata_track && !is_retry ? MuxerNext::RetryWithoutMetadata : MuxerNext::Failed;
}

void
AudioPreroll::push(AudioChunk c)
{
	q_.push_back(std::move(c));
}

std::vector<std::pair<int64_t, AudioChunk>>
AudioPreroll::take(const RecordingTimeline &t)
{
	std::vector<std::pair<int64_t, AudioChunk>> out;
	if (!t.started()) {
		while (!q_.empty() && q_.back().capture_ns - q_.front().capture_ns > hold_) {
			q_.pop_front();
		}
		return out;
	}
	for (AudioChunk &c : q_) {
		int64_t media = 0;
		if (t.media_ns(c.capture_ns, &media)) {
			out.emplace_back(media, std::move(c));
		}
	}
	q_.clear();
	return out;
}

bool
AudioClock::anchor(int64_t frame_pos, int64_t time_ns, int32_t rate)
{
	if (anchored_ || rate <= 0) {
		return false;
	}
	anchored_ = true;
	pos_ = frame_pos;
	t_ = time_ns;
	rate_ = rate;
	return true;
}

int64_t
AudioClock::time_of(int64_t frame_index) const
{
	return audio_frame_time_ns(pos_, t_, frame_index, rate_);
}

bool
EncoderBudget::can_submit(int64_t now)
{
	if (n_ < max_) {
		return true;
	}
	if (now - progress_ns_ >= stale_) {
		// Full and nothing came out for a while: inputs the encoder dropped or
		// presents that never reached it. Start counting again.
		n_ = 0;
		progress_ns_ = now;
		resyncs_++;
		return true;
	}
	return false;
}

void
EncoderBudget::on_presented(bool ok, int64_t now)
{
	if (!ok) {
		return; // never reached the encoder: nothing to wait for
	}
	if (n_ == 0) {
		progress_ns_ = now;
	}
	n_++;
}

void
EncoderBudget::on_output(int64_t now)
{
	if (n_ > 0) {
		n_--;
	}
	progress_ns_ = now;
}

DequeueKind
classify_dequeue(long r)
{
	if (r >= 0) {
		return DequeueKind::Buffer;
	}
	switch (r) {
	case -1: return DequeueKind::TryAgain;
	case -2: return DequeueKind::FormatChanged;
	case -3: return DequeueKind::BuffersChanged;
	default: return DequeueKind::Error;
	}
}

ClipGuard::Action
ClipGuard::on_frame(bool valid, uint64_t generation, int64_t now)
{
	if (stop_) {
		return Action::Stop;
	}
	if (!valid) {
		return Action::Skip;
	}
	if (generation != gen_) {
		stop_ = true; // another stream: the clip ends at its last good frame
		return Action::Stop;
	}
	last_ok_ns_ = now;
	return Action::Record;
}

bool
ClipGuard::on_tick(bool streaming, int64_t now)
{
	if (streaming) {
		if (!stop_ && now - last_ok_ns_ > gap_ * 4) {
			stop_ = true; // streaming, but none of this clip's frames for long: another stream
		}
		return stop_;
	}
	if (!stop_ && now - last_ok_ns_ > gap_) {
		stop_ = true;
	}
	return stop_;
}

void
mono_to_stereo(const int16_t *in, size_t frames, int16_t *out)
{
	// Backwards, so it also works in place (out == in, room for 2 x frames).
	for (size_t i = frames; i-- > 0;) {
		const int16_t s = in[i];
		out[2 * i] = s;
		out[2 * i + 1] = s;
	}
}

int64_t
audio_frame_time_ns(int64_t ref_frame, int64_t ref_time_ns, int64_t frame_index, int32_t rate)
{
	if (rate <= 0) {
		return ref_time_ns;
	}
	const int64_t df = frame_index - ref_frame;
	return ref_time_ns + df * 1000000000LL / rate;
}

} // namespace dxrcam
