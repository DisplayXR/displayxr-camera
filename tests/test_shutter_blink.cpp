// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The shutter blink (src/shutter_blink.h): closes at the press, opens on the
// first new camera frame after the still, never later than the timeout.
#include "check.h"
#include "shutter_blink.h"

#include <initializer_list>

using namespace dxrcam;
using B = ShutterBlink;

namespace {
const double kDt = 1.0 / 60; // the render loop

struct Run
{
	double press_t = 0;
	double closed_at = -1; //!< first frame at >= 0.9 kPeak
	double clear_at = -1;  //!< first frame back at 0 after the press
	float max = 0;
	bool rose_again = false; //!< the veil went up after it started opening
	B::Opened opened = B::Opened::NotYet;
	double held = 0;
};

/*!
 * One still on a 60 Hz render loop. The camera delivers a frame every
 * @p cam_dt except inside [pause0, pause1) after the press; the capture stage
 * settles @p settle_at after the press (< 0: never).
 */
Run
shoot(double cam_dt, double pause0, double pause1, double settle_at, bool camera_alive = true)
{
	B b;
	Run r;
	double t = 100.0, next_cam = t;
	bool settled = false, opening = false;
	float prev = 0;
	// The viewfinder runs for a while first.
	for (int i = 0; i < 30; i++, t += kDt) {
		if (camera_alive && t >= next_cam) {
			b.new_frame(t);
			next_cam += cam_dt;
		}
		CHECK(b.veil(t) == 0.0f && !b.active());
	}
	r.press_t = t;
	b.press(t);
	for (int i = 0; i < 180; i++, t += kDt) {
		const double dt = t - r.press_t;
		if (!settled && settle_at >= 0 && dt >= settle_at) {
			settled = true;
			b.settled(t);
		}
		if (camera_alive && t >= next_cam) {
			if (dt >= pause0 && dt < pause1) {
				// the sensor is elsewhere: nothing comes
			} else {
				b.new_frame(t);
			}
			next_cam += cam_dt;
		}
		const float v = b.veil(t);
		CHECK(v >= 0.0f && v <= B::kPeak + 1e-4f);
		r.max = v > r.max ? v : r.max;
		if (r.closed_at < 0 && v >= 0.9f * B::kPeak) {
			r.closed_at = dt;
		}
		if (b.opened() != B::Opened::NotYet && dt >= b.held_s()) { // opening: only down from here
			if (opening && v > prev + 1e-5f) {
				r.rose_again = true;
			}
			opening = true;
		}
		if (i > 0 && r.clear_at < 0 && v == 0.0f) {
			r.clear_at = dt;
		}
		prev = v;
	}
	CHECK(!b.active());
	r.opened = b.opened();
	r.held = b.held_s();
	return r;
}
} // namespace

int
main()
{
	// Idle: nothing drawn, whatever the camera does.
	{
		B b;
		CHECK(b.veil(1.0) == 0.0f && !b.active() && !b.held());
		b.new_frame(1.0);
		b.settled(1.1);
		CHECK(b.veil(1.2) == 0.0f && !b.active());
	}

	// A still that does not pause the stream and settles at once (a Fast
	// photo, the front pair, a refused request): a blink, and no wait added.
	for (double cam : {1.0 / 30, 1.0 / 59}) {
		const Run r = shoot(cam, 0, 0, 0.0);
		CHECK(r.closed_at >= 0 && r.closed_at <= 0.05); // closed within three frames
		CHECK(r.opened == B::Opened::AfterSettled);
		CHECK(r.held >= B::kMinHoldS - 1e-9 && r.held <= B::kMinHoldS + 1.0 / 30 + kDt);
		CHECK(r.clear_at > 0 && r.clear_at <= 0.30);
		CHECK(!r.rose_again);
	}

	// A Full photo on a sensor that leaves its preview mode: frames go on for
	// 60 ms, stop for 0.4 s, come back; the still is ready at 0.7 s. The veil
	// opens on the first frame after the pause, not at the 0.7 s and not before
	// the pause ends.
	{
		const Run r = shoot(1.0 / 59, 0.06, 0.46, 0.70);
		CHECK(r.closed_at >= 0 && r.closed_at <= 0.05);
		CHECK(r.opened == B::Opened::AfterStall);
		CHECK(r.held >= 0.46 - 1e-9 && r.held <= 0.46 + 1.0 / 59 + kDt + 1e-9);
		CHECK(r.clear_at <= r.held + B::kOpenS + 2 * kDt);
		CHECK(!r.rose_again);
	}
	// The same pause starting only 0.2 s after the press: frames flowing before
	// it do not open the veil (the still has not settled).
	{
		const Run r = shoot(1.0 / 30, 0.20, 0.60, 0.75);
		CHECK(r.opened == B::Opened::AfterStall);
		CHECK(r.held >= 0.60 - 1e-9 && r.held <= 0.60 + 1.0 / 30 + kDt + 1e-9);
	}
	// A still the runtime takes without pausing the stream (0.4 s): held until
	// it has its pixels, then the next frame.
	{
		const Run r = shoot(1.0 / 30, 0, 0, 0.40);
		CHECK(r.opened == B::Opened::AfterSettled);
		CHECK(r.held >= 0.40 - 1e-9 && r.held <= 0.40 + 1.0 / 30 + 2 * kDt);
	}

	// Failures never leave the screen dark: the stream never comes back, the
	// still never settles, or there is no camera at all. Opening starts at the
	// timeout, exactly, and the veil is gone kOpenS later.
	for (int c = 0; c < 3; c++) {
		const Run r = c == 0   ? shoot(1.0 / 30, 0.05, 1e9, 0.3)   // paused for good
		              : c == 1 ? shoot(1.0 / 30, 0, 0, -1)         // never settles, frames flow
		                       : shoot(1.0 / 30, 0, 0, -1, false); // no camera frames at all
		CHECK(r.opened == B::Opened::Timeout);
		CHECK_NEAR(r.held, B::kTimeoutS, 1e-9);
		CHECK(r.clear_at > 0 && r.clear_at <= B::kTimeoutS + B::kOpenS + 2 * kDt);
		CHECK(!r.rose_again);
	}

	// The shape: closed dark, a long hold relaxes to the dim (the held picture
	// shows through), never below it while held.
	{
		B b;
		b.new_frame(9.99);
		b.press(10.0);
		CHECK(b.veil(10.0) == 0.0f); // the press frame itself: nothing yet, no jump
		CHECK_NEAR(b.veil(10.0 + B::kCloseS), B::kPeak, 1e-4);
		CHECK_NEAR(b.veil(10.0 + B::kRelaxAtS), B::kPeak, 1e-4);
		const float mid = b.veil(10.0 + B::kRelaxAtS + B::kRelaxS);
		CHECK_NEAR(mid, B::kHold, 1e-4);
		CHECK_NEAR(b.veil(10.6), B::kHold, 1e-4);
		CHECK(b.held());
		// A second press while it is up starts from where the veil is: no jump.
		b.press(10.6);
		CHECK_NEAR(b.veil(10.6), B::kHold, 1e-4);
		CHECK(b.veil(10.6 + B::kCloseS) > B::kHold);
		// The clock going back does not break it.
		CHECK(b.veil(5.0) >= 0.0f);
	}

	return CHECK_DONE();
}
