// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A camera and a microphone that are not there, for dxr_record_test and
 *         the tests: a side-by-side picture (BT.601 full range, as the app
 *         gives it) whose left eye has a red square and whose right eye a blue
 *         one, a grey ramp, a bar that moves, and a white flash of 100 ms at
 *         every whole second; and a click (5 ms of 1 kHz) at the same moments.
 */

#pragma once

#include "recorder.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace dxrcam {
namespace desktop {

struct Yuv
{
	uint8_t y, u, v;
};
// BT.601 full range.
constexpr Yuv kSynthRed = {76, 85, 255}, kSynthBlue = {29, 255, 107};

class SynthPicture
{
public:
	//! @p half: as a half side-by-side camera gives it, every row twice.
	SynthPicture(uint32_t eye_w, uint32_t eye_h, bool half = false)
	    : w_(eye_w), h_(eye_h), n_(half ? 2 : 1), y_((size_t)w_ * 2 * h_ * n_), uv_((size_t)w_ * h_ * n_)
	{
		for (uint32_t r = 0; r < h_ * n_; r++) {
			for (uint32_t x = 0; x < 2 * w_; x++) {
				y_[(size_t)r * 2 * w_ + x] = (uint8_t)((x % w_) * 255 / w_);
			}
		}
		std::memset(uv_.data(), 128, uv_.size());
		square(0, kSynthRed);
		square(w_, kSynthBlue);
	}
	//! The picture at @p t seconds. Valid until the next call.
	VideoFrame
	at(double t, int64_t timestamp_ns)
	{
		const uint32_t s = h_ / 8;
		// The flash: a square at the bottom right of each eye. The bar: above it.
		const bool flash = t - std::floor(t + 1e-6) < 0.1;
		const uint32_t bar = (uint32_t)(t * 200) % (w_ - 8);
		for (uint32_t i = 0; i < h_ * n_; i++) {
			const uint32_t r = i / n_;
			uint8_t *const row = &y_[(size_t)i * 2 * w_];
			if (r >= h_ - s) {
				for (uint32_t eye = 0; eye < 2; eye++) {
					std::memset(row + eye * w_ + w_ - s, flash ? 255 : 0, s);
				}
			} else if (r >= h_ / 2 && r < h_ / 2 + s) {
				std::memset(row, 60, 2 * w_);
				std::memset(row + bar, 235, 8);
				std::memset(row + w_ + bar, 235, 8);
			}
		}
		VideoFrame f;
		f.y = y_.data();
		f.y_pitch = 2 * w_;
		f.uv = uv_.data();
		f.uv_pitch = 2 * w_;
		f.half_sbs_rows = n_ == 2 ? h_ * 2 : 0;
		f.timestamp_ns = timestamp_ns;
		return f;
	}

private:
	void
	square(uint32_t x0, Yuv c)
	{
		const uint32_t s = h_ / 4;
		for (uint32_t r = 0; r < s * n_; r++) {
			std::memset(&y_[(size_t)r * 2 * w_ + x0], c.y, s);
		}
		for (uint32_t r = 0; r < s / 2 * n_; r++) {
			for (uint32_t x = 0; x < s / 2; x++) {
				uv_[(size_t)r * 2 * w_ + x0 + 2 * x] = c.u;
				uv_[(size_t)r * 2 * w_ + x0 + 2 * x + 1] = c.v;
			}
		}
	}
	const uint32_t w_, h_, n_;
	std::vector<uint8_t> y_, uv_;
};

//! The sound at @p t seconds.
inline float
synth_sound(double t)
{
	const double phase = t - std::floor(t + 1e-9);
	const double hum = 0.01 * std::sin(6.283185307179586 * 200 * t);
	return (float)(phase < 0.005 ? 0.8 * std::cos(6.283185307179586 * 1000 * phase) : hum);
}

} // namespace desktop
} // namespace dxrcam
