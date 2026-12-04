// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Vertical refinement policy and ramp, see refinement.h.
 */

#include "refinement.h"

#include <cmath>
#include <cstdio>

namespace dxrcam {

bool
refinement_accepted(const RefinementReport &r, const RefinementPolicy &p, std::string *why)
{
	auto no = [&](const char *w) {
		if (why != nullptr) {
			*why = w;
		}
		return false;
	};
	if (!r.present) {
		return no("the runtime reports no refinement (older than spec 5.9)");
	}
	if (!r.valid) {
		return no("not fitted yet (VALID clear)");
	}
	const bool rich = r.matches >= p.min_matches;
	const bool confirmed = r.matches >= p.min_matches_low && r.windows >= p.min_windows_low &&
	                       std::fabs(r.residual_px) <= p.max_residual_px;
	if (!rich && !confirmed) {
		return no(r.windows < p.min_windows_low ? "few row matches: waiting for a second window to confirm"
		                                        : "too few row matches, or the residual does not confirm the estimate");
	}
	const float f = r.measured_f > 0 ? r.measured_f : 1000.0f;
	if (!std::isfinite(r.A) || !std::isfinite(r.B) || std::fabs(r.A) * f > p.max_offset_px ||
	    std::fabs(r.B) > p.max_slope) {
		return no("outside the estimator's own range");
	}
	if (why != nullptr) {
		*why = "accepted";
	}
	return true;
}

void
CorrectionRamp::start(float from_a, float from_b, float to_a, float to_b, uint32_t frames)
{
	if (left_ > 0) {
		from_a = ca_; // mid-ramp: from where the picture is now
		from_b = cb_;
	}
	fa_ = from_a;
	fb_ = from_b;
	ta_ = to_a;
	tb_ = to_b;
	ca_ = from_a;
	cb_ = from_b;
	n_ = frames > 0 ? frames : 1;
	left_ = n_;
}

bool
CorrectionRamp::step(float *a, float *b)
{
	if (left_ == 0) {
		*a = ta_;
		*b = tb_;
		return false;
	}
	left_--;
	const float t = (float)(n_ - left_) / (float)n_;
	const float s = t * t * (3.0f - 2.0f * t); // smoothstep: no jerk at either end
	ca_ = fa_ + (ta_ - fa_) * s;
	cb_ = fb_ + (tb_ - fb_) * s;
	*a = ca_;
	*b = cb_;
	return left_ > 0;
}

RefinementReport
RefinementMemory::choose(uint64_t camera_id, const RefinementReport &now)
{
	if (now.valid) {
		has_ = true;
		camera_ = camera_id;
		last_ = now;
		last_.paused = false;
		last_.from_memory = false;
		return now;
	}
	if (now.paused && has_ && camera_ == camera_id) {
		RefinementReport r = last_;
		r.paused = true;
		r.from_memory = true;
		return r;
	}
	return now;
}

std::string
describe(const RefinementReport &r)
{
	char b[360];
	if (!r.present) {
		return "no refinement from the runtime";
	}
	if (r.paused && !r.valid) {
		return "paused (the camera's frames are in GPU-only buffers; nothing fitted before the pause)";
	}
	std::snprintf(b, sizeof(b),
	              "%s: offset %+.6f (%+.2f px at f %.1f, %ux%u) slope %+.6f, residual %+.3f px, matches %u, windows %u, "
	              "updates %u",
	              r.from_memory ? "paused, the last fit read for this camera"
	              : r.paused && r.valid ? "VALID (paused, the runtime's last fit)"
	              : r.valid   ? "VALID"
	                          : "not valid",
	              r.A, r.A * r.measured_f, r.measured_f, r.measured_w, r.measured_h, r.B,
	              r.residual_px, r.matches, r.windows, r.updates);
	return b;
}

} // namespace dxrcam
