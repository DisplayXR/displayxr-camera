// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's state machine, see camera_controller.h.
 */

#include "camera_controller.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

namespace {
constexpr double kMinReopen = 0.5;  //!< never reopen sooner than this after a close
constexpr double kBackoff0 = 0.5;
constexpr double kBackoffMax = 30.0;
constexpr double kSlowRecheck = 5.0; //!< a missing camera: the runtime's list is live
constexpr double kReasonGrace = 2.0; //!< how long an ended stream waits for its ENDED event

const char *
facing_word(Facing f)
{
	return f == Facing::Front ? "front" : "rear";
}
} // namespace

void
CameraController::set_extension_available(bool available)
{
	extension_ = available;
}

void
CameraController::set_gates(bool permission, bool permission_permanently_denied, bool session_visible)
{
	// Getting the permission back clears a PERMISSION_INSUFFICIENT refusal: the
	// user just granted it, which is the tap the refusal was waiting for.
	if (permission && !permission_ && block_ == Block::PermissionInsufficient) {
		block_ = Block::None;
		next_open_ = 0;
	}
	permission_ = permission;
	permission_denied_ = permission_permanently_denied;
	visible_ = session_visible;
}

void
CameraController::set_wanted(Facing f, double now)
{
	if (f == wanted_) {
		return;
	}
	wanted_ = f;
	// A different camera: whatever kept the other one from opening does not
	// apply (a user stop applies to sharing, so it stays).
	if (block_ != Block::UserStopped) {
		block_ = Block::None;
	}
	wait_ = Wait::None;
	failures_ = 0;
	// The user chose another camera: it opens as soon as the open one is
	// closed. The 0.5 s after a close is for retries of the SAME camera (a
	// source that just went away); between two cameras it was half a second
	// of nothing on screen at every flip.
	switching_ = true;
	next_open_ = now;
}

void
CameraController::set_available_facings(bool front, bool rear, double now)
{
	facings_known_ = true;
	has_front_ = front;
	has_rear_ = rear;
	const bool wanted_listed = wanted_ == Facing::Front ? front : rear;
	const bool other_listed = wanted_ == Facing::Front ? rear : front;
	if (!wanted_listed && other_listed) {
		// The only facing there is: open it (set_wanted clears the wait for the
		// missing one and allows an open now, or 0.5 s after a close).
		set_wanted(wanted_ == Facing::Front ? Facing::Rear : Facing::Front, now);
	}
}

CardAction
CameraController::card_action(double now)
{
	const CameraCard c = card();
	switch (c.on_action) {
	case CardAction::Retry:
		block_ = Block::None;
		wait_ = Wait::None;
		failures_ = 0;
		next_open_ = std::max(now, last_close_ + kMinReopen);
		break;
	case CardAction::UseOtherCamera: flip(now); break;
	case CardAction::RequestPermission:
	case CardAction::OpenSettings:
		// The host asks Android; set_gates() clears the block when granted. A
		// runtime-side refusal is retried once the permission is there.
		if (block_ == Block::PermissionInsufficient && permission_) {
			block_ = Block::None;
			next_open_ = std::max(now, last_close_ + kMinReopen);
		}
		break;
	case CardAction::None: break;
	}
	return c.on_action;
}

bool
CameraController::should_open(double now) const
{
	return !open_ && extension_ && permission_ && visible_ && block_ == Block::None && now >= next_open_ &&
	       (switching_ || now >= last_close_ + kMinReopen);
}

bool
CameraController::should_close() const
{
	return open_ && (open_facing_ != wanted_ || !permission_ || !visible_ || block_ != Block::None);
}

void
CameraController::on_opening(double now)
{
	(void)now;
	opening_ = true;
}

void
CameraController::schedule_retry(double now, bool slow)
{
	double d = slow ? kSlowRecheck : std::min(kBackoffMax, kBackoff0 * std::pow(2.0, (double)failures_));
	failures_ = std::min(failures_ + 1, 16u);
	next_open_ = std::max(now + d, last_close_ + kMinReopen);
}

void
CameraController::on_open_result(OpenResult r, Facing facing, double now)
{
	opening_ = false;
	switching_ = false; // the one open the user's choice asked for; what follows is a retry
	switch (r) {
	case OpenResult::Ok:
		consent_known_ = true;
		open_ = true;
		open_facing_ = facing;
		have_frames_ = false;
		suspended_ = false;
		wait_ = Wait::None;
		return;
	case OpenResult::NoSource:
		wait_ = Wait::NoSource;
		schedule_retry(now, true);
		return;
	case OpenResult::NoCameraOfFacing:
		wait_ = Wait::NoCameraOfFacing;
		failed_facing_ = facing;
		schedule_retry(now, true);
		return;
	case OpenResult::ConsentRefused:
		consent_known_ = false;
		block_ = Block::ConsentRefused;
		return;
	case OpenResult::PermissionInsufficient:
		consent_known_ = false;
		block_ = Block::PermissionInsufficient;
		return;
	case OpenResult::Disabled: block_ = Block::Disabled; return;
	case OpenResult::Busy:
		wait_ = Wait::Busy;
		failed_facing_ = facing;
		schedule_retry(now, false);
		return;
	case OpenResult::Error:
		wait_ = Wait::Error;
		failed_facing_ = facing;
		schedule_retry(now, false);
		return;
	}
}

void
CameraController::on_first_frame()
{
	if (!have_frames_) {
		have_frames_ = true;
		failures_ = 0;
		generation_++;
	}
	suspended_ = false;
}

void
CameraController::on_camera_state(int32_t state)
{
	// 1 AVAILABLE, 2 WAITING, 3 SUSPENDED, 4 UNAVAILABLE (XrStereoCameraStateDXR)
	suspended_ = state == 2 || state == 3 || state == 4;
}

void
CameraController::on_stream_ended(EndReason r, double now)
{
	switch (r) {
	case EndReason::UserStopped: block_ = Block::UserStopped; break;
	case EndReason::Disabled: block_ = Block::Disabled; break;
	case EndReason::TransportLost:
		// Reopen as after any close (kMinReopen), overriding the grace an ended
		// acquire set while its reason was unknown.
		wait_ = Wait::None;
		next_open_ = now + kMinReopen;
		break;
	case EndReason::SourceLost:
	case EndReason::SourceBusy:
	case EndReason::Other:
		wait_ = Wait::Busy;
		failed_facing_ = open_facing_;
		schedule_retry(now, false);
		break;
	}
}

void
CameraController::on_stream_ended_reason_pending(double now)
{
	// Treated as a transient loss unless the reason (on_stream_ended) says otherwise.
	wait_ = Wait::Busy;
	failed_facing_ = open_facing_;
	next_open_ = std::max(next_open_, now + kReasonGrace);
}

void
CameraController::on_closed(double now)
{
	open_ = false;
	opening_ = false;
	have_frames_ = false;
	suspended_ = false;
	last_close_ = now;
	if (!switching_) {
		next_open_ = std::max(next_open_, now + kMinReopen);
	}
}

double
CameraController::retry_in(double now) const
{
	if (open_ || block_ != Block::None || wait_ == Wait::None) {
		return -1.0;
	}
	return std::max(0.0, next_open_ - now);
}

CameraPhase
CameraController::phase() const
{
	if (!extension_) {
		return CameraPhase::NoSource;
	}
	if (!permission_) {
		return CameraPhase::WaitingForPermission;
	}
	switch (block_) {
	case Block::UserStopped: return CameraPhase::Stopped;
	case Block::ConsentRefused:
	case Block::PermissionInsufficient:
	case Block::Disabled: return CameraPhase::Refused;
	case Block::None: break;
	}
	if (opening_) {
		return CameraPhase::WaitingForRuntime;
	}
	if (open_) {
		return have_frames_ && !suspended_ ? CameraPhase::Streaming : CameraPhase::Suspended;
	}
	switch (wait_) {
	case Wait::NoSource: return CameraPhase::NoSource;
	case Wait::NoCameraOfFacing:
	case Wait::Busy:
	case Wait::Error: return CameraPhase::Unavailable;
	case Wait::None: break;
	}
	return CameraPhase::Starting;
}

CameraCard
CameraController::card() const
{
	CameraCard c;
	c.phase = phase();
	c.visible = c.phase != CameraPhase::Streaming;
	const Facing other = wanted_ == Facing::Front ? Facing::Rear : Facing::Front;
	switch (c.phase) {
	case CameraPhase::Streaming: break;
	case CameraPhase::NoSource:
		c.message = "This device has no 3D camera source.";
		break; // nothing the user can do: no button
	case CameraPhase::WaitingForPermission:
		c.message = "Waiting for camera permission.";
		c.action = permission_denied_ ? "Open settings" : "Allow camera";
		c.on_action = permission_denied_ ? CardAction::OpenSettings : CardAction::RequestPermission;
		break;
	case CameraPhase::WaitingForRuntime:
		// The runtime's dialog may be on top (first start, or after a refusal);
		// once a start succeeded it will not ask again in this run.
		c.message = consent_known_ ? "Starting the camera\xE2\x80\xA6" : "Waiting for camera permission.";
		c.busy = consent_known_;
		break;
	case CameraPhase::Stopped:
		c.message = "Camera sharing was stopped.";
		c.action = "Start camera";
		c.on_action = CardAction::Retry;
		break;
	case CameraPhase::Refused:
		if (block_ == Block::Disabled) {
			c.message = "Camera sharing is turned off in DisplayXR.";
			c.action = "Try again";
			c.on_action = CardAction::Retry;
		} else if (block_ == Block::PermissionInsufficient) {
			c.message = "The camera permission is off for this app.";
			c.action = permission_denied_ ? "Open settings" : "Allow camera";
			c.on_action = permission_denied_ ? CardAction::OpenSettings : CardAction::RequestPermission;
		} else {
			c.message = "Camera access was declined.";
			c.action = "Ask again";
			c.on_action = CardAction::Retry;
		}
		break;
	case CameraPhase::Unavailable:
		if (wait_ == Wait::NoCameraOfFacing ||
		    (failed_facing_ == wanted_ && (wait_ == Wait::Busy || wait_ == Wait::Error) && wanted_ == Facing::Front)) {
			// The wanted camera does not open: never trap the user on it.
			c.message = std::string("The ") + facing_word(wanted_) + " camera is not available.";
			if (has_facing(other)) {
				c.action = std::string("Use ") + facing_word(other) + " camera";
				c.on_action = CardAction::UseOtherCamera;
			} else {
				// Nothing else to offer: the runtime's list is re-checked by itself.
				c.action = "Try again";
				c.on_action = CardAction::Retry;
			}
		} else {
			c.message = "The camera is not available right now.";
			c.action = "Try again";
			c.on_action = CardAction::Retry;
		}
		break;
	case CameraPhase::Suspended:
		c.message = have_frames_ ? "The camera is paused." : "Starting the camera\xE2\x80\xA6";
		c.busy = !have_frames_;
		break; // the runtime resumes it; nothing to tap
	case CameraPhase::Starting:
		c.message = "Starting the camera\xE2\x80\xA6";
		c.busy = true;
		break;
	}
	return c;
}

} // namespace dxrcam
