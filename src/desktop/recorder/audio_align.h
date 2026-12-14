// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The sound of a clip on the picture's clock: chunks of PCM with
 *         capture times in, a continuous 48 kHz stereo track that begins with
 *         the first picture out. Pure; one thread.
 *
 * A sound device counts its samples with its own crystal, so after ten minutes
 * "48000 a second" may be off by a tenth of a second. The capture times say
 * where each chunk belongs; they jitter, so a second-order loop follows them
 * (it settles within seconds, and its speed is limited to half a percent,
 * which nobody hears), and the sound is resampled to where it says. A hole in
 * the sound, or sound that starts late, becomes silence.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace dxrcam {
namespace desktop {

class AudioAlign
{
public:
	//! Interleaved stereo. Before begin() the newest seconds are held back.
	void
	push(const float *stereo, size_t frames, uint32_t rate, int64_t timestamp_ns);
	//! The capture time of the first picture: sample 0 of the output.
	void
	begin(int64_t first_picture_ns);
	//! Samples per channel that can be taken.
	size_t
	ready() const
	{
		return out_.size() / 2 - taken_;
	}
	//! Interleaved stereo, @p frames <= ready().
	void
	take(float *stereo, size_t frames);
	//! The end: from now on ready() reaches exactly @p total samples from the start
	//! (silence at the end, or less sound).
	void
	finish(uint64_t total);

	//! Samples of the output made from the start on.
	uint64_t
	made() const
	{
		return made_;
	}
	bool
	any_sound() const
	{
		return any_;
	}
	double
	start_silence_s() const
	{
		return start_s_;
	}
	double
	gap_silence_s() const
	{
		return gap_s_;
	}
	//! The device's clock against the picture's, parts per million (+ = more samples
	//! than its nominal rate); 0 until enough of it was seen.
	double
	drift_ppm() const;

private:
	struct Held
	{
		std::vector<float> pcm;
		uint32_t rate;
		int64_t t;
	};
	void
	accept(const float *stereo, size_t frames, uint32_t rate, double t);
	void
	open_segment(uint32_t rate, double t);
	void
	close_segment();
	void
	render();
	void
	silence(uint64_t until);
	double
	target(uint64_t n) const;

	bool begun_ = false;
	int64_t t0_ = 0;
	std::deque<Held> held_;

	// The stretch of sound being played: one device, one rate, no big hole.
	bool open_ = false;
	uint32_t rate_ = 0;
	std::vector<float> in_; //!< interleaved, from in_base_ on
	uint64_t in_base_ = 0, in_count_ = 0;
	double model_t_ = 0, model_p_ = 0; //!< sample model_p_ was captured at model_t_ seconds
	double speed_ = 0;                 //!< the device's clock against ours, -1
	double pos_ = 0;                   //!< where the next output sample lies in the input
	bool placed_ = false;
	double off_s_ = 0, off_min_ = 0;   //!< how long, and by how much at least, the times have been off
	int off_sign_ = 0;
	uint64_t skip_ = 0;
	std::vector<float> filter_;
	int half_ = 0;

	std::vector<float> out_;
	size_t taken_ = 0;
	uint64_t made_ = 0;
	bool any_ = false;
	double start_s_ = 0, gap_s_ = 0;

	// A line through (capture time, samples counted): its slope is the drift.
	double n_ = 0, sx_ = 0, sy_ = 0, sxx_ = 0, sxy_ = 0, x0_ = 0, x1_ = 0;
	double best_ppm_ = 0, best_span_ = 0;
};

} // namespace desktop
} // namespace dxrcam
