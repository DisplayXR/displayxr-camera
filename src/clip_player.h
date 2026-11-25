// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Clip playback for the Review screen (Android NDK media): the
 *         side-by-side HEVC track decoded to NV12 frames (CPU buffers, uploaded
 *         by ReviewSource), the AAC track decoded to AAudio, the timed metadata
 *         track read once into a ClipTimeline (per-frame convergence,
 *         FORMAT.md §3.3), a wall-clock PlaybackClock as the master.
 *
 * Threads: a video thread (extractor -> decoder -> frame queue of 3) and, when
 * the clip has sound, an audio thread (extractor -> decoder -> blocking
 * AAudio writes). Both restart from the clock's position on play / seek, so
 * sound and picture start together; over a clip a few minutes long the drift
 * between the wall clock and the audio device stays far below a frame.
 * Control calls (play, pause, seek) and frame() come from the render thread.
 *
 * Decode path: ByteBuffer output (no Surface), the decoder's NV12 / I420 /
 * flexible semi-planar layout repacked into a tight NV12 frame. Simple and
 * device-independent; a hardware-buffer import (no CPU copy) is the later
 * optimisation if the tablet's measurement asks for it.
 */
#pragma once

#include "review_model.h"
#include "review_source.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace dxrcam {

class ClipPlayer
{
public:
	ClipPlayer() = default;
	~ClipPlayer();
	ClipPlayer(const ClipPlayer &) = delete;
	ClipPlayer &operator=(const ClipPlayer &) = delete;

	/*!
	 * Open the clip on @p fd (taken: closed by the player). Reads the tracks
	 * and the metadata, starts the decoder paused at 0 (its first frame comes
	 * shortly). @p static_conv: the clip's XMP convergence (the fallback).
	 */
	bool
	open(int fd, bool has_static_conv, float static_conv, std::string *error);
	//! Stop the threads and release everything (blocking, bounded).
	void
	close();

	void
	play();
	void
	pause();
	//! Seek to @p s. @p exact: decode up to that frame (the scrub ended); else
	//! show the nearest earlier key frame at once (while scrubbing).
	void
	seek(double s, bool exact);

	double
	duration() const
	{
		return duration_s_;
	}
	double
	position() const;
	bool
	playing() const;
	bool
	has_audio() const
	{
		return has_audio_;
	}
	uint32_t
	eye_w() const
	{
		return frame_w_ / 2;
	}
	uint32_t
	eye_h() const
	{
		return frame_h_;
	}
	const ClipTimeline &
	timeline() const
	{
		return timeline_;
	}

	//! Render thread, every frame: advance the clock and return the frame to
	//! show now (the latest decoded one due), or null before the first.
	std::shared_ptr<const ClipFrame>
	frame();

private:
	void
	video_main();
	void
	audio_main();
	void
	read_metadata(int fd);
	double
	now_s() const;

	int fd_ = -1;
	int64_t length_ = 0;
	double duration_s_ = 0;
	uint32_t frame_w_ = 0, frame_h_ = 0;
	bool has_audio_ = false;
	ClipTimeline timeline_;

	mutable std::mutex mutex_;
	std::condition_variable cv_;
	PlaybackClock clock_;                               //!< mutex_
	std::deque<std::shared_ptr<ClipFrame>> queue_;      //!< mutex_: decoded, presentation order
	std::shared_ptr<const ClipFrame> shown_;            //!< mutex_
	uint64_t seek_gen_ = 1;                             //!< mutex_: bumps on every seek (the video re-seeks)
	uint64_t audio_gen_ = 1;                            //!< mutex_: bumps on play and seek (the audio restarts there)
	double seek_to_ = 0;                                //!< mutex_
	bool seek_exact_ = true;                            //!< mutex_
	uint64_t serial_ = 0;                               //!< mutex_
	std::atomic<bool> quit_{false};
	std::thread video_thread_, audio_thread_;
};

} // namespace dxrcam
