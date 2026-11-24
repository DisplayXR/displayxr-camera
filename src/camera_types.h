// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Plain data about the camera and its pair (no OpenXR, no Vulkan), shared
 *         by the source, the convergence, the UI state and the host tests.
 */

#pragma once

#include "view_math.h"

#include <cstdint>
#include <string>

namespace dxrcam {

//! Rectified pinhole model of the pair (XrStereoCameraCalibrationDXR with
//! output RECTIFIED): one focal length, one cy, a pure +x baseline.
struct RectifiedCalibration
{
	bool valid = false;
	uint32_t eye_w = 0, eye_h = 0; //!< the image these numbers describe
	float fx = 0, fy = 0;
	float cx_left = 0, cx_right = 0, cy = 0;
	float baseline_mm = 0;
	uint32_t generation = 0; //!< bumps when the runtime's rectification changed
};

struct StereoTimestamps
{
	uint64_t frame_index = 0;
	int64_t left_ns = 0;  //!< CLOCK_MONOTONIC; start of exposure when exposure_time
	int64_t right_ns = 0; //!< same clock; equal to left_ns when the source has one stamp per pair
	bool exposure_time = false;
};

//! Where the camera is (camera_controller.h decides; ui_inputs.h maps it onto the UI).
enum class CameraPhase : uint32_t
{
	Starting,             //!< nothing asked yet, or opening
	WaitingForPermission, //!< the app does not hold CAMERA
	WaitingForRuntime,    //!< xrStartStereoCameraStreamDXR in flight: the runtime's consent dialog
	Streaming,            //!< frames arrive
	Suspended,            //!< open, no frames (not yet, or the runtime said SUSPENDED / WAITING)
	Unavailable,          //!< the camera does not open now (retried with back-off)
	Stopped,              //!< the user stopped camera sharing: waits for "Start camera"
	Refused,              //!< consent refused / permission off / sharing disabled: waits for the user
	NoSource,             //!< the runtime offers no 3D camera at all
};

struct CameraInfo
{
	uint64_t id = 0;
	std::string name;
	uint64_t flags = 0;
	int32_t state = 0;
	uint32_t eye_w = 0, eye_h = 0;
	float max_rate = 0, baseline_mm = 0, hfov_deg = 0;
	int32_t orientation_deg = -1; //!< XrStereoCameraOrientationDXR, -1 = unknown
	bool
	front() const
	{
		return (flags & 0x2u) != 0; // XR_STEREO_CAMERA_USER_FACING_BIT_DXR
	}
};

struct CameraStats
{
	bool streaming = false;
	CameraPhase phase = CameraPhase::Starting;
	std::string status = "starting"; //!< one line for the HUD
	CameraInfo camera;          //!< the open (or last opened) camera
	Facing facing = Facing::Rear;        //!< the camera the user wants
	Facing streaming_facing = Facing::Rear; //!< the camera actually open (valid while open)
	bool open = false;
	std::string card_message;   //!< the camera card (camera_controller.h); empty when streaming
	std::string card_action;    //!< its button label; empty = no button
	uint32_t card_on_action = 0; //!< CardAction
	uint64_t stream_generation = 0; //!< bumps on the first frame of every new stream
	float fps = 0;             //!< acquired by this app, last second
	float source_fps = 0;      //!< the service's stats
	float service_delivered_fps = 0;
	float mean_latency_ms = 0; //!< capture time -> acquire, last second
	uint64_t frames = 0;
	uint64_t index_gaps = 0;
	RectifiedCalibration calib;
	uint32_t extent_w = 0, extent_h = 0;
};

} // namespace dxrcam
