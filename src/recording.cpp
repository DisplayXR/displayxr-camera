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
