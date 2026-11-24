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
 *    what the convergence filter itself resolves: its dead band is 0.003 eye
 *    widths, and on the rear pair (f/W ~0.77, B = 25 mm) d = D f B / W gives
 *    0.003 / 0.0193 = 0.16 D. Finer requests would chase filter noise.
 *  - persist_s 0.30: a subject change must hold three convergence probes
 *    (10 Hz) before the lens moves: a passing hand does not refocus.
 *  - sweep_step_d 0.20, three points (+-1 step), up to two extensions: the
 *    lens' calibration is APPROXIMATE (docs/STAGE0.md), so the stereo distance
 *    may be off by a fraction of a dioptre; +-0.2 D brackets that, and each
 *    step stays inside the stream's depth of field, so the viewfinder barely
 *    breathes. Five steps at most, ~0.45 s each: under 2.5 s.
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

void
FocusController::want(float d, bool immediate)
{
	d = clampd(d);
	have_wish_ = true;
	wish_d_ = d;
	wish_immediate_ = wish_immediate_ || immediate;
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
	wish_immediate_ = false;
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
	if (st_.phase == FocusPhase::Sweeping) {
		sweep_abort();
	}
	st_.mode = m;
	beyond_since_ = -1;
	tap_pending_ = false;
	if (m == FocusMode::Manual) {
		manual_d_ = target_d(); // the slider starts where the lens is
	} else if (m == FocusMode::Lock) {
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
	wish_immediate_ = false;
	last_send_t_ = -1e9;
	sent_t_ = -1e9;
	beyond_since_ = -1;
	stable_since_ = -1;
	tap_pending_ = false;
	npts_ = 0;
	changed_while_rec_ = false;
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
FocusController::sweep_begin(const FocusInput &in)
{
	const float c = clampd(target_d());
	npts_ = 0;
	const float cand[3] = {c - p_.sweep_step_d, c, c + p_.sweep_step_d};
	for (float x : cand) {
		const float d = clampd(x);
		bool dup = false;
		for (int i = 0; i < npts_; i++) {
			dup = dup || std::fabs(pts_[i] - d) < 1e-3f;
		}
		if (!dup) {
			pts_[npts_] = d;
			score_[npts_] = 0;
			nsamp_[npts_] = 0;
			npts_++;
		}
	}
	if (npts_ < 2) {
		npts_ = 0;
		return; // a lens with no range to sweep
	}
	extended_ = 0;
	sweep_subject_d_ = in.subject_d;
	st_.sweep_index = 0;
	st_.phase = FocusPhase::Sweeping;
	st_.sweeps++;
	want(pts_[0], true);
}

void
FocusController::sweep_abort()
{
	st_.phase = FocusPhase::Idle;
	st_.sweep_index = -1;
	st_.sweeps_aborted++;
	npts_ = 0;
}

void
FocusController::sweep_step(const FocusInput &in)
{
	const int i = st_.sweep_index;
	if (i < 0 || i >= npts_ || sent_pending_ || std::fabs(st_.commanded_d - pts_[i]) > 1e-3f) {
		return; // the step's request has not gone out yet
	}
	const double since = in.t - sent_t_;
	const bool lens_there = in.have_lens && std::fabs(in.lens_d - pts_[i]) < 0.08f &&
	                        in.lens_state != LensState::Searching;
	const bool settled = since >= p_.settle_s && (lens_there || since >= p_.settle_timeout_s);
	if (!settled || !in.have_sharp || in.sharp_capture_t < sent_t_ + p_.settle_s) {
		return; // only frames exposed after the lens settled count
	}
	score_[i] += in.sharp;
	if (++nsamp_[i] < p_.samples_per_step) {
		return;
	}
	score_[i] /= (float)nsamp_[i];
	if (i + 1 < npts_) {
		st_.sweep_index = i + 1;
		want(pts_[i + 1], true);
		return;
	}
	// All points measured: the best, in distance order.
	int order[kMaxPts];
	for (int k = 0; k < npts_; k++) {
		order[k] = k;
	}
	std::sort(order, order + npts_, [&](int a, int b) { return pts_[a] < pts_[b]; });
	int bi = 0;
	for (int k = 1; k < npts_; k++) {
		if (score_[order[k]] > score_[order[bi]]) {
			bi = k;
		}
	}
	const bool at_low = bi == 0, at_high = bi == npts_ - 1;
	if ((at_low || at_high) && extended_ < p_.sweep_extend && npts_ < kMaxPts) {
		const float nd = clampd(pts_[order[bi]] + (at_low ? -p_.sweep_step_d : p_.sweep_step_d));
		bool dup = false;
		for (int k = 0; k < npts_; k++) {
			dup = dup || std::fabs(pts_[k] - nd) < 1e-3f;
		}
		if (!dup) {
			extended_++;
			pts_[npts_] = nd;
			score_[npts_] = 0;
			nsamp_[npts_] = 0;
			st_.sweep_index = npts_;
			npts_++;
			want(nd, true);
			return;
		}
	}
	// The centre (where the stereo estimate put the lens) is point 1 of the first three.
	const int centre = npts_ >= 2 ? 1 : 0;
	const float centre_score = score_[centre];
	float final_d = pts_[centre];
	const float bs = score_[order[bi]];
	if (bs > centre_score * (1.0f + p_.min_gain)) {
		final_d = pts_[order[bi]];
		if (bi > 0 && bi < npts_ - 1) {
			// Parabola through the best and its neighbours (equal spacing in a sweep).
			const float sl = score_[order[bi - 1]], sr = score_[order[bi + 1]];
			const float den = sl - 2.0f * bs + sr;
			if (den < 0) {
				const float off = 0.5f * (sl - sr) / den;
				final_d += std::max(-0.5f, std::min(0.5f, off)) * p_.sweep_step_d;
			}
		}
		st_.sweeps_kept++;
	}
	final_d = clampd(final_d);
	st_.offset_d = std::max(-1.0f, std::min(1.0f, final_d - clampd(sweep_subject_d_)));
	offset_ref_d_ = sweep_subject_d_;
	st_.refined = true;
	changed_while_rec_ = false;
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
	// Recording: a sweep only after the subject changed.
	if (in.recording && !was_recording_) {
		changed_while_rec_ = false;
		offset_ref_d_ = in.have_subject ? in.subject_d : offset_ref_d_;
	}
	was_recording_ = in.recording;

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

	// A new subject: the refinement offset belonged to the old one.
	if (in.have_subject && std::fabs(in.subject_d - offset_ref_d_) > p_.subject_change_d) {
		if (in.recording) {
			changed_while_rec_ = true;
		}
		st_.refined = false;
		st_.offset_d = 0;
		offset_ref_d_ = in.subject_d;
	}

	// A tap: the tapped subject's distance, once, in any mode.
	if (tap_pending_ && in.have_subject) {
		tap_pending_ = false;
		if (st_.phase == FocusPhase::Sweeping) {
			sweep_abort();
		}
		st_.refined = false;
		st_.offset_d = 0;
		offset_ref_d_ = in.subject_d;
		beyond_since_ = -1;
		if (st_.mode == FocusMode::Manual) {
			manual_d_ = clampd(in.subject_d);
		}
		want(in.subject_d, true);
	}

	if (st_.mode == FocusMode::Linked) {
		if (st_.phase == FocusPhase::Sweeping) {
			if (!in.have_subject || std::fabs(in.subject_d - sweep_subject_d_) > p_.abort_d) {
				sweep_abort();
				if (in.have_subject) {
					want(in.subject_d, true);
				}
			} else {
				sweep_step(in);
			}
		}
		if (st_.phase != FocusPhase::Sweeping && in.have_subject) {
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
			if (p_.refine && !st_.refined && stable && !sent_pending_ && in.t - sent_t_ >= p_.settle_s &&
			    (!in.recording || changed_while_rec_)) {
				sweep_begin(in);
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
