// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The seam for recording video: what the app needs of a recorder, in
 *         the terms of the recorder library (dxrcam::desktop::Recorder), which
 *         clip_recorder_ffmpeg.cpp wraps call for call. The app draws no PHOTO / VIDEO
 *         switch and no record button while make_clip_recorder() returns null,
 *         which is what clip_recorder_none.cpp does.
 *
 * The app does everything around it (clip_session.h): it gives frames of the
 * size and the square pixels the file has, and it owns the microphone and
 * pushes the sound.
 *
 * Threads, as in the library: push_video() and push_audio() may each come from
 * their own thread, copy what they are given and never wait for the encoder or
 * the disk; push_video() does the size and the colour too, which takes a while. start(), request_stop(), finished(), stop() and stats() may be
 * called from any thread. Both timestamps are of one clock (mono_now_ns()).
 */

#pragma once

#include "dxrmedia/metadata.h"
#include "dxrmedia/video.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dxrcam {

struct ClipConfig
{
	std::string path;                //!< UTF-8, ends in "_sbs.mp4", a name nobody has yet
	uint32_t eye_w = 0, eye_h = 0;   //!< one eye in the file: even, square pixels
	double fps = 30;                 //!< nominal; frames keep their capture times
	bool audio = false;              //!< push_audio() will be called
	dxrmedia::StereoMeta stereo;     //!< the clip's static metadata, as for a photo
};

//! Full side-by-side NV12, left | right, BT.601 full range. Only read during push_video().
struct ClipFrame
{
	const uint8_t *y = nullptr;
	size_t y_pitch = 0;
	const uint8_t *uv = nullptr;
	size_t uv_pitch = 0;
	//! 0: the planes have the clip's size. Else the rows of a half side-by-side
	//! frame, which the recorder makes half as high.
	uint32_t half_sbs_rows = 0;
	int64_t timestamp_ns = 0; //!< its capture
	dxrmedia::FrameMeta meta; //!< the convergence the preview suggests at that moment
};

//! Interleaved stereo at 48 kHz. Only read during push_audio().
struct ClipSound
{
	const float *data = nullptr;
	size_t frames = 0;        //!< samples per channel
	int64_t timestamp_ns = 0; //!< capture of the first one
};

struct ClipStats
{
	double duration_s = 0;
	std::string problem; //!< the clip ended by itself (disk full, encoder): stop() has the outcome
};

struct ClipResult
{
	bool ok = false;     //!< @ref path is a finished clip
	std::string path;    //!< the clip; when !ok, the interrupted recording that was kept, if any
	std::string error;   //!< why there is no clip (readable)
	std::string warning; //!< the clip is fine, but ended early, has no sound...
	uint64_t frames = 0, frames_dropped = 0;
};

class ClipRecorder
{
public:
	virtual ~ClipRecorder() = default;
	//! false: @p why.
	virtual bool
	start(const ClipConfig &config, std::string *why) = 0;
	virtual void
	push_video(const ClipFrame &frame) = 0;
	//! Accepted from start() on.
	virtual void
	push_audio(const ClipSound &sound) = 0;
	//! Ends the clip without waiting.
	virtual void
	request_stop() = 0;
	//! stop() would return at once.
	virtual bool
	finished() const = 0;
	//! Ends the clip if it still runs and waits until the file is complete.
	virtual ClipResult
	stop() = 0;
	virtual ClipStats
	stats() const = 0;

	//! Recordings in @p folder that a crash or a power cut interrupted.
	virtual std::vector<std::string>
	find_interrupted(const std::string &folder) = 0;
	//! Completes one; on failure the file is left as it was. Takes its time; any thread.
	virtual ClipResult
	recover(const std::string &recording) = 0;
};

//! Null: this build cannot record.
std::unique_ptr<ClipRecorder>
make_clip_recorder();

} // namespace dxrcam
