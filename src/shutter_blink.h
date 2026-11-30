// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The shutter blink: how dark the viewfinder is drawn around a still,
 *         without Android or Vulkan (host-tested).
 *
 * A still may pause the camera's stream (a sensor that leaves its preview
 * mode for one full read-out delivers nothing for a few tenths of a second).
 * A viewfinder that simply stops looks broken; one that closes like a shutter
 * and opens on the first new picture looks like a camera taking a photo.
 *
 * The blink is a dark veil over the picture, the same in both eyes, at the
 * screen plane (camui draws it; nothing here has depth). The frame loop is
 * never held: it keeps drawing the last camera frame under the veil.
 *
 *   press      the veil closes at once (kCloseS)
 *   hold       it stays closed until the stream is past the still, then
 *              relaxes to a dim so the held picture shows through a long hold
 *   release    it opens (kOpenS)
 *
 * The stream is past the still at the first NEW camera frame after either
 *   - a stall was seen (no new frame for kStallGapS since the press), or
 *   - the capture stage has its pixels or gave up (settled()): no pause can
 *     start after that.
 * A still that asks the runtime for nothing settles at the press and opens on
 * the next frame: the blink then lasts kMinHoldS + kOpenS and adds no wait.
 *
 * How strong: measured on the tablet, the first version (82 % for 75 ms) was
 * drawn and presented and still went unseen. Two reasons. A photo that does
 * not pause the stream was dark for four frames. And in a dim room the
 * picture is nearly black already: the veil took the screen's mean from
 * 12 % to 4 % of white. So the hold is longer and deeper, and camui draws a
 * white frame inside the picture's edge with the veil (seen on any picture).
 * During a full-resolution still the frame loop itself runs at ~10 frames a
 * second (gaps up to 0.1 s between frames), so nothing here is timed to less
 * than that.
 *
 * Whatever happens, the veil starts opening kTimeoutS after the press: a
 * stream that never comes back, or a still that never settles, cannot leave
 * the screen dark.
 *
 * Render thread only. Times are seconds on any monotonic clock.
 */

#pragma once

namespace dxrcam {

class ShutterBlink
{
public:
	static constexpr double kCloseS = 0.045;    //!< press -> closed
	static constexpr double kMinHoldS = 0.14;   //!< never opens earlier than this after the press
	static constexpr double kRelaxAtS = 0.22;   //!< a hold longer than this relaxes from kPeak to kHold ...
	static constexpr double kRelaxS = 0.18;     //!< ... over this long
	static constexpr double kOpenS = 0.16;      //!< release -> clear
	static constexpr double kStallGapS = 0.12;  //!< no new camera frame for this long = the stream paused
	static constexpr double kTimeoutS = 0.8;    //!< opens this long after the press at the latest
	static constexpr float kPeak = 0.92f;       //!< the closed shutter's opacity
	static constexpr float kHold = 0.66f;       //!< a long hold's opacity (the held picture shows)

	//! A still was started (the shutter).
	void
	press(double t);
	//! A camera frame that was not on screen before is drawn this frame. Call
	//! it always, blink or not: a stall is measured from the last one.
	void
	new_frame(double t);
	//! The capture stage has the still's pixels, or gave up on them.
	void
	settled(double t);
	//! The veil's opacity now, 0 (none) .. kPeak. Call once per frame.
	float
	veil(double t);
	//! A blink is running (closing, held or opening).
	bool
	active() const
	{
		return active_;
	}
	//! The running blink is held closed (not yet opening).
	bool
	held() const
	{
		return active_ && release_t_ < 0;
	}
	//! Why the last blink opened (the host logs it, once per still).
	enum class Opened
	{
		NotYet,
		AfterStall,   //!< a new frame after the stream paused
		AfterSettled, //!< a new frame after the capture stage had its pixels (no pause seen)
		Timeout,      //!< kTimeoutS: no new frame, or the still never settled
	};
	Opened
	opened() const
	{
		return opened_;
	}
	//! Press to the start of the opening, seconds (valid once opened() says why).
	double
	held_s() const
	{
		return release_t_ - press_t_;
	}

private:
	float
	level(double t) const;

	bool active_ = false;
	bool stalled_ = false, settled_ = false;
	Opened opened_ = Opened::NotYet;
	double press_t_ = 0;
	double last_frame_t_ = -1e9;
	double release_t_ = -1;
	float from_ = 0; //!< the veil at the press (a press during a blink does not jump)
};

} // namespace dxrcam
