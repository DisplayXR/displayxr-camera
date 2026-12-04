// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The camera state machine: facing, refusals, the user's stop, back-off, cards.
#include "camera_controller.h"
#include "check.h"

using namespace dxrcam;

static CameraController
ready()
{
	CameraController c;
	c.set_extension_available(true);
	c.set_gates(true, false, true);
	return c;
}

int
main()
{
	std::printf("gates: nothing opens without the permission or a visible session\n");
	{
		CameraController c;
		c.set_extension_available(true);
		CHECK(!c.should_open(0));
		CHECK(c.phase() == CameraPhase::WaitingForPermission);
		CHECK(c.card().action == "Allow camera" && c.card().on_action == CardAction::RequestPermission);
		c.set_gates(false, true, true); // "don't ask again"
		CHECK(c.card().on_action == CardAction::OpenSettings);
		c.set_gates(true, false, false);
		CHECK(!c.should_open(0));
		c.set_gates(true, false, true);
		CHECK(c.should_open(0));
	}
	std::printf("one facing (a front-only phone): the only camera opens by itself, no flip\n");
	{
		CameraController c = ready();
		CHECK(c.wanted() == Facing::Rear && c.can_flip()); // before any list: as before
		// The app asks for the rear camera; the runtime lists a front pair only.
		CHECK(c.should_open(0));
		c.on_opening(0);
		c.on_open_result(OpenResult::NoCameraOfFacing, Facing::Rear, 0.1);
		c.set_available_facings(true, false, 0.1);
		CHECK(c.wanted() == Facing::Front);
		CHECK(!c.can_flip());
		CHECK(!c.card().visible || c.card().message.find("not available") == std::string::npos);
		CHECK(c.should_open(0.1)); // at once: no 5 s re-check for the missing facing
		c.on_open_result(OpenResult::Ok, Facing::Front, 0.2);
		c.on_first_frame();
		CHECK(c.streaming() && c.streaming_facing() == Facing::Front && !c.card().visible);
		// The flip does nothing: there is nothing to flip to.
		c.flip(1);
		CHECK(c.wanted() == Facing::Front && !c.should_close());
		// The list again (every open): nothing changes.
		c.set_available_facings(true, false, 2);
		CHECK(c.wanted() == Facing::Front && !c.should_close());
		// The front camera fails: the card does not offer a rear camera that does not exist.
		c.on_closed(3);
		c.on_open_result(OpenResult::Busy, Facing::Front, 3.6);
		CHECK(c.phase() == CameraPhase::Unavailable);
		CHECK(c.card().on_action == CardAction::Retry && c.card().action == "Try again");
		CHECK(c.card().action.find("rear") == std::string::npos);
	}
	std::printf("one facing (rear only): the front camera is never offered\n");
	{
		CameraController c = ready();
		c.set_wanted(Facing::Front, 0);
		c.on_open_result(OpenResult::NoCameraOfFacing, Facing::Front, 0);
		c.set_available_facings(false, true, 0);
		CHECK(c.wanted() == Facing::Rear && !c.can_flip() && !c.has_facing(Facing::Front));
		CHECK(c.should_open(0.01));
	}
	std::printf("both facings (tablet): nothing is switched for the user, the flip stays\n");
	{
		CameraController c = ready();
		c.set_available_facings(true, true, 0);
		CHECK(c.wanted() == Facing::Rear && c.can_flip());
		c.flip(0);
		CHECK(c.wanted() == Facing::Front);
		// The wanted facing is listed but fails: its card offers the other one, as before.
		c.on_open_result(OpenResult::Busy, Facing::Front, 0.5);
		CHECK(c.card().on_action == CardAction::UseOtherCamera);
		// A second facing that appears later (the list is live) restores the flip.
		CameraController d = ready();
		d.set_available_facings(true, false, 0);
		CHECK(!d.can_flip());
		d.set_available_facings(true, true, 10);
		CHECK(d.can_flip() && d.wanted() == Facing::Front);
	}
	std::printf("starting / switching is 'busy' (a progress mark, no card); anything the user must read is not\n");
	{
		CameraController c = ready();
		CHECK(c.card().visible && c.card().busy); // Starting
		c.on_opening(0);
		CHECK(c.card().message == "Waiting for camera permission." && !c.card().busy); // the dialog may come
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0.1);
		CHECK(c.card().busy); // open, no frame yet
		c.on_first_frame();
		CHECK(!c.card().visible && !c.card().busy);
		c.on_camera_state(3); // SUSPENDED by the runtime: "The camera is paused." is a sentence to read
		CHECK(c.card().visible && !c.card().busy);
		c.on_camera_state(1);
		// The flip: closed, opening, open, all busy; the stream being replaced "will reopen".
		c.flip(1);
		CHECK(c.will_reopen());
		c.on_closed(1);
		CHECK(c.card().busy);
		c.on_opening(1);
		CHECK(c.card().busy && c.card().message.find("Starting") != std::string::npos); // consent known: no permission card
		c.on_open_result(OpenResult::Busy, Facing::Front, 1.1);
		CHECK(c.card().visible && !c.card().busy); // "not available": a card
		// A user stop is not a switch.
		CameraController d = ready();
		d.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		d.on_first_frame();
		d.on_stream_ended(EndReason::UserStopped, 1);
		CHECK(!d.will_reopen() && !d.card().busy);
	}
	std::printf("consent learned in an earlier run: the first start says 'starting', a refusal forgets it\n");
	{
		CameraController c = ready();
		c.set_consent_known(true);
		c.on_opening(0);
		CHECK(c.card().busy && c.card().message.find("Starting") != std::string::npos);
		c.on_open_result(OpenResult::ConsentRefused, Facing::Rear, 0.1);
		CHECK(!c.consent_known() && !c.card().busy);
	}
	std::printf("no extension: 'no 3D camera source', no button, never opens\n");
	{
		CameraController c = ready();
		c.set_extension_available(false);
		CHECK(!c.should_open(100));
		CHECK(c.phase() == CameraPhase::NoSource);
		CHECK(c.card().visible && c.card().action.empty());
		CHECK(c.card().message.find("no 3D camera") != std::string::npos);
	}
	std::printf("flip toggles the WANTED camera; a front camera that fails offers going back\n");
	{
		CameraController c = ready();
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		c.on_first_frame();
		CHECK(c.streaming() && c.phase() == CameraPhase::Streaming && !c.card().visible);
		c.flip(1);
		CHECK(c.wanted() == Facing::Front);
		CHECK(c.should_close()); // the rear stream is not what the user wants now
		c.on_closed(1);
		CHECK(c.should_open(1.0)); // the camera the user switched to opens at once, no 0.5 s of nothing
		c.on_opening(1.0);
		c.on_open_result(OpenResult::Busy, Facing::Front, 1.1);
		CHECK(!c.should_open(1.2)); // its retry is a retry: back-off, and never sooner than 0.5 s after a close
		CHECK(c.should_open(1.6));
		c.on_open_result(OpenResult::Busy, Facing::Front, 1.6);
		CHECK(c.wanted() == Facing::Front); // a failure never changes what the user asked for
		CHECK(c.phase() == CameraPhase::Unavailable);
		CHECK(c.card().on_action == CardAction::UseOtherCamera && c.card().action == "Use rear camera");
		// Flip again toggles the wanted camera (not "front again"): the trap is gone.
		c.flip(2);
		CHECK(c.wanted() == Facing::Rear);
		CHECK(c.should_open(2.2));
		// The card's button does the same.
		c.flip(3);
		c.on_open_result(OpenResult::NoCameraOfFacing, Facing::Front, 3);
		CHECK(c.card_action(3.1) == CardAction::UseOtherCamera);
		CHECK(c.wanted() == Facing::Rear);
	}
	std::printf("back-off: 0.5, 1, 2, 4 s ... capped at 30 s; a delivered frame resets it\n");
	{
		CameraController c = ready();
		double t = 0;
		double expect[] = {0.5, 1, 2, 4, 8, 16, 30, 30};
		for (double e : expect) {
			c.on_open_result(OpenResult::Error, Facing::Rear, t);
			CHECK_NEAR(c.retry_in(t), e, 1e-9);
			CHECK(!c.should_open(t + e - 0.01));
			CHECK(c.should_open(t + e));
			t += e;
		}
		c.on_open_result(OpenResult::Ok, Facing::Rear, t);
		c.on_first_frame();
		c.on_stream_ended(EndReason::SourceLost, t + 1);
		c.on_closed(t + 1);
		CHECK_NEAR(c.retry_in(t + 1), 0.5, 1e-9);
	}
	std::printf("the user's 'Stop camera sharing' is final until 'Start camera'\n");
	{
		CameraController c = ready();
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		c.on_first_frame();
		c.on_stream_ended(EndReason::UserStopped, 1);
		CHECK(c.should_close());
		c.on_closed(1);
		for (double t = 1; t < 100; t += 7) {
			CHECK(!c.should_open(t));
		}
		CHECK(c.phase() == CameraPhase::Stopped);
		CHECK(c.card().action == "Start camera");
		c.flip(101); // another camera does not override the stop either
		CHECK(!c.should_open(110));
		CHECK(c.card_action(111) == CardAction::Retry);
		CHECK(c.should_open(111));
	}
	std::printf("acquire saw the end before the reason: no reopen until the reason arrives (or 2 s)\n");
	{
		CameraController c = ready();
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		c.on_first_frame();
		c.on_stream_ended_reason_pending(10);
		c.on_closed(10);
		CHECK(!c.should_open(10.6)); // past the 0.5 s reopen guard, still waiting for the reason
		c.on_stream_ended(EndReason::UserStopped, 10.7);
		CHECK(!c.should_open(100));
		CHECK(c.phase() == CameraPhase::Stopped);
		CameraController d = ready();
		d.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		d.on_stream_ended_reason_pending(10);
		d.on_closed(10);
		CHECK(d.should_open(12.0)); // no reason came: a transient loss
	}
	std::printf("TRANSPORT_LOST (spec v9): reopened at once, no back-off, no unavailable card\n");
	{
		CameraController c = ready();
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		c.on_first_frame();
		// The acquire saw the end first (grace), then the reason arrived.
		c.on_stream_ended_reason_pending(10);
		c.on_closed(10);
		c.on_stream_ended(EndReason::TransportLost, 10.1);
		CHECK(!c.should_open(10.55));
		CHECK(c.should_open(10.6)); // the reopen guard only, not the 2 s grace nor a back-off
		CHECK(c.phase() != CameraPhase::Unavailable);
		// Repeated losses never grow a back-off (the app's transport policy limits flapping).
		for (int i = 0; i < 5; i++) {
			c.on_open_result(OpenResult::Ok, Facing::Rear, 20.0 + i);
			c.on_stream_ended(EndReason::TransportLost, 20.0 + i);
			c.on_closed(20.0 + i);
		}
		CHECK(c.should_open(24.5));
		// The event first, then the close: the same.
		CameraController d = ready();
		d.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		d.on_stream_ended(EndReason::TransportLost, 5);
		d.on_closed(5);
		CHECK(d.should_open(5.5));
	}

	std::printf("consent: the waiting card says permission until a start succeeded\n");
	{
		CameraController c = ready();
		c.on_opening(0);
		CHECK(c.card().message == "Waiting for camera permission." && !c.consent_known());
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		CHECK(c.consent_known());
		c.on_closed(1);
		c.on_opening(2);
		CHECK(c.card().message != "Waiting for camera permission.");
		c.on_open_result(OpenResult::ConsentRefused, Facing::Rear, 2);
		CHECK(!c.consent_known());
	}

	std::printf("refusals wait for the user's tap; no automatic retry\n");
	{
		for (OpenResult r : {OpenResult::ConsentRefused, OpenResult::Disabled}) {
			CameraController c = ready();
			c.on_open_result(r, Facing::Rear, 0);
			CHECK(c.phase() == CameraPhase::Refused);
			CHECK(!c.should_open(1000));
			CHECK(c.card_action(1000) == CardAction::Retry);
			CHECK(c.should_open(1000));
		}
		CameraController c = ready();
		c.on_open_result(OpenResult::PermissionInsufficient, Facing::Rear, 0);
		CHECK(!c.should_open(1000));
		CHECK(c.card().on_action == CardAction::RequestPermission);
		c.set_gates(false, false, true); // the app lost it
		c.set_gates(true, false, true);  // ... and the user granted it again
		CHECK(c.should_open(1000));
	}
	std::printf("stream generation bumps on the first frame of each new stream only\n");
	{
		CameraController c = ready();
		CHECK(c.stream_generation() == 0);
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		CHECK(c.stream_generation() == 0); // not on request, not on open
		c.on_first_frame();
		c.on_first_frame();
		CHECK(c.stream_generation() == 1);
		c.on_closed(1);
		c.on_open_result(OpenResult::Ok, Facing::Rear, 2);
		c.on_first_frame();
		CHECK(c.stream_generation() == 2);
	}
	std::printf("suspended / waiting: a card without a button, no frames shown\n");
	{
		CameraController c = ready();
		c.on_open_result(OpenResult::Ok, Facing::Rear, 0);
		CHECK(c.phase() == CameraPhase::Suspended && c.card().action.empty()); // starting
		c.on_first_frame();
		c.on_camera_state(3); // SUSPENDED
		CHECK(c.phase() == CameraPhase::Suspended && c.card().visible && c.card().action.empty());
		c.on_camera_state(1);
		c.on_first_frame();
		CHECK(c.phase() == CameraPhase::Streaming);
		c.on_opening(5);
	}
	return CHECK_DONE();
}
