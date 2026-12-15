// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Recording a video, everything but the encoding: from the press of
 *         the button to the line that says where the clip went. It names the
 *         file, opens the microphone for the length of the clip, brings each
 *         camera frame to the clip's size on a thread of its own, and ends the
 *         clip properly when the user, the camera, the disk or the app ends it.
 *         No window and no SDL in it: tests/test_clip_session.cpp.
 *
 * Main thread, unless a function says otherwise.
 */

#pragma once

#include "camera_feed.h"
#include "capture_meta.h"
#include "clip_recorder.h"
#include "microphone.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace dxrcam {

struct ClipSetup
{
	std::string folder;
	std::string camera;   //!< its name
	std::string software; //!< this app
	float fps = 30;          //!< the camera format's
	float measured_fps = 0;  //!< what it delivered just before; 0 = not known
	MicChoice mic;
};

//! A clip of @p frames from the first to the last in @p duration_s has clearly
//! fewer than the camera's rate: under 85 %. Not said of less than a second.
bool
clip_too_slow(uint64_t frames, double duration_s, double camera_fps);

enum class ClipPhase : uint32_t
{
	Idle,
	WaitingMic, //!< the system is asking about the microphone: the clip starts with the answer
	Recording,
	Saving, //!< ended; the file is being completed
};

struct ClipNotice
{
	std::string text;
	double seconds = 4;
};

class ClipSession
{
public:
	ClipSession(std::unique_ptr<ClipRecorder> recorder, std::unique_ptr<Microphone> microphone);
	//! finish()es. No thread may be in push() any more: stop the camera first.
	~ClipSession();

	/*!
	 * Record what the camera delivers, @p now being its latest frame. Without a
	 * usable microphone the clip has no sound and a notice says why. false: @p why.
	 */
	bool
	start(const ClipSetup &setup, const std::shared_ptr<const CpuStereoFrame> &now, std::string *why);
	//! Ends the clip (or the wait for the microphone); returns at once.
	void
	stop();
	//! The camera thread, every frame: never waits.
	void
	push(const std::shared_ptr<const CpuStereoFrame> &frame, const ConvergenceSnapshot &conv);
	//! Every UI frame. @p camera_live: it is delivering; else the clip ends, and is saved.
	void
	poll(bool camera_live);
	//! The app is leaving: ends a clip and waits until it is saved, and for a repair in progress.
	void
	finish();

	ClipPhase
	phase() const
	{
		return phase_;
	}
	double
	elapsed_s() const;

	//! The next line for the user. false: none.
	bool
	take_notice(ClipNotice *out);
	//! A clip was saved since the last call.
	bool
	take_saved(std::string *path);

	//! Once, at the start: complete the recordings in @p folder that a crash cut
	//! off, on a thread of its own. Notices say how it went; a file that cannot
	//! be repaired stays where it is.
	void
	repair_interrupted(const std::string &folder);

	Microphone &
	microphone()
	{
		return *mic_;
	}

private:
	bool
	begin(std::string *why);
	void
	end(const std::string &because);
	void
	complete();
	void
	worker();
	void
	say(const std::string &text, double seconds);

	std::unique_ptr<ClipRecorder> rec_;
	std::unique_ptr<Microphone> mic_;
	ClipPhase phase_ = ClipPhase::Idle;
	ClipSetup setup_;
	int64_t picture_delay_ns_ = 0; //!< of setup_.camera: a frame's time is when it arrived
	std::shared_ptr<const CpuStereoFrame> first_; //!< the frame start() was given
	std::string because_; //!< why the clip ended, when the user did not end it
	bool want_sound_ = false, sound_ = false, mic_lost_ = false;
	std::string saved_;

	struct Item
	{
		std::shared_ptr<const CpuStereoFrame> frame;
		ConvergenceSnapshot conv;
	};
	std::mutex mutex_; //!< the queue and what push() looks at
	std::condition_variable cv_;
	std::deque<Item> queue_;
	bool taking_ = false, draining_ = false;
	uint64_t stream_ = 0; //!< the camera stream the clip is of
	uint32_t frame_w_ = 0, frame_h_ = 0;
	float pixel_aspect_ = 1;
	uint64_t taken_ = 0, dropped_ = 0;
	std::atomic<bool> changed_{false}, drained_{false}, take_sound_{false};
	std::thread worker_;

	std::thread repair_;
	std::mutex notice_mutex_;
	std::deque<ClipNotice> notices_;
};

} // namespace dxrcam
