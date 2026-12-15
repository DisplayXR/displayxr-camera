// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The desktop cameras' common part, see desktop_camera.h.
 */

#include "desktop_camera.h"

#include <cmath>
#include <cstdio>

#include "log.h"
#include "mono_clock.h"

namespace dxrcam {

const char *
desktop_state_name(DesktopCameraState s)
{
	switch (s) {
	case DesktopCameraState::NoCamera: return "no camera";
	case DesktopCameraState::NotChosen: return "no camera chosen";
	case DesktopCameraState::Opening: return "opening";
	case DesktopCameraState::WaitingPermission: return "waiting for permission";
	case DesktopCameraState::Streaming: return "streaming";
	case DesktopCameraState::Stalled: return "no picture";
	case DesktopCameraState::Lost: return "unplugged";
	case DesktopCameraState::Denied: return "permission denied";
	case DesktopCameraState::InUse: return "in use by another app";
	case DesktopCameraState::Failed: return "failed";
	}
	return "?";
}

std::string
stream_text(uint32_t frame_w, uint32_t frame_h, float fps)
{
	if (frame_w == 0 || frame_h == 0) {
		return std::string();
	}
	char b[64];
	int n = std::snprintf(b, sizeof(b), "%u \xC3\x97 %u", frame_w, frame_h);
	if (fps >= 0.5f) {
		std::snprintf(b + n, sizeof(b) - (size_t)n, " \xC2\xB7 %d fps", (int)(fps + 0.5f));
	}
	return b;
}

float
shown_rate(float mode_fps, float measured_fps)
{
	if (measured_fps <= 0 || (mode_fps > 0 && std::fabs(measured_fps - mode_fps) <= 0.1f * mode_fps)) {
		return mode_fps;
	}
	return measured_fps;
}

DesktopCameraState
state_after_removal(bool had_picture, bool windows)
{
	return windows && !had_picture ? DesktopCameraState::InUse : DesktopCameraState::Lost;
}

DesktopCard
desktop_card(DesktopCameraState s, const std::string &camera)
{
	const std::string name = camera.empty() ? std::string("The camera") : camera;
	DesktopCard c;
	c.phase = CameraPhase::Unavailable;
	switch (s) {
	case DesktopCameraState::Streaming: c.phase = CameraPhase::Streaming; break;
	case DesktopCameraState::Opening:
		c.phase = CameraPhase::Starting;
		c.busy = true;
		break;
	case DesktopCameraState::WaitingPermission:
		c.phase = CameraPhase::WaitingForPermission;
		c.message = "DXR Camera needs your permission to use the camera. Answer the system's question to go on.";
		break;
	case DesktopCameraState::NoCamera:
		c.phase = CameraPhase::NoSource;
		c.message = "No 3D camera found. Plug in a USB stereo camera (select webcam mode if it asks), then look again.";
		c.button = "Look again";
		c.action = DesktopCardAction::Rescan;
		break;
	case DesktopCameraState::NotChosen:
		c.phase = CameraPhase::NoSource;
		c.message = "No 3D camera found. Plug in a USB stereo camera (select webcam mode if it asks), "
		            "or choose one of the cameras of this computer.";
		c.button = "Choose a camera";
		c.action = DesktopCardAction::Choose;
		break;
	case DesktopCameraState::Stalled:
		c.message = name + " is open but sends no picture. Another app, or webcam eye or hand tracking, may be using it. If the "
		                   "camera went to sleep, plug it in again and select webcam mode on it.";
		c.button = "Try again";
		c.action = DesktopCardAction::Retry;
		break;
	case DesktopCameraState::Lost:
		c.message = name + " was unplugged. Plug it in again, in webcam mode if it asks.";
		c.button = "Look again";
		c.action = DesktopCardAction::Rescan;
		break;
	case DesktopCameraState::Denied:
#if defined(__APPLE__)
		c.message = "Camera access is off for this app. Turn it on in System Settings, Privacy & Security, Camera.";
#else
		c.message = "Camera access is off. Turn on \"Let desktop apps access your camera\" in the privacy settings.";
#endif
		c.button = "Open settings";
		c.action = DesktopCardAction::OpenSettings;
		c.phase = CameraPhase::Refused;
		break;
	case DesktopCameraState::InUse:
		c.message = name + " is in use by another app, or by webcam eye or hand tracking. Close that app, then try again.";
		c.button = "Try again";
		c.action = DesktopCardAction::Retry;
		break;
	case DesktopCameraState::Failed:
		c.message = name + " could not be opened.";
		c.button = "Try again";
		c.action = DesktopCardAction::Retry;
		break;
	}
	return c;
}

std::shared_ptr<const CpuStereoFrame>
DesktopCamera::latest() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return state_ == DesktopCameraState::Streaming ? latest_ : nullptr;
}

DesktopCameraState
DesktopCamera::state() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return state_;
}

std::string
DesktopCamera::name() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return name_;
}

CameraStats
DesktopCamera::stats() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	const DesktopCard card = desktop_card(state_, name_);
	CameraStats s;
	s.streaming = state_ == DesktopCameraState::Streaming;
	s.phase = card.phase;
	s.status = std::string(desktop_state_name(state_)) + (detail_.empty() ? "" : ": " + detail_);
	s.card_message = card.message;
	s.card_action = card.button;
	s.busy = card.busy;
	s.open = s.streaming || state_ == DesktopCameraState::Stalled;
	s.can_flip = s.has_front = false;
	s.camera.name = name_;
	s.camera.orientation_deg = 0;
	s.camera.max_rate = rate_;
	s.stream_generation = generation_;
	if (w_ != 0) {
		// What one eye of the picture measures in square pixels: what a photo of it gets.
		const bool half = resolve_layout(layout_, w_, h_) == EyeLayout::Half;
		s.mode.w = (w_ & ~3u) / 2 * (half ? 2 : 1);
		s.mode.h = h_ & ~1u;
		s.mode.max_rate = rate_;
		s.mode.is_default = s.mode.stream = true;
		s.camera.eye_w = s.mode.w;
		s.camera.eye_h = s.mode.h;
		s.extent_w = w_;
		s.extent_h = h_;
	}
	s.fps = fps_;
	s.frames = index_;
	return s;
}

void
DesktopCamera::set_layout(EyeLayout layout, bool swap_eyes)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (layout != layout_ || swap_eyes != swap_) {
		layout_ = layout;
		swap_ = swap_eyes;
		new_stream_ = true;
	}
}

EyeLayout
DesktopCamera::layout_in_force() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return resolve_layout(layout_, w_, h_);
}

void
DesktopCamera::frame_size(uint32_t *w, uint32_t *h, float *fps) const
{
	std::lock_guard<std::mutex> lk(mutex_);
	*w = w_;
	*h = h_;
	*fps = rate_;
}

double
DesktopCamera::take_copy_ms()
{
	std::lock_guard<std::mutex> lk(mutex_);
	const double ms = copy_n_ > 0 ? (double)copy_ns_ / 1e6 / (double)copy_n_ : 0;
	copy_ns_ = 0;
	copy_n_ = 0;
	return ms;
}

void
DesktopCamera::set_frame_sink(FrameSink sink)
{
	std::lock_guard<std::mutex> lk(mutex_);
	sink_ = std::move(sink);
}

void
DesktopCamera::set_state(DesktopCameraState s, const std::string &detail)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (s != state_ || detail != detail_) {
		LOGW("camera: %s%s%s%s", desktop_state_name(s), name_.empty() ? "" : (" (" + name_ + ")").c_str(),
		     detail.empty() ? "" : ": ", detail.c_str());
	}
	state_ = s;
	detail_ = detail;
	if (s != DesktopCameraState::Streaming) {
		latest_.reset();
		new_stream_ = true; // whatever comes next is another stream
		fps_ = 0;
	}
	if (s == DesktopCameraState::NoCamera || s == DesktopCameraState::NotChosen) {
		name_.clear();
		w_ = h_ = 0;
	}
}

void
DesktopCamera::begin_stream(const std::string &name, uint32_t frame_w, uint32_t frame_h, float fps)
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		name_ = name;
		w_ = frame_w;
		h_ = frame_h;
		rate_ = fps;
		fps_t0_ = 0;
		pool_.clear();
	}
	set_state(DesktopCameraState::Opening);
}

std::shared_ptr<CpuStereoFrame>
DesktopCamera::take_buffer()
{
	// A frame is immutable once published: one only the pool still holds is free again.
	for (std::shared_ptr<CpuStereoFrame> &p : pool_) {
		if (p.use_count() == 1) {
			return p;
		}
	}
	auto f = std::make_shared<CpuStereoFrame>();
	// The newest, the next, the preview's, and a recording's: four that wait and the one it works on.
	if (pool_.size() < 8) {
		pool_.push_back(f);
	}
	return f;
}

void
DesktopCamera::publish(const Nv12View &in, int64_t t_ns)
{
	EyeLayout layout;
	bool swap;
	std::shared_ptr<CpuStereoFrame> f;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		layout = layout_;
		swap = swap_;
		f = take_buffer();
	}
	const int64_t t0 = mono_now_ns();
	if (!fill_sbs_frame(in, layout, swap, f.get())) {
		return;
	}
	const int64_t copied_ns = mono_now_ns() - t0;
	f->rectified = false; // as the camera delivers it: nothing is known about its alignment
	f->external = true;
	FrameSink sink;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		copy_ns_ += copied_ns;
		copy_n_++;
		if (layout != layout_ || swap != swap_) {
			return; // changed while this one was copied: the next frame has the new layout
		}
		if (new_stream_ || in.w != w_ || in.h != h_) {
			new_stream_ = false;
			generation_++;
			w_ = in.w;
			h_ = in.h;
			LOGW("camera: stream %llu: %ux%u, %s side by side%s", (unsigned long long)generation_, in.w, in.h,
			     f->pixel_aspect == 2.0f ? "half" : "full", swap ? ", eyes swapped" : "");
		}
		f->stream_generation = generation_;
		f->id.valid = true;
		f->id.generation = generation_;
		f->id.facing = Facing::Rear;
		f->id.orientation_deg = 0;
		f->time.frame_index = ++index_;
		f->time.left_ns = f->time.right_ns = t_ns;
		f->time.exposure_time = false;
		latest_ = f;
		if (state_ != DesktopCameraState::Streaming) {
			LOGW("camera: streaming (%s)", name_.c_str());
			state_ = DesktopCameraState::Streaming;
			detail_.clear();
		}
		fps_n_++;
		if (fps_t0_ == 0) {
			fps_t0_ = t_ns;
			fps_n_ = 0;
		} else if (t_ns - fps_t0_ >= 1000000000LL) {
			fps_ = (float)((double)fps_n_ * 1e9 / (double)(t_ns - fps_t0_));
			fps_t0_ = t_ns;
			fps_n_ = 0;
		}
		sink = sink_;
	}
	if (sink) {
		sink(f);
	}
}

} // namespace dxrcam
