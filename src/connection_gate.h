// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Who may use the instance's IPC connection right now.
 *
 * The session and the camera share ONE connection: the Khronos loader allows
 * one XrInstance per process (OpenXR-SDK release-1.1.63
 * src/loader/loader_core.cpp:240-246), and the runtime runs one call at a time
 * on a connection. xrStartStereoCameraStreamDXR and
 * xrGetStereoCameraCalibrationDXR can block for the runtime's consent dialog
 * (up to 60 s). The camera worker takes the gate around those calls; the
 * render thread enters it once per frame iteration and, while a blocking call
 * is in flight or waiting, makes no OpenXR call at all.
 *
 * What that means on screen: NOTHING can be drawn by this session meanwhile
 * (every frame needs xrWaitFrame / xrEndFrame on the gated connection). The
 * camera worker therefore lets the render thread present ~0.4 s of frames
 * showing the "Waiting for camera permission" card before it takes the gate
 * (CameraStream::set_frame_counter); the runtime's consent dialog then covers
 * the app, and the last presented frame stays under it.
 *
 * Writer-preferring: a pending blocking call keeps new frames out, so it
 * cannot be starved. Host-tested (tests/test_gate.cpp).
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace dxrcam {

class ConnectionGate
{
public:
	//! Render thread: true = go ahead (call leave_frame() after); false = do not touch the connection.
	bool
	try_enter_frame()
	{
		std::lock_guard<std::mutex> lk(m_);
		if (blocking_ || waiting_ > 0) {
			return false;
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
	begin_blocking_call()
	{
		std::unique_lock<std::mutex> lk(m_);
		waiting_++;
		cv_.wait(lk, [this] { return readers_ == 0 && !blocking_; });
		waiting_--;
		blocking_ = true;
	}
	void
	end_blocking_call()
	{
		std::lock_guard<std::mutex> lk(m_);
		blocking_ = false;
		cv_.notify_all();
	}
	bool
	blocked() const
	{
		std::lock_guard<std::mutex> lk(m_);
		return blocking_ || waiting_ > 0;
	}

private:
	mutable std::mutex m_;
	std::condition_variable cv_;
	int readers_ = 0;
	int waiting_ = 0;
	bool blocking_ = false;
};

} // namespace dxrcam
