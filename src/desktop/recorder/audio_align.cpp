// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See audio_align.h.
 */

#include "audio_align.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {
namespace desktop {

namespace {

constexpr double kOut = 48000;
constexpr double kHoldS = 5;        // sound kept while no picture has come
constexpr double kJumpS = 0.25;     // a hole at once
constexpr double kOffS = 0.04;      // a hole when it stays for kOffForS
constexpr double kOffForS = 0.3;
constexpr double kLoop = 0.5;       // rad/s: settles in a few seconds
constexpr double kMaxSpeed = 0.005; // half a percent
constexpr int kPhases = 256;
constexpr size_t kBlock = 480;

double
bessel0(double x)
{
	double s = 1, t = 1;
	for (int k = 1; k < 40; k++) {
		t *= (x / 2 / k) * (x / 2 / k);
		s += t;
	}
	return s;
}

} // namespace

void
AudioAlign::push(const float *stereo, size_t frames, uint32_t rate, int64_t t)
{
	if (frames == 0 || rate == 0) {
		return;
	}
	if (begun_) {
		accept(stereo, frames, rate, (double)(t - t0_) * 1e-9);
		return;
	}
	held_.push_back({std::vector<float>(stereo, stereo + frames * 2), rate, t});
	while (t - held_.front().t > (int64_t)(kHoldS * 1e9)) {
		held_.pop_front();
	}
}

void
AudioAlign::begin(int64_t first)
{
	begun_ = true;
	t0_ = first;
	for (const Held &h : held_) {
		accept(h.pcm.data(), h.pcm.size() / 2, h.rate, (double)(h.t - t0_) * 1e-9);
	}
	held_.clear();
}

void
AudioAlign::open_segment(uint32_t rate, double t)
{
	open_ = true;
	if (rate != rate_ || filter_.empty()) {
		// A windowed sinc, kPhases + 1 rows of 2 * half_ taps.
		const double ratio = std::max(1.0, rate / kOut);
		half_ = (int)std::ceil(16 * ratio);
		const double cut = 0.94 / ratio;
		filter_.assign((size_t)(kPhases + 1) * 2 * (size_t)half_, 0);
		for (int p = 0; p <= kPhases; p++) {
			float *const row = &filter_[(size_t)p * 2 * (size_t)half_];
			double sum = 0;
			for (int i = 0; i < 2 * half_; i++) {
				const double x = i - half_ + 1 - (double)p / kPhases;
				const double w = x / half_;
				const double window = std::fabs(w) < 1 ? bessel0(8 * std::sqrt(1 - w * w)) / bessel0(8) : 0;
				const double s = x == 0 ? cut : std::sin(3.14159265358979 * cut * x) / (3.14159265358979 * x);
				row[i] = (float)(s * window);
				sum += s * window;
			}
			for (int i = 0; i < 2 * half_; i++) {
				row[i] = (float)(row[i] / sum);
			}
		}
	}
	rate_ = rate;
	in_.clear();
	in_base_ = in_count_ = 0;
	model_t_ = t;
	model_p_ = 0;
	speed_ = 0;
	placed_ = false;
	off_s_ = 0;
	off_sign_ = 0;
	skip_ = 0;
	n_ = sx_ = sy_ = sxx_ = sxy_ = 0;
	x0_ = x1_ = t;
}

void
AudioAlign::close_segment()
{
	if (!open_) {
		return;
	}
	in_.insert(in_.end(), (size_t)half_ * 2, 0.0f); // the filter's way out
	in_count_ += (uint64_t)half_;
	render();
	if (n_ > 10 && x1_ - x0_ > best_span_) {
		best_span_ = x1_ - x0_;
		const double d = n_ * sxx_ - sx_ * sx_;
		best_ppm_ = d > 0 ? ((n_ * sxy_ - sx_ * sy_) / d - 1) * 1e6 : 0;
	}
	open_ = false;
}

double
AudioAlign::drift_ppm() const
{
	double span = best_span_, ppm = best_ppm_;
	const double d = n_ * sxx_ - sx_ * sx_;
	if (open_ && n_ > 10 && x1_ - x0_ > span && d > 0) {
		span = x1_ - x0_;
		ppm = ((n_ * sxy_ - sx_ * sy_) / d - 1) * 1e6;
	}
	return span >= 5 ? ppm : 0;
}

//! Where output sample @p n lies in the input.
double
AudioAlign::target(uint64_t n) const
{
	return model_p_ + ((double)n / kOut - model_t_) * rate_ * (1 + speed_);
}

void
AudioAlign::accept(const float *s, size_t frames, uint32_t rate, double t)
{
	const double length = (double)frames / rate;
	if (open_ && rate != rate_) {
		close_segment();
	}
	if (!open_) {
		open_segment(rate, t);
	}
	if (skip_ == 0) {
		// When this chunk's first sample was expected, and when it was captured.
		const double p = (double)in_count_;
		const double expected = model_t_ + (p - model_p_) / (rate_ * (1 + speed_));
		double err = t - expected;
		const int sign = err > kOffS ? 1 : err < -kOffS ? -1 : 0;
		if (sign == 0 || sign != off_sign_) {
			off_s_ = 0;
			off_min_ = std::fabs(err);
		}
		off_sign_ = sign;
		double jump = 0;
		if (sign != 0) {
			off_s_ += length;
			off_min_ = std::min(off_min_, std::fabs(err));
			jump = std::fabs(err) > kJumpS ? err : off_s_ > kOffForS ? sign * off_min_ : 0;
		}
		if (jump > 0) {
			close_segment(); // sound is missing here
			open_segment(rate, t);
			err = 0;
		} else if (jump < 0) {
			skip_ = (uint64_t)std::llround(-jump * rate_); // sound of a time that was there already
		}
		if (jump >= 0) {
			model_t_ = t - err + (1 - std::exp(-2 * kLoop * length)) * err;
			model_p_ = (double)in_count_;
			speed_ = std::max(-kMaxSpeed, std::min(kMaxSpeed, speed_ - kLoop * kLoop * length * err));
			const double x = t - x0_, y = (double)in_count_ / rate_;
			n_ += 1;
			sx_ += x;
			sy_ += y;
			sxx_ += x * x;
			sxy_ += x * y;
			x1_ = t;
		}
	}
	const size_t drop = (size_t)std::min<uint64_t>(skip_, frames);
	if (drop > 0) {
		skip_ -= drop;
		model_t_ = t + (double)drop / rate_; // the first sample that is kept
		model_p_ = (double)in_count_;
		off_s_ = 0;
		off_sign_ = 0;
		n_ = sx_ = sy_ = sxx_ = sxy_ = 0;
		x0_ = x1_ = t;
	}
	in_.insert(in_.end(), s + drop * 2, s + frames * 2);
	in_count_ += frames - drop;
	render();
}

void
AudioAlign::silence(uint64_t until)
{
	if (until > made_) {
		out_.insert(out_.end(), (size_t)(until - made_) * 2, 0.0f);
		made_ = until;
	}
}

void
AudioAlign::render()
{
	if (!placed_) {
		// The first output sample this stretch has sound for.
		const double at = target(made_);
		if (at < 0) {
			const uint64_t n = made_ + (uint64_t)std::ceil(-at / (rate_ * (1 + speed_)) * kOut);
			const double s = (double)(n - made_) / kOut;
			(any_ ? gap_s_ : start_s_) += s;
			silence(n);
		}
		pos_ = target(made_);
		if (pos_ >= (double)in_count_) {
			return; // all of it was captured before the first picture
		}
		placed_ = true;
		any_ = true;
	}
	const double nominal = rate_ / kOut;
	while (true) {
		const double want = (target(made_ + kBlock) - pos_) / kBlock;
		const double step = std::max(nominal * (1 - 2 * kMaxSpeed), std::min(nominal * (1 + 2 * kMaxSpeed), want));
		size_t n = kBlock;
		if (pos_ + step * kBlock + half_ + 1 >= (double)in_count_) {
			const double left = (double)in_count_ - half_ - 1 - pos_;
			n = left > 0 ? (size_t)(left / step) : 0;
			if (n == 0) {
				break;
			}
		}
		for (size_t i = 0; i < n; i++) {
			const double whole = std::floor(pos_);
			const double frac = (pos_ - whole) * kPhases;
			const int ph = (int)frac;
			const float mix = (float)(frac - ph);
			const float *const a = &filter_[(size_t)ph * 2 * (size_t)half_], *const b = a + 2 * half_;
			float l = 0, r = 0;
			const int64_t first = (int64_t)whole - half_ + 1 - (int64_t)in_base_;
			const int64_t have = (int64_t)in_.size() / 2;
			const int lo = first < 0 ? (int)std::min<int64_t>(-first, 2 * half_) : 0;
			const int hi = (int)std::max<int64_t>(lo, std::min<int64_t>(2 * half_, have - first));
			for (int k = lo; k < hi; k++) {
				const float c = a[k] + mix * (b[k] - a[k]);
				l += c * in_[(size_t)(first + k) * 2];
				r += c * in_[(size_t)(first + k) * 2 + 1];
			}
			out_.push_back(l);
			out_.push_back(r);
			pos_ += step;
		}
		made_ += n;
	}
	// Input that no output will need any more.
	const int64_t old = (int64_t)pos_ - half_ - (int64_t)in_base_;
	if (old > 48000) {
		in_.erase(in_.begin(), in_.begin() + old * 2);
		in_base_ += (uint64_t)old;
	}
}

void
AudioAlign::take(float *stereo, size_t frames)
{
	std::copy_n(out_.begin() + (int64_t)taken_ * 2, frames * 2, stereo);
	taken_ += frames;
	if (taken_ > 48000) {
		out_.erase(out_.begin(), out_.begin() + (int64_t)taken_ * 2);
		taken_ = 0;
	}
}

void
AudioAlign::finish(uint64_t total)
{
	close_segment();
	if (made_ < total) {
		silence(total);
	} else {
		const uint64_t extra = std::min<uint64_t>(made_ - total, ready());
		out_.resize(out_.size() - (size_t)extra * 2);
		made_ -= extra;
	}
}

} // namespace desktop
} // namespace dxrcam
