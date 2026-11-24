// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Picture-tap detector, see touch.h.
 */

#include "touch.h"

#include <cmath>

namespace dxrcam {

void
PictureTapDetector::set_viewport(float width_px, float height_px, float density)
{
	w_ = width_px > 0 ? width_px : 1;
	h_ = height_px > 0 ? height_px : 1;
	dp_ = density > 0 ? density : 1;
}

void
PictureTapDetector::touch(const TouchEvent &e)
{
	switch (e.type) {
	case TouchType::Down:
		if (down_) {
			return; // one pointer drives it; further fingers are ignored
		}
		down_ = true;
		pointer_ = e.pointer_id;
		x0_ = e.x;
		y0_ = e.y;
		t0_ = e.t;
		moved_ = false;
		return;
	case TouchType::Move:
		if (down_ && e.pointer_id == pointer_ && std::hypot(e.x - x0_, e.y - y0_) > 8.0f * dp_) {
			moved_ = true;
		}
		return;
	case TouchType::Cancel:
		if (e.pointer_id == pointer_) {
			down_ = false;
			pointer_ = -1;
		}
		return;
	case TouchType::Up: {
		if (!down_ || e.pointer_id != pointer_) {
			return;
		}
		down_ = false;
		pointer_ = -1;
		if (moved_ || std::hypot(e.x - x0_, e.y - y0_) > 8.0f * dp_ || e.t - t0_ > 0.5) {
			return; // not a tap
		}
		Intent it;
		it.x = e.x / w_;
		it.y = e.y / h_;
		if (have_last_tap_ && e.t - last_tap_t_ <= 0.3 &&
		    std::hypot(e.x - last_tap_x_, e.y - last_tap_y_) <= 48.0f * dp_) {
			it.kind = IntentKind::DoubleTapPicture;
			have_last_tap_ = false; // a third tap starts over
		} else {
			it.kind = IntentKind::TapPicture;
			have_last_tap_ = true;
			last_tap_t_ = e.t;
			last_tap_x_ = e.x;
			last_tap_y_ = e.y;
		}
		out_.push_back(it);
		return;
	}
	}
}

std::vector<Intent>
PictureTapDetector::take_intents()
{
	std::vector<Intent> r;
	r.swap(out_);
	return r;
}

} // namespace dxrcam
