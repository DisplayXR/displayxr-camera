// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the capture stage needs from its host (main.cpp + the
 *         activity): publishing a finished file to the gallery, the
 *         last-capture thumbnail, a short shutter feedback, and the facts of
 *         the moment (device strings, wall clock). Any thread may call these.
 */

#pragma once

#include "capture_meta.h"
#include "camera_stream.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dxrcam {

//! A finished file in app-private storage, ready for MediaStore (DCIM/DisplayXR).
struct PublishRequest
{
	std::string path;         //!< the private file (deleted by the host once published)
	std::string display_name; //!< DXR_..._sbs.mp4 / DXR_....jpg
	std::string mime;         //!< image/jpeg, video/mp4
	bool video = false;
	int64_t date_taken_ms = 0;
};

enum class CaptureFeedback : int
{
	StillTaken = 1,     //!< the still is captured (the shutter sound + a tap)
	RecordingStarted = 2,
	RecordingStopped = 3,
	Failed = 4,         //!< nothing was saved
};

struct CaptureHost
{
	std::function<void(const PublishRequest &)> publish;
	//! The rail thumbnail of the capture at @p path (made before the file is published).
	std::function<void(const std::string &path, std::vector<uint8_t> rgba, uint32_t w, uint32_t h)> thumbnail;
	std::function<void(CaptureFeedback)> feedback;
	std::string make, model, software; //!< EXIF Make / Model / Software
	std::string dir;                    //!< app-private capture directory (created)
};

//! The moment of a capture, taken on the render thread at the shutter.
struct ShotContext
{
	std::shared_ptr<const CpuStereoFrame> frame; //!< the stream frame on screen: facing, orientation,
	                                             //!< calibration and rectification come from IT (frame->id, ->calib, ->rect)
	CameraStats cs;   //!< the camera's stats; only used when cs.stream_generation == frame->id.generation
	bool cs_matches = false; //!< cs describes the frame's own stream (else: no name, caps, RAW extrinsics)
	ConvergenceSnapshot conv; //!< Convergence::value_for_stream(frame's generation)
	uint32_t rotation_cw = 0; //!< view_math.h upright_rotation of that frame (its own stream's orientation)
	WallTime time;
	int64_t t_ns = 0;         //!< CLOCK_MONOTONIC at the shutter
	bool full_resolution = false; //!< Photo Full: ask the runtime for the full still (else Fast: this frame; capture_settings.h)
	//! The shape (width / height) the stored eyes are cut to: the screen's when
	//! the viewfinder filled it (capture_settings.h capture_crop_aspect), so the
	//! capture holds what was framed; 0 = the camera's whole picture.
	double crop_aspect = 0;
};

} // namespace dxrcam
