// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which camera frames a clip takes. The viewfinder shows every frame
 *         of the stream (59 or 60 a second); a clip stays at about 30, the
 *         rate its encoder is set up for, by taking every second one. Chosen
 *         by capture time, so a stream at 30 gives every frame, and a frame
 *         the loop never saw costs one longer step, never a short one.
 *         Pure; host-tested.
 */

#pragma once

#include <cstdint>

namespace dxrcam {

class ClipCadence
{
public:
	//! @p clip_fps: the clip's highest frame rate, <= 0 = every camera frame.
	void
	start(double clip_fps)
	{
		// Three quarters of the clip's period: 33 ms steps pass, 17 ms steps
		// wait for the next frame, and a jittered 33 is never taken for a 17.
		min_step_ns_ = clip_fps > 0 ? (int64_t)(0.75e9 / clip_fps) : 0;
		last_ns_ = 0;
	}

	//! A new camera frame captured at @p capture_ns: does the clip take it?
	bool
	take(int64_t capture_ns)
	{
		if (min_step_ns_ > 0 && last_ns_ != 0 && capture_ns > last_ns_ && capture_ns - last_ns_ < min_step_ns_) {
			return false;
		}
		last_ns_ = capture_ns;
		return true;
	}

private:
	int64_t min_step_ns_ = 0;
	int64_t last_ns_ = 0;
};

} // namespace dxrcam
