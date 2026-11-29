// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Who may use the instance's IPC connection right now.
 *
 * The session and the camera share ONE connection: the Khronos loader allows
 * one XrInstance per process (OpenXR-SDK release-1.1.63
 * src/loader/loader_core.cpp:240-246), and the runtime runs one call at a time
 * on a connection. A render-thread call made while the camera worker is inside
 * a slow runtime call therefore waits behind it, inside the IPC client, where
 * nothing can see or bound the wait.
 *
 * WHICH CAMERA CALLS CAN BE SLOW. XR_DXR_stereo_camera §7.1 makes
 * xrStartStereoCameraStreamDXR and xrGetStereoCameraCalibrationDXR consent
 * points: the runtime runs its whole consent decision on EVERY one of them
 * (ipc_server_stereo_camera.c consent_evaluate()), and when no stored decision
 * or "allow once" answers it (row 9), the call blocks for the runtime's dialog,
 * up to 60 s. Once a start of this process was allowed, rows 7 / 8 answer every
 * later call from the store with no dialog — so the calibration re-read on a
 * calibrationGeneration bump (the online vertical refinement, §5.9) is an
 * ordinary IPC round trip. It can still prompt if the user revokes the decision
 * while the stream runs, which is why it keeps the gate. Frame acquire/release
 * and stills are not consent points and do not take it.
 *
 * The camera worker takes the gate around those calls (begin_blocking_call,
 * naming the call and whether a dialog may come). The render thread enters it
 * once per frame iteration with enter_frame(): a call younger than the grace
 * period (~100 ms, a round trip) is waited out, so a calibration re-read costs
 * the frame loop that round trip and nothing more; only a call older than that
 * is a PAUSE, during which the render thread makes no OpenXR call at all and
 * keeps servicing its loop (window changes, quit).
 *
 * What a pause means on screen: NOTHING can be drawn by this session meanwhile
 * (every frame needs xrWaitFrame / xrEndFrame on the gated connection). Before
 * a call that may raise the dialog, the camera worker lets the render thread
 * present ~0.4 s of frames showing the "Waiting for camera permission" card
 * (CameraStream::blocking_call_begin); the runtime's dialog then covers the
 * app, and the last presented frame stays under it.
 *
 * Writer-preferring: a pending blocking call keeps new frames out, so it
 * cannot be starved. Host-tested (tests/test_gate.cpp).
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>

namespace dxrcam {

class ConnectionGate
{
public:
	using clock = std::chrono::steady_clock;

	//! The call that holds (or waits for) the connection.
	struct Holder
	{
		bool active = false;
		const char *what = "";  //!< the OpenXR call, e.g. "xrGetStereoCameraCalibrationDXR"
		bool may_prompt = false; //!< the runtime's consent dialog may come during it
		clock::time_point since{}; //!< when the camera worker asked for the gate
	};

	//! Render thread: true = go ahead (call leave_frame() after); false = do not touch the connection.
	bool
	try_enter_frame()
	{
		std::lock_guard<std::mutex> lk(m_);
		if (busy_locked()) {
			return false;
		}
		readers_++;
		return true;
	}

	/*!
	 * Render thread, once per frame iteration. Free connection: enters at once.
	 * Held by a camera call younger than @p grace: waits for it to end (a round
	 * trip, not a pause) and enters. Held by an older one (a pause): waits at
	 * most @p poll for it to end, then returns false so the loop can service
	 * its window and quit flags. true = call leave_frame() after.
	 */
	bool
	enter_frame(std::chrono::milliseconds grace, std::chrono::milliseconds poll)
	{
		std::unique_lock<std::mutex> lk(m_);
		if (busy_locked()) {
			const auto now = clock::now();
			const auto young_until = since_ + grace;
			const auto deadline = young_until > now + poll ? young_until : now + poll;
			if (!cv_.wait_until(lk, deadline, [this] { return !busy_locked(); })) {
				return false;
			}
		}
		readers_++;
		return true;
	}

	void
	leave_frame()
	{
		std::lock_guard<std::mutex> lk(m_);
		readers_--;
		cv_.notify_all();
	}

	//! Camera worker, around a call that may block. Waits for the frame in flight.
	void
	begin_blocking_call(const char *what = "a camera call", bool may_prompt = true)
	{
		std::unique_lock<std::mutex> lk(m_);
		waiting_++;
		if (waiting_ == 1 && !blocking_) {
			what_ = what;
			may_prompt_ = may_prompt;
			since_ = clock::now();
		}
		cv_.wait(lk, [this] { return readers_ == 0 && !blocking_; });
		waiting_--;
		blocking_ = true;
		what_ = what;
		may_prompt_ = may_prompt;
	}
	void
	end_blocking_call()
	{
		std::lock_guard<std::mutex> lk(m_);
		blocking_ = false;
		if (waiting_ > 0) {
			since_ = clock::now(); // the next waiter's call starts now
		}
		cv_.notify_all();
	}
	bool
	blocked() const
	{
		std::lock_guard<std::mutex> lk(m_);
		return busy_locked();
	}
	Holder
	holder() const
	{
		std::lock_guard<std::mutex> lk(m_);
		Holder h;
		h.active = busy_locked();
		if (h.active) {
			h.what = what_;
			h.may_prompt = may_prompt_;
			h.since = since_;
		}
		return h;
	}

private:
	bool
	busy_locked() const
	{
		return blocking_ || waiting_ > 0;
	}

	mutable std::mutex m_;
	std::condition_variable cv_;
	int readers_ = 0;
	int waiting_ = 0;
	bool blocking_ = false;
	const char *what_ = "";
	bool may_prompt_ = false;
	clock::time_point since_{};
};

//! The frame loop's one WARN when a pause starts (never per frame).
inline std::string
frame_pause_message(const ConnectionGate::Holder &h)
{
	char b[256];
	if (h.may_prompt) {
		std::snprintf(b, sizeof(b),
		              "frame loop paused: the camera is waiting for the runtime's consent dialog (%s)", h.what);
	} else {
		std::snprintf(b, sizeof(b), "frame loop paused: a camera call holds the runtime connection (%s)", h.what);
	}
	return b;
}

} // namespace dxrcam
