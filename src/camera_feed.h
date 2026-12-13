// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the viewfinder, the convergence measurement and the still
 *         capture need from a camera, whoever opens it.
 *
 * Two kinds implement it:
 *
 *  - CameraStream (camera_stream.h): the camera through the runtime,
 *    XR_DXR_stereo_camera. The only one on Android, where the app never opens
 *    a camera (CLAUDE.md rule 2);
 *  - the desktop app's own USB cameras and its synthetic ones
 *    (desktop/camera_usb.h, desktop/camera_fake.h).
 *
 * The frames are the same object on both: a side-by-side NV12 image, left lens
 * left, BT.601 full range. A desktop build whose runtime serves the extension
 * can use CameraStream's frames through the same interface later.
 *
 * No OpenXR, no platform header: every compiler takes this file.
 */

#pragma once

#include "camera_types.h"
#include "stereo_rectify.h"
#include "view_math.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace dxrcam {

//! One frame copied out of the ring (immutable once published).
/*!
 * A frame's bytes, never initialised or destroyed one by one. A
 * std::vector<uint8_t> value-initialises on resize and destroys element by
 * element, and in a Debug build (-O0) that is a call per byte: sizing a
 * 4096x3072-per-eye still (38 MB) took ~350 ms on the tablet, and freeing it
 * as long again. new[] / delete[] of uint8_t do neither in any build type.
 */
class FrameBytes
{
public:
	uint8_t *
	data() noexcept
	{
		return p_.get();
	}
	const uint8_t *
	data() const noexcept
	{
		return p_.get();
	}
	size_t
	size() const noexcept
	{
		return n_;
	}
	//! Exactly @p n bytes, contents unspecified (kept when the size does not change).
	void
	resize_uninit(size_t n)
	{
		if (n != n_) {
			p_.reset(n != 0 ? new uint8_t[n] : nullptr);
			n_ = n;
		}
	}

private:
	std::unique_ptr<uint8_t[]> p_;
	size_t n_ = 0;
};

struct CpuStereoFrame
{
	FrameBytes data; //!< Y plane, then the CbCr plane at uv_offset
	uint32_t width = 0;        //!< full side-by-side width
	uint32_t height = 0;
	uint32_t y_pitch = 0, uv_pitch = 0;
	size_t uv_offset = 0;
	bool rectified = true; //!< what the runtime says this frame is
	uint32_t calib_generation = 0;
	uint64_t stream_generation = 0; //!< the stream it came from (CameraStats::stream_generation)
	StreamIdentity id;              //!< generation + facing + orientation of that stream
	RectifiedCalibration calib;     //!< that stream's rectified calibration (rectified frames)
	StereoTimestamps time;
	CaptureResult result;   //!< spec v8; empty on v7
	//! RAW frames: the rectification the app applies to exactly these pixels
	//! (null for a frame that is already rectified).
	std::shared_ptr<const Rectification> rect;
	//! A hardware-buffer frame (spec v9): its pixels are on the GPU only
	//! (CameraStream::latest_gpu), data is empty, width / height are the
	//! stream mode's (the published eye may be s x larger, same aspect).
	bool gpu = false;
	/*!
	 * How much wider than one stored pixel's height the pixel really is: 1 for
	 * every camera the runtime delivers, 2 for a HALF side-by-side camera (each
	 * eye's picture squeezed to half its width). The preview shows the eye
	 * width * pixel_aspect wide; a still is written with square pixels
	 * (pixel_aspect.h).
	 */
	float pixel_aspect = 1.0f;
	//! A camera plugged into the computer (the desktop app): the file says
	//! dxr:Facing = external, and claims no alignment nobody measured.
	bool external = false;
};

/*!
 * One full-resolution still (spec v8 §5.7), copied out of its section. The
 * pixels are the source's (RAW on the RAW path: the capture stage rectifies
 * them with the same rectification as the viewfinder, capture_geometry.h).
 */
struct StillResult
{
	bool ok = false;
	std::string error;                    //!< why there is no still (the caller falls back)
	std::shared_ptr<CpuStereoFrame> frame; //!< NV12, side by side; frame->rect is null
	bool raw = false;                     //!< RAW pixels (else the runtime rectified them)
	RawCalibration raw_cal;               //!< RAW: the calibration of exactly these pixels
	RefinementReport refinement;          //!< the vertical refinement chained to it (for the record)
	RectifiedCalibration rect_cal;        //!< RECTIFIED: the pinhole of these pixels
	uint32_t source_flags = 0;            //!< XR_STEREO_CAMERA_STILL_SOURCE_*_BIT_DXR
	CaptureResult result;
	float latency_ms = 0;                 //!< request -> acquired and copied
	uint64_t stream_generation = 0;       //!< the stream it was asked of (CameraStats::stream_generation)
};

/*!
 * A camera as the rest of the app sees it: the newest frame, the frame held
 * over a switch, the facts about the stream, and (where the source has them)
 * full-resolution stills. Every call is safe from any thread.
 */
class CameraFeed
{
public:
	virtual ~CameraFeed() = default;

	//! The newest frame of the current stream; null while not streaming.
	virtual std::shared_ptr<const CpuStereoFrame>
	latest() const = 0;

	//! The last frame of a stream closed to open another one, to keep on
	//! screen meanwhile; null when there is none. Never measured or saved.
	virtual std::shared_ptr<const CpuStereoFrame>
	held() const
	{
		return nullptr;
	}

	virtual CameraStats
	stats() const = 0;

	//! Ask for a full-resolution still: a ticket, or 0 with the reason in @p why.
	//! A source without stills says so, and the photo is the stream frame.
	virtual uint64_t
	request_still(std::string *why)
	{
		if (why != nullptr) {
			*why = "this camera has no still mode";
		}
		return 0;
	}
	//! The still of @p ticket once it is there (ok or failed); false meanwhile.
	virtual bool
	take_still(uint64_t, StillResult *)
	{
		return false;
	}
	virtual void
	cancel_still(uint64_t)
	{
	}
};

} // namespace dxrcam
