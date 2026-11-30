// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the viewfinder tells the UI each frame: the host-owned state the
 *         UI module (camui, PR #4) draws. Every field maps onto a camui::State
 *         field of the same name (see the table in the PR / below); the debug
 *         HUD prints the same struct until camui is merged.
 *
 *   UiInputs                     camui::State
 *   camera_name                  camera_name
 *   can_flip                     can_flip
 *   capture_text                 capture_text
 *   viewer_tracked               viewer_tracked
 *   can_focus                    can_focus
 *   camera_status                camera_status
 *   camera_message/_action/_action_hidden   camera_message / camera_action / camera_action_hidden
 *   reticle.{visible,x,y,distance_m,locked,serial}   reticle.*  (x, y: canvas; see below)
 *   meter.{visible,comfort_far,comfort_near,scene_far,scene_near,screen}  meter.*
 *   warning.{kind,suggest_m,offer_front_camera}       warning.*
 *
 * Reticle x, y are normalised to the CANVAS (the whole surface the picture
 * fills). camui normalises to its picture rect (the surface left of the rail);
 * convert with that rect at integration (same pixels, different origin/scale).
 *
 * Depth meter: fractions of the bar, 0 = FAR end (top), 1 = NEAR end (bottom),
 * on the ON-SCREEN disparity x = d - c (eye widths, what the viewer feels):
 * 0 at the screen plane, > 0 in front. With the runtime's comfort bounds
 * front f and behind b (meter_fraction):
 *
 *   x = -1.5 b .. f   -> 0 .. kMeterBoxEnd (0.75), one linear scale: the far
 *                        overshoot (half a bound), the comfortable box and the
 *                        screen tick keep their true proportions;
 *   x = f .. 3 f      -> 0.75 .. 1: the NEAR warn zone, a quarter of the bar
 *                        (105 px of 420), so "too near" fills visibly;
 *   x >= 3 f, or the nearest content beyond the meter's search
 *   (ConvStatus::near_saturated)  -> pegged at 1.
 *
 * Before this the bar was +-1.5 bounds each way: the near warn zone was a
 * sixth of the bar and pegged at 1.5 f.
 */

#pragma once

#include "camera_types.h"
#include "capture_settings.h"
#include "convergence.h"
#include "focus_controller.h"
#include "view_math.h"

#include <cstdint>
#include <string>

namespace dxrcam {

enum class UiCameraStatus : uint32_t
{
	Live,
	Paused,               //!< the runtime suspended frames (tracking, lock screen, background)
	Unavailable,          //!< no camera / an error
	WaitingForPermission, //!< the app's CAMERA permission, or the runtime's consent dialog
};

enum class UiWarning : uint32_t
{
	None,
	TooNear, //!< the nearest content sits in front of the comfort bound even at the best convergence
	TooDeep, //!< the scene's depth range is wider than the comfort zone
};

struct UiReticle
{
	bool visible = false;
	float x = 0.5f, y = 0.5f; //!< canvas, 0..1
	float distance_m = 0;     //!< <= 0: none
	//! The distance as the meter writes it (depth_math.h meter_distance_label,
	//! so the reticle and the SCREEN label agree); empty = use distance_m.
	std::string distance_text;
	bool locked = false;
	uint32_t serial = 0;
};

struct UiMeter
{
	bool visible = false;
	float comfort_far = 0, comfort_near = 1;
	float scene_far = 0, scene_near = 1;
	float screen = 0.5f;
	//! The scene ends' distances from the camera (depth_math.h
	//! meter_distance_label); empty = no label (no calibration).
	std::string near_label, far_label;
	//! The screen plane's distance beside SCREEN (depth_math.h
	//! meter_screen_label, from the APPLIED convergence); empty = hidden.
	std::string screen_label;
};

struct UiWarningState
{
	UiWarning kind = UiWarning::None;
	float suggest_m = 0;
	bool offer_front_camera = false;
};

//! The focus as the UI shows it (pro panel, reticle label).
struct UiFocus
{
	bool camera_focuses = false;  //!< the camera offers MANUAL focus (ControlCaps::can_focus)
	bool held_elsewhere = false;  //!< another app in front holds the camera's controls
	FocusMode mode = FocusMode::Linked;
	bool has_distance = false;
	float distance_m = 0;         //!< where the lens is (reported, else commanded); INFINITY allowed
	bool relative = false;        //!< UNCALIBRATED lens: its units are not distances (no label)
};

struct UiInputs
{
	std::string camera_name;  //!< "Rear camera" / "Front camera" (the UI's words; no device names)
	std::string capture_text; //!< "1920 × 1440 per eye": the STREAM's size (its mode)
	SizeOffer sizes;          //!< the capture sizes the open camera offers (the chip shows the NEXT capture's, camui_state.h)
	std::string exposure_text; //!< "1/30 s · ISO 725" (the pro panel's chip); empty = unknown
	bool viewer_tracked = false;
	bool can_flip = true; //!< both facings listed (the flip button); false on a one-facing device
	bool can_focus = false; //!< the camera focuses AND this app may drive it (not held elsewhere)
	bool focus_held_elsewhere = false;
	FocusMode focus_mode = FocusMode::Linked;
	bool has_focus_distance = false;
	float focus_m = 0;
	bool focus_relative = false; //!< no distances: a relative slider, no labels
	bool plane_clamped = false;  //!< Manual focus: its plane was clamped to the comfort bounds
	bool has_ev = false; //!< the camera takes exposure compensation
	float ev_min = 0, ev_max = 0;
	UiCameraStatus camera_status = UiCameraStatus::Unavailable;
	std::string camera_message; //!< the camera card's sentence (camera_controller.h)
	std::string camera_action;  //!< its button label
	bool camera_action_hidden = true;
	bool camera_busy = false; //!< starting / switching: a progress mark, not the card (CameraStats::busy)
	UiReticle reticle;
	UiMeter meter;
	UiWarningState warning;
	// Not in camui::State, for the HUD / logs.
	std::string status_detail;
	float convergence = 0;
	bool convergence_valid = false;
};

struct UiSources
{
	CameraStats camera;
	ConvStatus conv;
	float applied_convergence = 0;
	bool convergence_valid = false;
	bool viewer_tracked = false;
	ViewParams view;           //!< the frame's view parameters (reticle mapping)
	uint32_t reticle_serial = 0;
	UiFocus focus;
	//! The stream whose picture is on screen this frame (invalid = none): the
	//! chips name it, so they change at the same frame as the picture. Without
	//! a picture they name the camera the user asked for.
	StreamIdentity shown;
	uint32_t shown_w = 0, shown_h = 0;
};

UiInputs
build_ui_inputs(const UiSources &s);

//! The SCREEN distance changes its text at most this often (s).
constexpr double kScreenLabelMinIntervalS = 0.25;

/*!
 * Keeps a label steady: a new text replaces the shown one at most every
 * @p min_interval_s; appearing (shown empty) and hiding (next empty) take
 * effect at once. The host holds one per label across frames.
 */
class LabelThrottle
{
public:
	explicit LabelThrottle(double min_interval_s = kScreenLabelMinIntervalS) : m_min(min_interval_s) {}
	const std::string &
	update(const std::string &next, double now_s);
	const std::string &
	shown() const
	{
		return m_shown;
	}

private:
	double m_min;
	std::string m_shown;
	double m_t = -1e18;
};

//! Where the comfortable box ends on the bar (its near edge).
constexpr float kMeterBoxEnd = 0.75f;
//! The near warn zone spans front .. kMeterNearPeg * front.
constexpr float kMeterNearPeg = 3.0f;
//! TOO NEAR when the nearest content is this far past the front bound (a clear margin, not a flicker at the edge).
constexpr float kTooNearMargin = 1.2f;

//! Bar position (0 far .. 1 near) of an on-screen disparity, for the given comfort bounds (see the file comment).
float
meter_fraction(float on_screen_d, float front, float behind);

} // namespace dxrcam
