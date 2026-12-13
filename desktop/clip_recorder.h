// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The seam for recording video. The app draws no PHOTO / VIDEO switch
 *         and no record button while make_clip_recorder() returns null, which is
 *         what clip_recorder_none.cpp does. A build with a recorder compiles
 *         another file in its place that wraps the recorder library (one clip at
 *         a time, encoding on its own threads); nothing else has to change here.
 *
 * Frames come straight from the camera's thread (DesktopCamera::set_frame_sink),
 * every one of them, whatever the viewfinder draws.
 */

#pragma once

#include "camera_feed.h"
#include "capture_meta.h"

#include <cstdint>
#include <memory>
#include <string>

namespace dxrcam {

struct ClipRequest
{
	std::string path; //!< UTF-8, a name nobody has yet (capture_file_name(time, true, n) in the pictures folder)
	//! One eye AS DELIVERED. With pixel_aspect 2 (a half side-by-side camera) the
	//! picture is twice as wide as its samples: the recorder makes the pixels
	//! square (the file has no field for anything else, displayxr-media
	//! docs/FORMAT.md), e.g. 1920x2160 samples -> 1920x1080 or 3840x2160.
	uint32_t eye_w = 0, eye_h = 0;
	float pixel_aspect = 1;
	float fps = 30;
	bool audio = true;       //!< the recorder opens the microphone
	std::string camera_name; //!< dxr:Camera
};

struct ClipStatus
{
	bool recording = false; //!< from start() until the file is complete or failed
	double elapsed_s = 0;
	bool done = false; //!< the last clip ended; @ref saved_path (or @ref error) is its outcome, until start()
	std::string saved_path;
	std::string error; //!< readable
};

class ClipRecorder
{
public:
	virtual ~ClipRecorder() = default;
	//! Main thread. false: @p why.
	virtual bool
	start(const ClipRequest &request, std::string *why) = 0;
	//! Camera thread; must not wait. @p conv: the suggested convergence of the moment.
	virtual void
	push(const std::shared_ptr<const CpuStereoFrame> &frame, const ConvergenceSnapshot &conv) = 0;
	//! Main thread; returns at once, status() says when the file is complete.
	virtual void
	stop() = 0;
	//! Main thread, every frame.
	virtual ClipStatus
	status() = 0;
};

//! Null: this build cannot record.
std::unique_ptr<ClipRecorder>
make_clip_recorder();

} // namespace dxrcam
