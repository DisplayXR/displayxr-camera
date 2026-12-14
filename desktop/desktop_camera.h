// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What every camera of the desktop app has in common: a CameraFeed
 *         (src/camera_feed.h) that a capture thread publishes frames into, the
 *         states a plugged-in camera goes through and the card the UI shows for
 *         them. UsbCamera and FakeCamera are the two there are; the runtime's
 *         XR_DXR_stereo_camera can be a third (it already is a CameraFeed:
 *         src/camera_stream.h).
 */

#pragma once

#include "camera_feed.h"
#include "sbs_frame.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dxrcam {

enum class DesktopCameraState : uint32_t
{
	NoCamera,          //!< none is plugged in (that the app may open)
	NotChosen,         //!< cameras are there, none looks stereo: the user picks
	Opening,
	WaitingPermission, //!< the system is asking the user
	Streaming,
	Stalled,           //!< open, and no picture arrives
	Lost,              //!< unplugged
	Denied,            //!< the system's camera permission is off
	InUse,             //!< another app holds it
	Failed,
};

//! What the card's button does.
enum class DesktopCardAction : uint32_t
{
	None,
	Rescan,       //!< look for cameras again (and open what is found)
	Retry,        //!< open the same camera again
	Choose,       //!< open the picker
	OpenSettings, //!< the system's camera privacy page
};

struct DesktopCard
{
	std::string message, button;
	DesktopCardAction action = DesktopCardAction::None;
	CameraPhase phase = CameraPhase::Starting;
	bool busy = false; //!< a progress mark, no card
};
DesktopCard
desktop_card(DesktopCameraState s, const std::string &camera_name);

const char *
desktop_state_name(DesktopCameraState s);

//! The camera's frame as it arrives, both eyes in it: "3840 × 2160 · 60 fps".
//! Never a size one eye was stretched to.
std::string
stream_text(uint32_t frame_w, uint32_t frame_h, float fps);

//! The rate to show: the mode's, or the measured one (0 = not yet) when the
//! camera clearly delivers another (a webcam in the dark).
float
shown_rate(float mode_fps, float measured_fps);

/*!
 * Why SDL took an open camera away. On Windows it does so whenever reading
 * fails, and a camera another program streams from fails at the first read:
 * a camera that has not given one picture is in use, not unplugged.
 */
DesktopCameraState
state_after_removal(bool had_picture, bool windows);

class DesktopCamera : public CameraFeed
{
public:
	typedef std::function<void(const std::shared_ptr<const CpuStereoFrame> &)> FrameSink;

	// CameraFeed (any thread)
	std::shared_ptr<const CpuStereoFrame>
	latest() const override;
	CameraStats
	stats() const override;

	DesktopCameraState
	state() const;
	std::string
	name() const;
	//! Any thread; in force from the next frame, which starts a new stream
	//! (stream_generation): the convergence starts over on the new picture.
	void
	set_layout(EyeLayout layout, bool swap_eyes);
	//! The layout in force (never Auto), for the camera's frame size.
	EyeLayout
	layout_in_force() const;
	//! The camera's own frame, pixels (0: none yet), and its nominal rate.
	void
	frame_size(uint32_t *w, uint32_t *h, float *fps) const;
	//! Mean time publish() took to copy a frame since the last call, ms (0: no frame).
	double
	take_copy_ms();
	//! Called on the capture thread with every published frame (the recorder).
	void
	set_frame_sink(FrameSink sink);

	//! The state when no camera is open (the app sets it: NoCamera / NotChosen).
	void
	set_state(DesktopCameraState s, const std::string &detail = std::string());

protected:
	//! A new camera is being opened: a new stream, state Opening.
	void
	begin_stream(const std::string &name, uint32_t frame_w, uint32_t frame_h, float fps);
	//! One frame, taken at @p t_ns (mono_now_ns clock). The capture thread.
	void
	publish(const Nv12View &frame, int64_t t_ns);

private:
	std::shared_ptr<CpuStereoFrame>
	take_buffer(); //!< under mutex_

	mutable std::mutex mutex_;
	std::shared_ptr<const CpuStereoFrame> latest_;
	std::vector<std::shared_ptr<CpuStereoFrame>> pool_;
	DesktopCameraState state_ = DesktopCameraState::NoCamera;
	std::string name_, detail_;
	EyeLayout layout_ = EyeLayout::Auto;
	bool swap_ = false;
	bool new_stream_ = true; //!< the next frame starts a stream
	uint64_t generation_ = 0, index_ = 0;
	uint32_t w_ = 0, h_ = 0;
	float rate_ = 0;
	int64_t fps_t0_ = 0;
	uint32_t fps_n_ = 0;
	float fps_ = 0;
	FrameSink sink_;
	int64_t copy_ns_ = 0;
	uint32_t copy_n_ = 0;
};

} // namespace dxrcam
