// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The stereo autofocus state machine, see focus_controller.h.
 *
 * Why these numbers (FocusParams defaults):
 *  - min_interval_s 0.35: the lens reports MOVING for one frame and is
 *    stationary ~260 ms after a request (docs/STAGE0.md §5: 236-287 ms); a
 *    request every 0.35 s at most (< 3/s) lets each one land before the next.
 *  - deadband_d 0.15: the depth of field in dioptres is about 2 N c / f^2,
 *    whatever the distance. For a phone-class lens (f ~4 mm, f/2) and a
 *    circle of confusion of 2 output pixels it is ~1.1 D wide at the
 *    1920-pixel stream and ~0.5 D at the 4208-pixel still (+-0.25 D): a
 *    0.15 D error is invisible even in a full-resolution still. It is also
 *    above what the convergence filter resolves: its dead band is 0.003 eye
 *    widths, and on the tablet's rear pair (f/W = 0.80, B = 45 mm) d = D f B / W
 *    gives 0.003 / 0.036 = 0.08 D; the front pair (f/W = 0.54, B = 25 mm)
 *    0.22 D. Finer requests would chase filter noise.
 *  - persist_s 0.30: a subject change must hold three convergence probes
 *    (10 Hz) before the lens moves: a passing hand does not refocus.
 *  - sweep_step_d 0.20, three points (+-1 step), up to two extensions: the
 *    lens' calibration is APPROXIMATE (docs/STAGE0.md), so the stereo distance
 *    may be off by a fraction of a dioptre; +-0.2 D brackets that, and each
 *    step stays inside the stream's depth of field, so the viewfinder barely
 *    breathes. Five steps at most, ~0.5-0.7 s each (3 samples): under 3.5 s.
 *  - samples_per_step 3, noise_sigmas 3: the step's samples give the noise of
 *    the measurement (sensor noise, the scene); a step is better than the
 *    centre only if the difference of their means exceeds 3 standard errors
 *    AND 3 % (min_gain). At high ISO the noise floor rises and the sweep
 *    simply keeps the stereo distance: no ISO threshold to guess.
 *  - Samples count only from frames whose OWN capture result reports the lens
 *    at the step (not from the request time: the worker applies a request up
 *    to one loop, 100 ms, later, and the lens settles ~260 ms after that).
 */

#include "focus_controller.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

const char *
focus_phase_name(FocusPhase p)
{
	switch (p) {
	case FocusPhase::Idle: return "idle";
	case FocusPhase::Settling: return "settling";
	case FocusPhase::Sweeping: return "sweeping";
	}
	return "?";
}

float
normalized_sharpness(float energy, float mean)
{
	// +4 grey levels^2 keeps a black window from dividing by ~0.
	return energy / (mean * mean + 4.0f);
}

void
FocusController::set_caps(const FocusCaps &c)
{
	caps_ = c;
}

float
FocusController::clampd(float d) const
{
	const float hi = caps_.nearest_d > 0 ? caps_.nearest_d : 0.0f;
	if (!std::isfinite(d)) {
		return 0.0f;
	}
	return std::min(hi, std::max(0.0f, d));
}

float
FocusController::target_d() const
{
	if (st_.have_commanded) {
		return st_.commanded_d;
	}
	return caps_.default_d >= 0 ? caps_.default_d : 0.0f;
}

bool
FocusController::refine_enabled() const
{
	switch (caps_.calibration) {
	case FocusCalibration::Approximate: return p_.refine;
	case FocusCalibration::Calibrated: return p_.refine && p_.refine_calibrated;
	default: return true; // UNCALIBRATED: the contrast search is all there is
	}
}

void
FocusController::want(float d, bool immediate)
{
	(void)immediate;
	d = clampd(d);
	have_wish_ = true;
	wish_d_ = d;
	sent_pending_ = !st_.have_commanded || std::fabs(d - st_.commanded_d) > 0.004f;
}

FocusRequest
FocusController::emit(double t)
{
	FocusRequest r;
	if (!sent_pending_ || t - last_send_t_ < p_.min_interval_s) {
		return r;
	}
	r.send = true;
	r.dioptres = wish_d_;
	st_.commanded_d = wish_d_;
	st_.have_commanded = true;
	st_.requests++;
	last_send_t_ = t;
	sent_t_ = t;
	sent_pending_ = false;
	if (st_.phase != FocusPhase::Sweeping) {
		st_.phase = FocusPhase::Settling;
	}
	return r;
}

void
FocusController::set_mode(FocusMode m, double t)
{
	(void)t;
	if (m == st_.mode) {
		return;
	}
	const bool aborted = st_.phase == FocusPhase::Sweeping;
	if (aborted) {
		sweep_abort(nullptr); // the lens goes back to where the sweep started
	}
	st_.mode = m;
	beyond_since_ = -1;
	tap_pending_ = false;
	if (m == FocusMode::Manual) {
		manual_d_ = aborted ? sweep_centre_d_ : target_d(); // the slider starts where the lens is
	} else if (m == FocusMode::Lock && !aborted) {
		// Hold what the lens has: a request still waiting for its slot is dropped.
		sent_pending_ = false;
		have_wish_ = st_.have_commanded;
		wish_d_ = target_d();
	}
}

void
FocusController::set_manual(float d, double t, bool final)
{
	(void)t;
	(void)final; // the latest value is always pending until sent
	manual_d_ = clampd(d);
	if (st_.mode == FocusMode::Manual) {
		want(manual_d_, true);
	}
}

void
FocusController::tap(double t)
{
	(void)t;
	tap_pending_ = true;
}

void
FocusController::reset(double t)
{
	(void)t;
	const FocusMode m = st_.mode;
	const bool had = st_.have_commanded;
	const float held_d = st_.commanded_d;
	st_ = FocusStatus();
	st_.mode = m;
	have_wish_ = false;
	sent_pending_ = false;
	last_send_t_ = -1e9;
	sent_t_ = -1e9;
	beyond_since_ = -1;
	stable_since_ = -1;
	tap_pending_ = false;
	npts_ = 0;
	have_offset_ref_ = false;
	last_sample_t_ = -1;
	last_sharp_seen_t_ = -1e9;
	// The user's own distance survives a new stream (a flip back, a resume):
	// Manual goes back to the slider's value, Lock to the distance it held.
	if (m == FocusMode::Manual) {
		want(manual_d_, true);
	} else if (m == FocusMode::Lock && had) {
		want(held_d, true);
	}
}

void
FocusController::resend()
{
	if (st_.have_commanded) {
		have_wish_ = true;
		wish_d_ = st_.commanded_d;
		sent_pending_ = true;
		last_send_t_ = -1e9;
		st_.have_commanded = false; // what the lens holds now is the camera's default
	}
}

void
FocusController::sweep_start(const float *pts, int n, float centre, float subject, bool coarse, double t)
{
	(void)t;
	npts_ = 0;
	for (int i = 0; i < n && npts_ < kMaxPts; i++) {
		const float d = clampd(pts[i]);
		bool dup = false;
		for (int k = 0; k < npts_; k++) {
			dup = dup || std::fabs(pts_[k] - d) < 1e-3f;
		}
		if (!dup) {
			pts_[npts_] = d;
			sum_[npts_] = sum2_[npts_] = 0;
			nsamp_[npts_] = 0;
			npts_++;
		}
	}
	if (npts_ < 2) {
		npts_ = 0;
		return; // a lens with no range to sweep
	}
	extended_ = 0;
	sweep_centre_d_ = clampd(centre); // tracked explicitly: at a range end it is not "point 1"
	sweep_subject_d_ = subject;
	st_.coarse = coarse;
	st_.sweep_index = 0;
	st_.phase = FocusPhase::Sweeping;
	st_.sweeps++;
	want(pts_[0], true);
}

void
FocusController::sweep_abort(const FocusInput *in)
{
	st_.phase = FocusPhase::Idle;
	st_.sweep_index = -1;
	st_.sweeps_aborted++;
	npts_ = 0;
	// Never leave the lens on a sweep step: back to the stereo distance when
	// there is one to follow, else to where the sweep started.
	if (in != nullptr && in->have_subject && stereo_usable() && st_.mode == FocusMode::Linked) {
		want(in->subject_d + (st_.refined ? st_.offset_d : 0.0f), true);
	} else {
		want(sweep_centre_d_, true);
	}
}

void
FocusController::sweep_step(const FocusInput &in)
{
	const int i = st_.sweep_index;
	if (i < 0 || i >= npts_ || sent_pending_ || std::fabs(st_.commanded_d - pts_[i]) > 1e-3f) {
		return; // the step's request has not gone out yet
	}
	if (in.t - sent_t_ > p_.step_timeout_s) {
		// No usable frame for this step (a quarter turn has no stereo window,
		// the frames stopped, the lens never reported the step): give up.
		sweep_abort(&in);
		return;
	}
	if (!in.have_sharp || in.sharp_capture_t <= last_sample_t_ || in.sharp_capture_t < sent_t_) {
		return;
	}
	bool usable;
	if (in.sharp_has_lens) {
		// The frame's own report: the lens was at this step, not moving.
		usable = std::fabs(in.sharp_lens_d - pts_[i]) < 0.08f && in.sharp_lens_state != LensState::Searching;
	} else {
		usable = in.sharp_capture_t >= sent_t_ + p_.settle_s + p_.apply_margin_s;
	}
	if (!usable) {
		return;
	}
	last_sample_t_ = in.sharp_capture_t;
	const double v = normalized_sharpness(in.sharp_energy, in.sharp_mean);
	sum_[i] += v;
	sum2_[i] += v * v;
	if (++nsamp_[i] < p_.samples_per_step) {
		return;
	}
	if (i + 1 < npts_) {
		st_.sweep_index = i + 1;
		want(pts_[i + 1], true);
		return;
	}
	sweep_finish(in.t);
}

void
FocusController::sweep_finish(double t)
{
	int order[kMaxPts];
	double mean[kMaxPts], var[kMaxPts];
	for (int k = 0; k < npts_; k++) {
		order[k] = k;
		const double n = std::max(1, nsamp_[k]);
		mean[k] = sum_[k] / n;
		var[k] = std::max(0.0, sum2_[k] / n - mean[k] * mean[k]) * n / std::max(1.0, n - 1.0);
	}
	std::sort(order, order + npts_, [&](int a, int b) { return pts_[a] < pts_[b]; });
	int bi = 0;
	for (int k = 1; k < npts_; k++) {
		if (mean[order[k]] > mean[order[bi]]) {
			bi = k;
		}
	}
	const int b = order[bi];
	const float spacing = npts_ > 1 ? (pts_[order[1]] - pts_[order[0]]) : p_.sweep_step_d;
	if (st_.coarse) {
		// The coarse pass over the range found the region: a fine pass around it.
		const float fine[3] = {pts_[b] - spacing / 3, pts_[b], pts_[b] + spacing / 3};
		const float subject = sweep_subject_d_;
		st_.phase = FocusPhase::Idle;
		sweep_start(fine, 3, pts_[b], subject, false, t);
		return;
	}
	const bool at_low = bi == 0, at_high = bi == npts_ - 1;
	const float nd = clampd(pts_[b] + (at_low ? -spacing : spacing));
	bool dup = false;
	for (int k = 0; k < npts_; k++) {
		dup = dup || std::fabs(pts_[k] - nd) < 1e-3f;
	}
	if ((at_low || at_high) && extended_ < p_.sweep_extend && npts_ < kMaxPts && !dup) {
		extended_++;
		pts_[npts_] = nd;
		sum_[npts_] = sum2_[npts_] = 0;
		nsamp_[npts_] = 0;
		st_.sweep_index = npts_;
		npts_++;
		want(nd, true);
		return;
	}
	// The reference is the point the sweep was centred on (the stereo
	// distance), found by value: at a range end it is the end point itself.
	int c = 0;
	for (int k = 1; k < npts_; k++) {
		if (std::fabs(pts_[k] - sweep_centre_d_) < std::fabs(pts_[c] - sweep_centre_d_)) {
			c = k;
		}
	}
	float final_d = pts_[c];
	if (b != c) {
		const double n = std::max(1, p_.samples_per_step);
		const double se = std::sqrt(var[b] / n + var[c] / n);
		const double gain = mean[b] - mean[c];
		if (gain > p_.min_gain * mean[c] && gain > p_.noise_sigmas * se) {
			final_d = pts_[b];
			if (bi > 0 && bi < npts_ - 1) {
				// Parabola through the best and its neighbours.
				const double sl = mean[order[bi - 1]], sr = mean[order[bi + 1]], sb = mean[b];
				const double den = sl - 2.0 * sb + sr;
				if (den < 0) {
					const double off = 0.5 * (sl - sr) / den;
					final_d += (float)std::max(-0.5, std::min(0.5, off)) * spacing;
				}
			}
			st_.sweeps_kept++;
		}
	}
	final_d = clampd(final_d);
	if (stereo_usable()) {
		st_.offset_d = std::max(-1.0f, std::min(1.0f, final_d - clampd(sweep_subject_d_)));
	}
	offset_ref_d_ = sweep_subject_d_;
	have_offset_ref_ = true;
	st_.refined = true;
	st_.coarse = false;
	st_.phase = FocusPhase::Idle;
	st_.sweep_index = -1;
	npts_ = 0;
	want(final_d, true);
}

FocusRequest
FocusController::step(const FocusInput &in)
{
	if (!caps_.can_focus) {
		return FocusRequest();
	}
	if (in.have_sharp) {
		last_sharp_seen_t_ = in.t; // a sweep needs a sharpness window to measure on
	}
	// Subject stability.
	if (in.have_subject) {
		if (stable_since_ < 0 || std::fabs(in.subject_d - stable_ref_d_) > p_.stable_band_d) {
			stable_ref_d_ = in.subject_d;
			stable_since_ = in.t;
		}
	} else {
		stable_since_ = -1;
	}
	const bool stable = stable_since_ >= 0 && in.t - stable_since_ >= p_.stable_s;

	// A new subject: the refinement (or the search) belonged to the old one.
	if (in.have_subject && (!have_offset_ref_ || std::fabs(in.subject_d - offset_ref_d_) > p_.subject_change_d)) {
		if (have_offset_ref_) {
			st_.refined = false;
			st_.offset_d = 0;
		}
		offset_ref_d_ = in.subject_d;
		have_offset_ref_ = true;
	}

	// A tap: the tapped subject, once, in any mode.
	if (tap_pending_ && in.have_subject) {
		tap_pending_ = false;
		if (st_.phase == FocusPhase::Sweeping) {
			st_.phase = FocusPhase::Idle; // superseded by the tap (no return to the old centre)
			st_.sweep_index = -1;
			st_.sweeps_aborted++;
			npts_ = 0;
		}
		st_.refined = false;
		st_.offset_d = 0;
		offset_ref_d_ = in.subject_d;
		have_offset_ref_ = true;
		beyond_since_ = -1;
		if (stereo_usable()) {
			if (st_.mode == FocusMode::Manual) {
				manual_d_ = clampd(in.subject_d);
			}
			want(in.subject_d, true);
		} else {
			stable_since_ = in.t - p_.stable_s; // UNCALIBRATED: search now
		}
	}

	if (st_.mode == FocusMode::Linked) {
		if (st_.phase == FocusPhase::Sweeping) {
			if (in.recording || !in.have_subject || std::fabs(in.subject_d - sweep_subject_d_) > p_.abort_d) {
				sweep_abort(&in);
			} else {
				sweep_step(in);
			}
		}
		if (st_.phase != FocusPhase::Sweeping && in.have_subject) {
			if (stereo_usable()) {
				const float target = clampd(in.subject_d + (st_.refined ? st_.offset_d : 0.0f));
				const float ref = have_wish_ ? wish_d_ : target_d();
				if (std::fabs(target - ref) > p_.deadband_d) {
					if (beyond_since_ < 0) {
						beyond_since_ = in.t;
					}
					if (in.t - beyond_since_ >= p_.persist_s) {
						want(target, false);
						beyond_since_ = -1;
					}
				} else {
					beyond_since_ = -1;
				}
			}
			// Never while recording: the stereo estimate only.
			const bool can_search = !in.recording && !st_.refined && stable && !sent_pending_ &&
			                        in.t - sent_t_ >= p_.settle_s && refine_enabled() &&
			                        in.t - last_sharp_seen_t_ < 0.5;
			if (can_search && stereo_usable()) {
				const float c = target_d();
				const float pts[3] = {c - p_.sweep_step_d, c, c + p_.sweep_step_d};
				sweep_start(pts, 3, c, in.subject_d, false, in.t);
			} else if (can_search) {
				// UNCALIBRATED: the whole range, coarse, then fine around the best.
				const int n = std::max(3, std::min(p_.coarse_points, kMaxPts));
				float pts[kMaxPts];
				for (int k = 0; k < n; k++) {
					pts[k] = caps_.nearest_d * (float)k / (float)(n - 1);
				}
				sweep_start(pts, n, target_d(), in.subject_d, true, in.t);
			}
		}
	}

	if (st_.phase == FocusPhase::Settling && in.t - sent_t_ >= p_.settle_s) {
		const bool there = in.have_lens && std::fabs(in.lens_d - st_.commanded_d) < 0.08f;
		if (there || in.t - sent_t_ >= p_.settle_timeout_s) {
			st_.phase = FocusPhase::Idle;
		}
	}
	return emit(in.t);
}

} // namespace dxrcam
