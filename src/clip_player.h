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
 * Decode paths. Hardware (when the device imports Android hardware buffers):
 * the decoder renders into an AImageReader and each frame is its buffer,
 * sampled by the GPU where it lies (no copy). The tablet measured why: a
 * 3840x1440 clip decodes at 13-14 fps through ByteBuffers (the copy out of the
 * decoder's tiled layout) against its own 25-30. CPU (the fallback): ByteBuffer
 * output, the decoder's NV12 / I420 / flexible semi-planar layout repacked into
 * a tight NV12 frame.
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
	open(int fd, bool has_static_conv, float static_conv, bool hardware, std::string *error);
	bool
	hardware() const
	{
		return hardware_.load();
	}
	/*!
	 * The decoder could not be brought up, or it ended the stream without a
	 * picture: @p error says why (the Review screen shows it, with a retry).
	 */
	bool
	failed(std::string *error) const;

	/*!
	 * Close @p p on a thread of its own (joining the decoder threads takes a
	 * few ms). wait_for_closes() returns once every such close finished (or
	 * after @p timeout_ms): the next player's decoder must not compete with a
	 * dying one for the hardware (a 3840x1440 HEVC decoder is a scarce thing).
	 */
	static void
	close_async(std::unique_ptr<ClipPlayer> p);
	static bool
	wait_for_closes(int timeout_ms);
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

	//! Measurements since the last call (log lines).
	struct Stats
	{
		uint32_t shown = 0, decoded = 0, dropped = 0;
		float av_ms = 0;       //!< the sound ahead (+) of the clock, last measured (minus the output latency)
		float residual_ms = 0; //!< the sound ahead (+) of the PICTURE (which follows the sound), last measured
	};
	Stats
	take_stats();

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
	std::atomic<bool> hardware_{false};   //!< the video thread may fall back to CPU frames
	std::atomic<bool> audio_active_{false}; //!< sound is being presented (the picture follows it)
	int64_t last_pts_us_ = -1;            //!< the last video sample's time (exact seeks clamp to it)
	std::atomic<int> codec_state_{0};     //!< 0 starting, 1 decoding, -1 failed
	std::string codec_error_;             //!< mutex_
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
	Stats stats_;                                       //!< mutex_
	double seek_t_ = 0;                                 //!< mutex_: when the last seek was asked
	bool seek_logged_ = true;                           //!< mutex_
	//! mutex_: the picture follows the sound: frames are picked at clock + this
	//! (the audio output's latency, measured on the device's timestamps, <= 0).
	int64_t av_follow_us_ = 0;
	std::thread video_thread_, audio_thread_;
};

} // namespace dxrcam
