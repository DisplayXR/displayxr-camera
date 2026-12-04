// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Plain data about the camera and its pair (no OpenXR, no Vulkan), shared
 *         by the source, the convergence, the UI state and the host tests.
 */

#pragma once

#include "camera_modes.h"
#include "refinement.h"
#include "stereo_rectify.h"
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
	uint32_t source = 0;     //!< XrStereoCameraCalibrationSourceDXR (spec v8; 0 = unknown)
};

//! The capture state of one frame (XrStereoCameraCaptureResultDXR, spec v8).
//! Fields without their flag are unknown (a v7 runtime reports none).
struct CaptureResult
{
	bool has_focus_distance = false;
	float focus_d = 0;            //!< dioptres (in the unit the camera's focus calibration says)
	bool has_focus_state = false;
	uint32_t focus_state = 0;     //!< XrStereoCameraFocusStateDXR
	bool has_exposure = false;
	int64_t exposure_ns = 0;
	bool has_iso = false;
	uint32_t iso = 0;
	bool has_eye_times = false;   //!< only when the source stamps each lens itself
	int64_t eye_ns[2] = {0, 0};   //!< CLOCK_MONOTONIC, start of exposure per eye
};

//! What the camera's controls can do (XrStereoCameraControlCapabilitiesDXR).
struct ControlCaps
{
	uint64_t controls = 0;    //!< XrStereoCameraControlFlagsDXR
	uint64_t focus_modes = 0; //!< bit (1 << XrStereoCameraFocusModeDXR)
	float nearest_d = 0;      //!< 0 = fixed focus
	uint32_t focus_calibration = 0; //!< 0 uncalibrated, 1 approximate, 2 calibrated
	float ev_min = 0, ev_max = 0, ev_step = 0;
	float default_d = -1;     //!< < 0 = the source focuses itself / unknown
	bool
	can_focus() const //!< MANUAL focus at a distance, on a lens that focuses
	{
		return (controls & 0x3u) == 0x3u && (focus_modes & (1u << 3)) != 0 && nearest_d > 0;
	}
	bool
	has_ev() const
	{
		return (controls & 0x8u) != 0 && ev_step > 0 && ev_max > ev_min;
	}
	bool
	has_metering() const
	{
		return (controls & 0x4u) != 0;
	}
};

//! Where the app's controls stand with the runtime.
enum class ControlState : uint32_t
{
	None,        //!< nothing set (or no controls on this camera)
	Applied,     //!< the last set succeeded: this app holds the camera's controls
	Held,        //!< XR_ERROR_STEREO_CAMERA_CONTROL_HELD_DXR: another app in front holds them
	Withheld,    //!< frames withheld (background / locked): re-applied when they resume
	Unsupported, //!< the runtime refused a field (logged once)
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
	WaitingForRuntime,    //!< opening (calibration read + xrStartStereoCameraStreamDXR): the runtime's consent dialog may come (CameraStats::consent_dialog_possible)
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
	//! Opening, and no start of this run was allowed yet: the runtime's consent
	//! dialog may come. False for a reopen after an allowed start (it answers
	//! from that decision), and never set by a calibration re-read on a live stream.
	bool consent_dialog_possible = false;
	//! The camera is starting or switching and there is nothing for the user to
	//! do: the UI shows a small progress mark, not a card (CameraCard::busy).
	bool busy = false;
	bool can_flip = true;   //!< the runtime lists cameras of both facings (flip button shown)
	bool has_front = true;  //!< a front camera is listed (the "Use front camera" offer)
	float fps = 0;             //!< acquired by this app, last second
	float source_fps = 0;      //!< the service's stats
	float service_delivered_fps = 0;
	float mean_latency_ms = 0; //!< capture time -> acquire, last second
	uint64_t frames = 0;
	uint64_t index_gaps = 0;
	RectifiedCalibration calib; //!< what the frames the app shows are (the app's rectification on the RAW path)
	uint32_t extent_w = 0, extent_h = 0;

	// Spec v8.
	bool v8 = false;             //!< the runtime offers modes / controls / stills
	bool raw_path = false;       //!< RAW frames rectified by the app (else the runtime's RECTIFIED stream)
	std::string path_why;        //!< why this path (one line)
	ModeDesc mode;               //!< the stream's mode (the default on v7)
	bool mode_chained = false;   //!< asked for explicitly
	// The sizes the user can choose (Pro panel), for the open camera; w == 0 = none.
	ModeDesc full_mode;          //!< Video Full: the largest STREAM mode
	ModeDesc smooth_mode;        //!< Video Smooth (none: the option is hidden)
	ModeDesc still_mode;         //!< Photo Full: the full still (none: Fast photos only, the option is hidden)
	RawCalibration raw_calib;    //!< RAW path: the runtime's RAW calibration of the stream's mode
	Rectification rect;          //!< RAW path: the rectification applied (incl. the vertical refinement: rect.v_offset / v_slope)
	RefinementReport refinement; //!< RAW path: the service's latest vertical refinement, as reported
	bool refinement_applied = false; //!< ... and whether the app applies it (refinement.h policy)
	ControlCaps caps;
	ControlState controls = ControlState::None;
	bool gpu_frames = false;     //!< the stream delivers hardware buffers (spec v9 §5.10)
	std::string transport;       //!< the stream's transport and why, for the HUD / log
	CaptureResult result;        //!< the newest frame's
	float first_frame_ms = 0;    //!< start -> first frame of the current stream
	float ring_copy_ms = 0;      //!< ring -> app copy per frame, mean of the last second
};

} // namespace dxrcam
