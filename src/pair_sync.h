// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Are the two eyes of the camera's frames exposed together yet? A
 *         stereo source may publish frames before its two lenses are lined up
 *         (the viewfinder comes up sooner); such a frame says so through its
 *         per-eye capture times (XrStereoCameraCaptureResultDXR,
 *         EYE_CAPTURE_TIMES). A photo taken from the stream and a recording
 *         wait for the lenses; the viewfinder does not. Pure; host-tested.
 */

#pragma once

#include <cstdint>

namespace dxrcam {

class PairSync
{
public:
	//! Eyes exposed further apart than this are out of step (the source's own bound).
	static constexpr int64_t kMaxGapNs = 3000000;
	//! How long after a stream's first frame its source may still be lining
	//! the lenses up (a start and the restarts it may need). Past it, a frame
	//! out of step is the stream's steady state and is not waited for.
	static constexpr int64_t kSettleNs = 3500000000LL;

	/*!
	 * Every new camera frame. @p has_eye_times: the frame reports each eye's
	 * own start of exposure, @p gap_ns apart (right - left). A frame without
	 * them counts as in step: nothing says otherwise.
	 */
	void
	on_frame(uint64_t generation, uint64_t frame_index, int64_t now_ns, bool has_eye_times, int64_t gap_ns)
	{
		if (generation != generation_) {
			generation_ = generation;
			frame_index_ = ~0ull;
			first_ns_ = now_ns;
			out_ = false;
		}
		if (frame_index == frame_index_) {
			return;
		}
		frame_index_ = frame_index;
		gap_ns_ = has_eye_times ? gap_ns : 0;
		out_ = has_eye_times && (gap_ns > kMaxGapNs || gap_ns < -kMaxGapNs);
	}

	//! True: the newest frame's eyes are out of step and the stream is young
	//! enough for its source to line them up yet. A capture that needs both
	//! eyes of one moment waits; never longer than kSettleNs after the
	//! stream's first frame.
	bool
	settling(int64_t now_ns) const
	{
		return out_ && now_ns - first_ns_ < kSettleNs;
	}

	//! The newest frame's right - left start of exposure (0 when not reported).
	int64_t
	gap_ns() const
	{
		return gap_ns_;
	}

	uint64_t
	generation() const
	{
		return generation_;
	}

private:
	uint64_t generation_ = ~0ull;
	uint64_t frame_index_ = ~0ull;
	int64_t gap_ns_ = 0;
	int64_t first_ns_ = 0;
	bool out_ = false;
};

} // namespace dxrcam
