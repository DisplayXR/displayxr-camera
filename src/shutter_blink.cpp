// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "shutter_blink.h"

#include <algorithm>

namespace dxrcam {

namespace {
double
ease_out(double x)
{
	x = std::min(1.0, std::max(0.0, x));
	return 1.0 - (1.0 - x) * (1.0 - x) * (1.0 - x);
}
} // namespace

//! The closed veil, as if it were never released.
float
ShutterBlink::level(double t) const
{
	const double dt = t - press_t_;
	const double closed = from_ + (kPeak - from_) * ease_out(dt / kCloseS);
	return (float)(closed + (kHold - kPeak) * ease_out((dt - kRelaxAtS) / kRelaxS));
}

void
ShutterBlink::press(double t)
{
	from_ = veil(t);
	active_ = true;
	stalled_ = false;
	settled_ = false;
	opened_ = Opened::NotYet;
	press_t_ = t;
	release_t_ = -1;
}

void
ShutterBlink::new_frame(double t)
{
	if (held()) {
		if (t - std::max(last_frame_t_, press_t_) >= kStallGapS) {
			stalled_ = true; // the pause ends with this very frame
		}
		if (stalled_ || settled_) {
			release_t_ = std::max(t, press_t_ + kMinHoldS);
			opened_ = stalled_ ? Opened::AfterStall : Opened::AfterSettled;
		}
	}
	last_frame_t_ = t;
}

void
ShutterBlink::settled(double)
{
	if (held()) {
		settled_ = true; // the next new frame opens it
	}
}

float
ShutterBlink::veil(double t)
{
	if (!active_) {
		return 0.0f;
	}
	if (t < press_t_) {
		t = press_t_; // the clock went back
	}
	if (release_t_ < 0) {
		if (t - std::max(last_frame_t_, press_t_) >= kStallGapS) {
			stalled_ = true;
		}
		if (t - press_t_ >= kTimeoutS) {
			release_t_ = press_t_ + kTimeoutS;
			opened_ = Opened::Timeout;
		}
	}
	if (release_t_ < 0 || t < release_t_) {
		return level(t);
	}
	const float from = level(release_t_);
	const double x = (t - release_t_) / kOpenS;
	if (x >= 1.0) {
		active_ = false;
		return 0.0f;
	}
	return (float)(from * (1.0 - ease_out(x)));
}

} // namespace dxrcam
