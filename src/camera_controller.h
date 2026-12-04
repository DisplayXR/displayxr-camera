// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's state machine: which camera the user wants, which one
 *         is streaming, when to open / close / retry, and what card the UI
 *         shows. Pure (time is passed in, no OpenXR, no threads); host-tested.
 *         CameraStream drives it from its worker thread under its lock.
 *
 * Rules (XR_DXR_stereo_camera §7, §8, and the review of PR #6):
 *  - "Wanted" and "streaming" facing are separate. Flip toggles the wanted one;
 *    the stream is closed and the wanted camera opened. A camera that fails
 *    to open never changes what the user asked for, and the card offers the
 *    other camera.
 *  - The user's "Stop camera sharing" (stream ended USER_STOPPED) is final
 *    until the user taps "Start camera". A refusal (CONSENT_REFUSED,
 *    PERMISSION_INSUFFICIENT, sharing DISABLED) is retried only on the user's
 *    tap, never by itself.
 *  - The source going away (SOURCE_LOST / SOURCE_BUSY, BUSY at start, other
 *    errors) is retried with exponential back-off (0.5 s .. 30 s), reset by a
 *    delivered frame. A camera is never REopened sooner than 0.5 s after a
 *    close; the camera the user just switched to opens at once (its first
 *    open only: a failure falls back to the back-off).
 *  - A missing camera (no source at all, or none of the wanted facing) is
 *    re-checked slowly (the runtime's list is live, §3) without bothering the
 *    user.
 */

#pragma once

#include "camera_types.h"

#include <cstdint>
#include <string>

namespace dxrcam {

enum class OpenResult : uint32_t
{
	Ok,
	NoSource,         //!< no XR_DXR_stereo_camera, or the runtime lists no camera
	NoCameraOfFacing, //!< cameras exist, none of the wanted facing (rectifiable, NV12)
	ConsentRefused,   //!< XR_ERROR_STEREO_CAMERA_CONSENT_REFUSED_DXR
	PermissionInsufficient, //!< XR_ERROR_PERMISSION_INSUFFICIENT (app permission / OS switch)
	Disabled,         //!< XR_ERROR_STEREO_CAMERA_DISABLED_DXR (sharing off)
	Busy,             //!< XR_ERROR_STEREO_CAMERA_BUSY_DXR (front rule, source retrying)
	Error,            //!< anything else (create, map, info, ...)
};

enum class EndReason : uint32_t
{
	UserStopped, //!< the user's "Stop camera sharing"
	Disabled,    //!< sharing turned off
	SourceLost,
	SourceBusy,
	Other,
	//! A GPU-buffer stream lost its transport (spec v9 §5.10.1 rule 5): the app
	//! re-creates it at once (on shared memory if the GPU path is still off). Not
	//! a failure of the camera: no retry back-off, no "unavailable" card.
	TransportLost,
};

//! What the card's button does (the host carries out the non-camera ones).
enum class CardAction : uint32_t
{
	None,
	RequestPermission, //!< ask Android for CAMERA (then the controller retries)
	OpenSettings,      //!< CAMERA was denied for good: the app's settings page
	Retry,             //!< open again now
	UseOtherCamera,    //!< switch the wanted facing
};

struct CameraCard
{
	bool visible = false;
	CameraPhase phase = CameraPhase::Starting;
	std::string message; //!< the card's sentence
	//! Only "the camera is starting": no dialog can come and nothing to tap.
	//! The UI draws a small progress mark instead of this card.
	bool busy = false;
	std::string action;  //!< the button label; empty = no button
	CardAction on_action = CardAction::None;
};

class CameraController
{
public:
	//! The runtime offers XR_DXR_stereo_camera at all.
	void
	set_extension_available(bool available);

	//! The app holds CAMERA; it was denied with "don't ask again"; the session is visible.
	void
	set_gates(bool permission, bool permission_permanently_denied, bool session_visible);

	void
	set_wanted(Facing f, double now);
	//! The user's flip; nothing on a device with one facing (can_flip()).
	void
	flip(double now)
	{
		if (can_flip()) {
			set_wanted(wanted_ == Facing::Front ? Facing::Rear : Facing::Front, now);
		}
	}
	Facing
	wanted() const
	{
		return wanted_;
	}

	/*!
	 * Which facings the runtime lists cameras for (usable ones: rectifiable or
	 * RAW-usable, NV12, not UNAVAILABLE), from each enumeration. A device with
	 * cameras of ONE facing only opens that one by itself: when the wanted
	 * facing has none and the other has one, the wanted facing switches (the
	 * user had no choice to make), with no "not available" card on the way.
	 * The list is live (§3), so a camera that appears later restores the flip.
	 */
	void
	set_available_facings(bool front, bool rear, double now);
	//! Both facings are listed: the flip button is offered.
	bool
	can_flip() const
	{
		return !facings_known_ || (has_front_ && has_rear_);
	}
	//! A camera of facing @p f is listed (true until the first enumeration).
	bool
	has_facing(Facing f) const
	{
		return !facings_known_ || (f == Facing::Front ? has_front_ : has_rear_);
	}

	//! The card's button was tapped: returns what the host must do (the
	//! controller has already updated itself, e.g. cleared a refusal).
	CardAction
	card_action(double now);

	// ---- the worker ----
	bool
	should_open(double now) const;
	bool
	should_close() const;
	//! About to call xrStartStereoCameraStreamDXR (it may wait for the consent dialog).
	void
	on_opening(double now);
	void
	on_open_result(OpenResult r, Facing facing, double now);
	//! The first frame of the stream that is open now (resets the back-off).
	void
	on_first_frame();
	//! The runtime's state for the open camera (XrStereoCameraStateDXR: 1..4).
	void
	on_camera_state(int32_t state);
	void
	on_stream_ended(EndReason r, double now);
	//! The stream ended (acquire said STREAM_ENDED) but its ENDED event, which
	//! carries the reason, has not arrived yet: hold off reopening for a while
	//! (the user's Stop must not be undone by a fast retry).
	void
	on_stream_ended_reason_pending(double now);
	//! The stream was closed (for any reason).
	void
	on_closed(double now);

	bool
	open() const
	{
		return open_;
	}
	//! Nothing stands between the app and a camera but the opening itself: a
	//! stream closed now is being replaced (another camera, another size).
	bool
	will_reopen() const
	{
		return extension_ && permission_ && visible_ && block_ == Block::None;
	}
	bool
	streaming() const
	{
		return open_ && have_frames_;
	}
	Facing
	streaming_facing() const
	{
		return open_facing_;
	}
	//! Bumps on the first frame of every new stream (convergence resets then).
	uint64_t
	stream_generation() const
	{
		return generation_;
	}
	CameraPhase
	phase() const;
	//! A start succeeded in this run: the runtime has this app's consent, so a
	//! start will not raise the dialog (until a refusal says otherwise).
	bool
	consent_known() const
	{
		return consent_known_;
	}
	/*!
	 * What an earlier run learned (the host keeps it across runs): the runtime
	 * stores the user's "Allow" for this app, so the first start of a later run
	 * does not raise its dialog either. A refusal clears it as before. If the
	 * decision was revoked meanwhile the dialog still comes, over whatever the
	 * app shows; this only decides what the app shows while it waits.
	 */
	void
	set_consent_known(bool known)
	{
		consent_known_ = known;
	}
	CameraCard
	card() const;
	//! Seconds until the next automatic retry (< 0: none scheduled).
	double
	retry_in(double now) const;

private:
	enum class Block : uint32_t
	{
		None,
		UserStopped,
		ConsentRefused,
		PermissionInsufficient,
		Disabled,
	};
	enum class Wait : uint32_t
	{
		None,
		NoSource,
		NoCameraOfFacing,
		Busy,
		Error,
	};
	void
	schedule_retry(double now, bool slow);

	bool extension_ = true;
	bool permission_ = false, permission_denied_ = false, visible_ = false;
	Facing wanted_ = Facing::Rear;
	bool open_ = false;
	bool opening_ = false;
	bool have_frames_ = false;
	bool suspended_ = false;
	Facing open_facing_ = Facing::Rear;
	Block block_ = Block::None;
	Wait wait_ = Wait::None;
	Facing failed_facing_ = Facing::Rear;
	double next_open_ = 0.0;
	double last_close_ = -1e9;
	uint32_t failures_ = 0;
	uint64_t generation_ = 0;
	bool consent_known_ = false;
	//! The user chose another camera and it has not been opened yet: the open
	//! does not wait out kMinReopen after the close of the one it replaces.
	bool switching_ = false;
	bool facings_known_ = false;
	bool has_front_ = false, has_rear_ = false;
};

} // namespace dxrcam
