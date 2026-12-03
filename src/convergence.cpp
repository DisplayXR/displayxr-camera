// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Automatic convergence, see convergence.h. The sign conversion between
 *         the vendored rule (x_right - x_left) and the app (x_left - x_right)
 *         happens in this file and nowhere else.
 */

#include "convergence.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace dxrcam {

namespace {

constexpr uint32_t kGx = U_STEREO_AUTO_GRID_X;
constexpr uint32_t kGy = U_STEREO_AUTO_GRID_Y;
static_assert(kNearGridX == U_STEREO_AUTO_GRID_X && kNearGridY == U_STEREO_AUTO_GRID_Y,
              "the meter's near search reads the rule's grids");
static_assert(U_STEREO_AUTO_BLOCKS_X == 32 && U_STEREO_AUTO_BLOCKS_Y == 6, "near_probe.cpp uses the rule's blocks");

constexpr double kMaxSearchFrac = kRuleSearchFrac;

//! Fallback comfort bounds when the runtime does not report XR_DXR_stereo_comfort:
//! fractions of the eye width (≈ Percival's 1/3 D at 0.5 m on a 0.27 m wide canvas).
constexpr float kFallbackFront = 0.03f;
constexpr float kFallbackBehind = 0.04f;
constexpr float kDefaultCap = 0.25f;

// Tap tracking patch, in grid cells.
constexpr int kTw = 16;
constexpr int kTh = 4;
constexpr int kTrackDx = 12;   //!< search radius, cells (≈ 5 % of the width per probe)
constexpr int kTrackDy = 2;
constexpr float kTrackMaxCost = 18.0f; //!< mean |luma| difference above which the block is lost
constexpr uint32_t kTapMaxMisses = 10; //!< ~1 s without the block: give up tracking, hold

// --- the one sign conversion ------------------------------------------------
inline float
file_from_runtime(float d_runtime)
{
	return -d_runtime;
}
inline float
runtime_from_file(float d_file)
{
	return -d_file;
}
//! u_stereo_auto_target_shift() returns a shift added to runtime disparities;
//! adding s to d_rt = -d_file is subtracting s from d_file, i.e. c = s.
inline float
convergence_from_shift(float shift)
{
	return shift;
}
// ------------------------------------------------------------------------------

float
patch_cost(const float *a, const float *b, int ax, int ay, int bx, int by)
{
	double sum = 0.0;
	for (int y = 0; y < kTh; y++) {
		for (int x = 0; x < kTw; x++) {
			sum += std::fabs(a[(ay + y) * (int)kGx + ax + x] - b[(by + y) * (int)kGx + bx + x]);
		}
	}
	return (float)(sum / (kTw * kTh));
}

} // namespace

float
conv_to_unit(float c)
{
	return (c - kConvMin) / (kConvMax - kConvMin);
}

float
unit_to_conv(float x)
{
	return kConvMin + x * (kConvMax - kConvMin);
}

void
grid_from_y8(const uint8_t *y, uint32_t pitch, uint32_t eye_w, uint32_t eye_h, bool rotate180, float *out)
{
	if (y == nullptr || eye_w == 0 || eye_h == 0) {
		std::fill(out, out + U_STEREO_AUTO_CELLS, 0.0f);
		return;
	}
	for (uint32_t cy = 0; cy < kGy; cy++) {
		uint32_t y0 = (uint32_t)(((uint64_t)cy * eye_h) / kGy);
		uint32_t y1 = (uint32_t)(((uint64_t)(cy + 1) * eye_h) / kGy);
		if (y1 <= y0) {
			y1 = y0 + 1;
		}
		if (y1 > eye_h) {
			y1 = eye_h;
			y0 = y1 - 1;
		}
		for (uint32_t cx = 0; cx < kGx; cx++) {
			uint32_t x0 = (uint32_t)(((uint64_t)cx * eye_w) / kGx);
			uint32_t x1 = (uint32_t)(((uint64_t)(cx + 1) * eye_w) / kGx);
			if (x1 <= x0) {
				x1 = x0 + 1;
			}
			if (x1 > eye_w) {
				x1 = eye_w;
				x0 = x1 - 1;
			}
			uint32_t sum = 0;
			for (uint32_t yy = y0; yy < y1; yy++) {
				const uint8_t *row = y + (size_t)yy * pitch;
				for (uint32_t xx = x0; xx < x1; xx++) {
					sum += row[xx];
				}
			}
			const float v = (float)sum / (float)((y1 - y0) * (x1 - x0));
			if (rotate180) {
				out[(kGy - 1 - cy) * kGx + (kGx - 1 - cx)] = v;
			} else {
				out[cy * kGx + cx] = v;
			}
		}
	}
}

bool
upright_grids(const uint8_t *left_half,
              const uint8_t *right_half,
              uint32_t pitch,
              uint32_t eye_w,
              uint32_t eye_h,
              uint32_t rotation_cw,
              float *left_grid,
              float *right_grid)
{
	if (rotation_cw == 0) {
		grid_from_y8(left_half, pitch, eye_w, eye_h, false, left_grid);
		grid_from_y8(right_half, pitch, eye_w, eye_h, false, right_grid);
		return true;
	}
	if (rotation_cw == 180) {
		grid_from_y8(right_half, pitch, eye_w, eye_h, true, left_grid);
		grid_from_y8(left_half, pitch, eye_w, eye_h, true, right_grid);
		return true;
	}
	return false;
}

Convergence::Convergence()
{
	reset();
	cfg_.auto_2d = false;
	cfg_.auto_convergence = true;
	cfg_.max_shift_fraction = kDefaultCap;
	cfg_.max_front_fraction = kFallbackFront;
	cfg_.max_behind_fraction = kFallbackBehind;
	st_.comfort_front = kFallbackFront;
	st_.comfort_behind = kFallbackBehind;
	st_.cap = kDefaultCap;

	// The lift filter's tunables are in its 0..1 unit; the camera's convergence
	// spans kConvMax - kConvMin eye widths, so the dead band / cut thresholds are
	// restated from eye widths. Times are kept as the runtime has them.
	u_lift_autoconv_filter_params_default(&fparams_);
	const float range = kConvMax - kConvMin;
	fparams_.deadband = 0.003f / range;  // ~4 px on a 1280-wide eye
	fparams_.cut_jump = 0.03f / range;   // a subject change, not a drift
	fparams_.cut_agree = 0.01f / range;
}

void
Convergence::reset(uint64_t stream_generation)
{
	std::lock_guard<std::mutex> lk(mutex_);
	stream_gen_ = stream_generation;
	u_lift_autoconv_filter_reset(&filter_);
	have_tmpl_ = false;
	tap_pending_ = false;
	tap_misses_ = 0;
	force_cut_ = false;
	held_ = false; // a held plane belongs to the camera it was held on
	held_have_ = false;
	manual_ = false;
	last_have_ = false;
	near_env_.reset();
	const ConvStatus keep = st_;
	st_ = ConvStatus();
	st_.comfort_front = keep.comfort_front;
	st_.comfort_behind = keep.comfort_behind;
	st_.cap = keep.cap;
	st_.comfort_from_runtime = keep.comfort_from_runtime;
}

void
Convergence::set_comfort(float front, float behind, bool from_runtime)
{
	std::lock_guard<std::mutex> lk(mutex_);
	cfg_.max_front_fraction = std::max(0.0f, front);
	cfg_.max_behind_fraction = std::isfinite(behind) ? std::max(0.0f, behind) : 1e6f;
	st_.comfort_front = cfg_.max_front_fraction;
	st_.comfort_behind = cfg_.max_behind_fraction;
	st_.comfort_from_runtime = from_runtime;
}

void
Convergence::set_cap(float cap)
{
	std::lock_guard<std::mutex> lk(mutex_);
	cfg_.max_shift_fraction = cap;
	st_.cap = cap;
}

void
Convergence::tap(float u, float v)
{
	std::lock_guard<std::mutex> lk(mutex_);
	tap_pending_ = true;
	tap_req_u_ = std::min(1.0f, std::max(0.0f, u));
	tap_req_v_ = std::min(1.0f, std::max(0.0f, v));
	st_.mode = ConvMode::Tap;
	st_.tap_u = tap_req_u_;
	st_.tap_v = tap_req_v_;
	force_cut_ = true;
}

void
Convergence::automatic()
{
	std::lock_guard<std::mutex> lk(mutex_);
	tap_pending_ = false;
	have_tmpl_ = false;
	tap_misses_ = 0;
	st_.mode = ConvMode::Auto;
	force_cut_ = true;
}

bool
Convergence::track_tap(const float *left, const float *right, float *d_file)
{
	if (tap_pending_) {
		int x0 = (int)std::lround(tap_req_u_ * kGx - kTw / 2.0f);
		int y0 = (int)std::lround(tap_req_v_ * kGy - kTh / 2.0f);
		x0 = std::min(std::max(x0, 0), (int)kGx - kTw);
		y0 = std::min(std::max(y0, 0), (int)kGy - kTh);
		for (int y = 0; y < kTh; y++) {
			for (int x = 0; x < kTw; x++) {
				tmpl_[y * kTw + x] = left[(y0 + y) * kGx + x0 + x];
			}
		}
		tap_cx_ = (float)x0;
		tap_cy_ = (float)y0;
		have_tmpl_ = true;
		tap_pending_ = false;
		tap_misses_ = 0;
	}
	if (!have_tmpl_) {
		return false;
	}

	// 1. Follow the block: the patch of the left grid that best matches the template.
	const int px = (int)tap_cx_, py = (int)tap_cy_;
	float best = 1e30f;
	int bx = px, by = py;
	for (int dy = -kTrackDy; dy <= kTrackDy; dy++) {
		for (int dx = -kTrackDx; dx <= kTrackDx; dx++) {
			const int x = px + dx, y = py + dy;
			if (x < 0 || y < 0 || x + kTw > (int)kGx || y + kTh > (int)kGy) {
				continue;
			}
			double sum = 0.0;
			for (int j = 0; j < kTh; j++) {
				for (int i = 0; i < kTw; i++) {
					sum += std::fabs(tmpl_[j * kTw + i] - left[(y + j) * kGx + x + i]);
				}
			}
			const float c = (float)(sum / (kTw * kTh));
			if (c < best) {
				best = c;
				bx = x;
				by = y;
			}
		}
	}
	if (!(best < kTrackMaxCost)) {
		return false;
	}
	tap_cx_ = (float)bx;
	tap_cy_ = (float)by;
	// Let the template follow slow changes (light, a turning subject).
	for (int j = 0; j < kTh; j++) {
		for (int i = 0; i < kTw; i++) {
			float &t = tmpl_[j * kTw + i];
			t = 0.8f * t + 0.2f * left[(by + j) * kGx + bx + i];
		}
	}

	// 2. Its disparity: the block of the left grid against the right grid.
	double mean = 0.0, sq = 0.0;
	for (int j = 0; j < kTh; j++) {
		for (int i = 0; i < kTw; i++) {
			const double v = left[(by + j) * kGx + bx + i];
			mean += v;
			sq += v * v;
		}
	}
	mean /= kTw * kTh;
	if (!(sq / (kTw * kTh) - mean * mean >= 16.0)) {
		return false; // no texture to match
	}
	const int max_shift = (int)(kGx * kMaxSearchFrac);
	float cost[2 * 64 + 1];
	int bs = 0;
	float bc = 1e30f;
	for (int s = -max_shift; s <= max_shift; s++) {
		// L[x] matches R[x - s]; skip shifts that leave the grid.
		float c = 1e30f;
		if (bx - s >= 0 && bx - s + kTw <= (int)kGx) {
			c = patch_cost(left, right, bx, by, bx - s, by);
		}
		cost[s + max_shift] = c;
		if (c < bc) {
			bc = c;
			bs = s;
		}
	}
	float other = 1e30f;
	for (int s = -max_shift; s <= max_shift; s++) {
		if (std::abs(s - bs) > 2) {
			other = std::min(other, cost[s + max_shift]);
		}
	}
	if (!(bc < 12.0f) || !(bc < 0.7f * other)) {
		return false;
	}
	double s_ref = bs;
	if (bs > -max_shift && bs < max_shift) {
		const double cm = cost[bs - 1 + max_shift], cp = cost[bs + 1 + max_shift];
		const double den = cm - 2.0 * bc + cp;
		if (den > 1e-9 && cm < 1e29 && cp < 1e29) {
			s_ref += std::min(0.5, std::max(-0.5, 0.5 * (cm - cp) / den));
		}
	}
	// The right eye sees the block s cells further left: x_left - x_right = +s.
	*d_file = (float)(s_ref / kGx);
	return true;
}

void
Convergence::probe(const float *left, const float *right, uint64_t now_ns)
{
	struct u_stereo_disparity_estimate e;
	const bool ok = u_stereo_auto_estimate(left, right, kMaxSearchFrac, &e);
	const auto w0 = std::chrono::steady_clock::now();
	const NearEstimate wide = near_probe_estimate(left, right);
	const float wide_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - w0).count();

	std::lock_guard<std::mutex> lk(mutex_);
	st_.probes++;
	st_.blocks = e.blocks;

	struct u_lift_autoconv_estimate le;
	std::memset(&le, 0, sizeof(le));

	bool have_target = false;
	float target = 0.0f;
	float screen_file = 0.0f;

	// The rule's far end cannot be behind infinity (kFarBehindInfinityTol): a
	// plain surface's false matches there would also pull the screen plane.
	// Runtime sign is x_right - x_left, so behind infinity is ABOVE 0 here.
	// (The status keeps the rule's own reading, for the HUD.)
	struct u_stereo_disparity_estimate ec = e;
	if (ok && e.valid) {
		ec.far_d = runtime_from_file(far_end_clamped(file_from_runtime(e.far_d)));
		ec.near_d = std::min(ec.near_d, ec.far_d);
	}
	if (st_.mode == ConvMode::Auto) {
		if (ok && e.valid) {
			screen_file = file_from_runtime(e.screen);
			target = convergence_from_shift(u_stereo_auto_target_shift(&ec, &cfg_));
			have_target = true;
		}
	} else {
		float d_tap = 0.0f;
		if (track_tap(left, right, &d_tap)) {
			tap_misses_ = 0;
			st_.mode = ConvMode::Tap;
			// The tap block is the screen plane; the comfort bounds still see the
			// whole scene's near and far ends (when the scene estimate has them).
			struct u_stereo_disparity_estimate t = ec;
			const float d_rt = runtime_from_file(d_tap);
			if (!(ok && e.valid)) {
				t.near_d = t.far_d = d_rt;
			}
			t.near_d = std::min(t.near_d, d_rt);
			t.far_d = std::max(t.far_d, d_rt);
			t.screen = d_rt;
			t.valid = true;
			screen_file = d_tap;
			target = convergence_from_shift(u_stereo_auto_target_shift(&t, &cfg_));
			have_target = true;
			st_.tap_u = (tap_cx_ + kTw / 2.0f) / kGx;
			st_.tap_v = (tap_cy_ + kTh / 2.0f) / kGy;
		} else if (have_tmpl_ || tap_pending_) {
			st_.mode = ConvMode::TapLost;
			if (++tap_misses_ >= kTapMaxMisses) {
				have_tmpl_ = false; // stays TapLost (holding) until a new tap or a double tap
			}
		}
	}

	st_.measured = ok && e.valid;
	if (st_.measured) {
		st_.near_d = file_from_runtime(e.near_d);
		st_.far_d = file_from_runtime(e.far_d);
	}
	st_.wide_ms = wide_ms;
	update_meter(wide, now_ns);
	if (have_target) {
		st_.screen_d = screen_file;
		st_.target = target;
		st_.clamped = std::fabs(target - screen_file) > 1e-4f;

		le.valid = true;
		le.convergence = std::min(1.0f, std::max(0.0f, conv_to_unit(target)));
		le.confidence = st_.mode == ConvMode::Tap ? 1.0f : std::min(1.0f, std::max(0.1f, e.blocks / 60.0f));
		// Scene signature for the cut detector: the histogram of the confident
		// blocks' disparities on the filter's unit scale.
		uint32_t n = 0;
		for (uint32_t i = 0; i < U_STEREO_AUTO_BLOCKS; i++) {
			const float d = e.block_d[i];
			if (std::isnan(d)) {
				continue;
			}
			const float x = conv_to_unit(file_from_runtime(d));
			int b = (int)(x * U_LIFT_AUTOCONV_SIG_BINS);
			b = std::min(std::max(b, 0), (int)U_LIFT_AUTOCONV_SIG_BINS - 1);
			le.sig[b] += 1.0f;
			n++;
		}
		for (uint32_t i = 0; n > 0 && i < U_LIFT_AUTOCONV_SIG_BINS; i++) {
			le.sig[i] /= (float)n;
		}
	}
	if (force_cut_ && le.valid && filter_.have) {
		// A tap (or the double tap back to automatic) is the user's own scene
		// cut: follow it with the filter's cut ramp (tau_cut_s, a few frames,
		// never one), not the slow in-shot drift. The filter's state is public
		// in its header; this is what its own confirmed-cut branch sets.
		const float x = filter_.x;
		u_lift_autoconv_filter_reset(&filter_);
		u_lift_autoconv_filter_measure(&filter_, &fparams_, &le, now_ns); // locks onto the new target
		filter_.x = x;
		filter_.v = 0.0f;
		filter_.fast = true;
		filter_.fast_since_ns = now_ns;
		filter_.last_cut_ns = now_ns;
		force_cut_ = false;
	} else {
		if (le.valid) {
			force_cut_ = false;
		}
		u_lift_autoconv_filter_measure(&filter_, &fparams_, &le, now_ns);
	}
	st_.cuts = filter_.cuts;
}

void
Convergence::update_meter(const NearEstimate &wide, uint64_t now_ns)
{
	// The near end: the nearer of the rule's p95 and the wide search's nearest
	// coherent group (the wide search sees what the rule cannot: content
	// beyond its +-20 % search, and small near objects below its percentile).
	st_.wide_near_d = wide.valid ? wide.near_d : 0.0f;
	st_.wide_blocks = wide.blocks;
	NearSample smp;
	if (st_.measured) {
		smp.valid = true;
		smp.near_d = st_.near_d;
	}
	if (wide.valid && (!smp.valid || wide.near_d > smp.near_d)) {
		smp.valid = true;
		smp.near_d = wide.near_d;
		smp.saturated = wide.saturated;
	}
	std::copy(wide.near_mask, wide.near_mask + 6, smp.near_mask);
	std::copy(wide.unmatched_mask, wide.unmatched_mask + 6, smp.unmatched_mask);
	near_env_.update(smp, now_ns);
	// The far end: the rule's, unless the wide search's own far-end test
	// (kFarTexMin, inside its search) finds the farthest content nearer (the
	// rule keeps a plain surface's false far matches), never behind infinity.
	if (st_.measured) {
		st_.meter_far_d = st_.far_d;
		if (wide.valid && wide.far_valid) {
			st_.meter_far_d = std::max(st_.meter_far_d, wide.far_d);
		}
	} else if (wide.valid && wide.far_valid) {
		st_.meter_far_d = wide.far_d;
	}
	st_.meter_far_d = far_end_clamped(st_.meter_far_d);
	st_.meter_valid = near_env_.have();
	// Nothing is behind infinity, the near end included (a scene read wholly
	// behind it would otherwise drag the far end back with it below).
	st_.meter_near_d = far_end_clamped(near_env_.value());
	st_.near_saturated = near_env_.saturated();
	if (st_.meter_valid && st_.meter_far_d > st_.meter_near_d) {
		st_.meter_far_d = st_.meter_near_d;
	}
}

bool
Convergence::value_for_stream(uint64_t stream_generation, uint64_t now_ns, float *c)
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (stream_generation != stream_gen_) {
			return false;
		}
	}
	return value(now_ns, c);
}

bool
Convergence::value(uint64_t now_ns, float *c)
{
	std::lock_guard<std::mutex> lk(mutex_);
	float x = 0.0f;
	const bool have = u_lift_autoconv_filter_step(&filter_, &fparams_, now_ns, &x);
	if (have) {
		last_value_ = unit_to_conv(x);
		last_have_ = true;
	}
	if (held_ && held_have_) {
		*c = held_value_;
		return true;
	}
	if (manual_) {
		const double dt = manual_t_ == 0 || now_ns < manual_t_ ? 0.0 : (double)(now_ns - manual_t_) / 1e9;
		manual_t_ = now_ns;
		const float a = 1.0f - (float)std::exp(-std::min(dt, 0.5) / 0.05);
		// The focus distance's plane, inside the comfort bounds like the rule's
		// own target: the nearest content at most `front` in front of it, the
		// farthest at most `behind` behind it (when the scene is measured), and
		// never past the cap.
		float lo = -st_.cap, hi = st_.cap;
		if (st_.measured) {
			lo = std::max(lo, st_.near_d - cfg_.max_front_fraction);
			hi = std::min(hi, st_.far_d + cfg_.max_behind_fraction);
		}
		const float tgt = lo <= hi ? std::min(hi, std::max(lo, manual_target_)) : 0.5f * (lo + hi);
		st_.manual_clamped = std::fabs(tgt - manual_target_) > 1e-6f;
		manual_x_ += (tgt - manual_x_) * a;
		last_value_ = manual_x_; // what Hold freezes, and where the release ramps from
		last_have_ = true;
		*c = manual_x_;
		return true;
	}
	if (!have) {
		return false;
	}
	*c = last_value_;
	return true;
}

void
Convergence::hold(bool on)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (on == held_) {
		return;
	}
	held_ = on;
	if (on) {
		held_have_ = last_have_;
		held_value_ = last_value_;
	} else {
		force_cut_ = true; // ramp from the held plane to the rule's
		if (held_have_ && filter_.have) {
			filter_.x = conv_to_unit(held_value_);
			filter_.v = 0.0f;
		}
	}
}

void
Convergence::set_manual(bool on, float c)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (on) {
		if (!manual_) {
			manual_x_ = last_have_ ? last_value_ : c;
			manual_t_ = 0;
		}
		manual_ = true;
		manual_target_ = c;
		return;
	}
	if (manual_) {
		manual_ = false;
		st_.manual_clamped = false;
		force_cut_ = true; // ramp from the manual plane to the rule's
		if (filter_.have) {
			filter_.x = conv_to_unit(manual_x_);
			filter_.v = 0.0f;
		}
	}
}

bool
Convergence::manual() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return manual_;
}

bool
Convergence::held() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return held_;
}

ConvStatus
Convergence::status() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return st_;
}

} // namespace dxrcam
