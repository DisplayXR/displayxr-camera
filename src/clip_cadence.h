// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which camera frames a clip takes. The viewfinder shows every frame
 *         of the stream (59 or 60 a second); a clip stays at about 30, the
 *         rate its encoder is set up for, by taking every second one. Chosen
 *         by capture time, so a stream at 30 gives every frame, and one frame
 *         the loop never saw costs one longer step, never a short one.
 *
 *         A loop that keeps missing frames is another case: the frames it
 *         does see are then 17, 34 or 51 ms apart, and refusing every 17 ms
 *         step throws away a large part of the few it has (a loop at 24 a
 *         second gave a clip of 14 to 17). So the clip keeps count of the
 *         time it has lost to long steps, and once that is a whole clip
 *         frame it takes a short step to make it up. The count is dropped
 *         after eight steps in a row on time, which is why one missed frame
 *         now and then never makes a short step.
 *         Pure; host-tested.
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace dxrcam {

class ClipCadence
{
public:
	//! @p clip_fps: the clip's highest frame rate, <= 0 = every camera frame.
	void
	start(double clip_fps)
	{
		period_ns_ = clip_fps > 0 ? (int64_t)(1e9 / clip_fps) : 0;
		// Three quarters of the clip's period: 33 ms steps pass, 17 ms steps
		// wait for the next frame, and a jittered 33 is never taken for a 17.
		min_step_ns_ = period_ns_ * 3 / 4;
		last_ns_ = 0;
		lost_ns_ = 0;
		on_time_ = 0;
		short_steps_ = 0;
	}

	//! A new camera frame captured at @p capture_ns: does the clip take it?
	bool
	take(int64_t capture_ns)
	{
		if (min_step_ns_ <= 0 || last_ns_ == 0 || capture_ns <= last_ns_) {
			last_ns_ = capture_ns; // every frame, the first one, or a clock that went back
			lost_ns_ = 0;
			on_time_ = 0;
			return true;
		}
		const int64_t step = capture_ns - last_ns_;
		if (step >= min_step_ns_) {
			if (step > period_ns_ * 5 / 4) {
				// A long step: the clip is behind by what it is over its period,
				// counted up to a clip frame and a half (a stall is made up with two
				// short steps at most, not a burst).
				lost_ns_ = std::min<int64_t>(lost_ns_ + step - period_ns_, period_ns_ * 3 / 2);
				on_time_ = 0;
			} else if (++on_time_ >= kOnTimeForgets) {
				lost_ns_ = 0;
			}
			last_ns_ = capture_ns;
			return true;
		}
		if (lost_ns_ >= period_ns_) {
			// A whole clip frame behind: this short step makes up part of it.
			lost_ns_ -= period_ns_ - step;
			last_ns_ = capture_ns;
			short_steps_++;
			return true;
		}
		return false;
	}

	//! Short steps taken to make up lost time since start() (the log).
	uint64_t
	short_steps() const
	{
		return short_steps_;
	}

private:
	static constexpr int kOnTimeForgets = 8;
	int64_t period_ns_ = 0;
	int64_t min_step_ns_ = 0;
	int64_t last_ns_ = 0;
	int64_t lost_ns_ = 0; //!< time lost to long steps, not yet made up
	int on_time_ = 0;     //!< steps on time in a row
	uint64_t short_steps_ = 0;
};

} // namespace dxrcam
