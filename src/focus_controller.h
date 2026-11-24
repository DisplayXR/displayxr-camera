// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The app's autofocus for a stereo pair whose own autofocus cannot
 *         drive both lenses (the tablet's rear pair offers MANUAL and LOCKED
 *         only, XR_DXR_stereo_camera v8 §5.6): stereo-driven focus, a small
 *         contrast refinement around it, focus lock and manual focus.
 *         A pure state machine (time in, focus requests out); host-tested.
 *
 * Modes (docs/DESIGN.md "Focus", docs/UI.md "Pro controls"):
 *  - Linked (default): the lens follows the subject's distance from stereo
 *    (the filtered convergence, or the tracked tap block), in dioptres,
 *    clamped to the lens range, with a dead band and a persistence time so
 *    the lens never hunts, and a rate limit (the lens settles ~260 ms after a
 *    request, docs/STAGE0.md §5). No estimate: hold where it is (the camera's
 *    default at start).
 *  - Contrast refinement (Linked only, behind a switch): once the subject has
 *    held still, a few manual steps around the stereo distance, each scored by
 *    the gradient energy of both eyes in a window on the subject, measured on
 *    frames exposed after the lens settled; the best (parabola peak) is kept as
 *    an offset on the stereo distance while the subject stays near it. Never
 *    while recording, unless the subject changed.
 *  - Lock: no requests; a tap still moves the held focus once.
 *  - Manual: the slider's distance (rate-limited; the final value always
 *    goes out).
 *
 * Units: dioptres (1/m) everywhere; 0 = infinity. Times: seconds, one clock.
 */

#pragma once

#include <cstdint>
#include <string>

namespace dxrcam {

enum class FocusMode : uint32_t
{
	Linked = 0,
	Lock = 1,
	Manual = 2,
};

enum class LensState : uint32_t
{
	Unknown = 0,
	Searching = 1,
	Locked = 2,
	Fixed = 3,
	Failed = 4,
};

struct FocusCaps
{
	bool can_focus = false;  //!< MANUAL focus at a distance is offered
	float nearest_d = 0;     //!< minFocusDistanceDiopters
	float default_d = -1;    //!< the camera's own fixed distance (< 0 unknown)
};

struct FocusParams
{
	double min_interval_s = 0.35; //!< at most ~3 requests a second
	float deadband_d = 0.15f;     //!< smaller changes stay inside the depth of field (see .cpp)
	double persist_s = 0.30;      //!< a change must last this long before the lens moves
	double settle_s = 0.30;       //!< after a request: the lens has settled (measured 236-287 ms)
	double settle_timeout_s = 0.70; //!< give up waiting for LOCKED / the reported distance
	bool refine = true;           //!< the contrast refinement switch
	float sweep_step_d = 0.20f;   //!< sweep spacing, dioptres
	int sweep_extend = 2;         //!< extra steps when the best is at an end
	double stable_s = 1.0;        //!< the subject must hold this long before a sweep
	float stable_band_d = 0.10f;  //!< ... within this band
	float subject_change_d = 0.50f; //!< a new subject: drop the offset, refine again
	float abort_d = 0.30f;        //!< the subject moved during a sweep: abort
	int samples_per_step = 2;     //!< sharpness samples averaged per sweep step
	float min_gain = 0.03f;       //!< keep a sweep's result only if 3 % sharper than its centre
};

struct FocusInput
{
	double t = 0;
	bool have_subject = false;
	float subject_d = 0;  //!< the stereo estimate, dioptres
	bool recording = false;
	bool have_lens = false;
	float lens_d = 0;     //!< the capture result's focus distance
	LensState lens_state = LensState::Unknown;
	bool have_sharp = false;
	float sharp = 0;
	double sharp_capture_t = 0; //!< when the scored frame was exposed (same clock as t)
};

struct FocusRequest
{
	bool send = false;
	float dioptres = 0;
};

enum class FocusPhase : uint32_t
{
	Idle,     //!< following (Linked) or holding
	Settling, //!< a request is out, the lens is moving
	Sweeping, //!< contrast refinement in progress
};

struct FocusStatus
{
	FocusMode mode = FocusMode::Linked;
	FocusPhase phase = FocusPhase::Idle;
	bool have_commanded = false;
	float commanded_d = 0;  //!< the last distance requested
	float offset_d = 0;     //!< refinement offset on the stereo distance
	bool refined = false;
	uint32_t requests = 0;
	uint32_t sweeps = 0, sweeps_kept = 0, sweeps_aborted = 0;
	int sweep_index = -1;   //!< step being measured
};

class FocusController
{
public:
	void
	set_caps(const FocusCaps &c);
	void
	set_params(const FocusParams &p)
	{
		p_ = p;
	}
	const FocusParams &
	params() const
	{
		return p_;
	}

	void
	set_mode(FocusMode m, double t);
	FocusMode
	mode() const
	{
		return st_.mode;
	}

	//! The manual slider (dioptres). @p final = the drag ended: it always goes out.
	void
	set_manual(float d, double t, bool final);

	//! A tap: move to the tapped subject's distance once it is measured (any
	//! mode; Manual takes it as its new distance).
	void
	tap(double t);

	//! A new stream / camera: the lens is at the camera's default again.
	//! Linked starts from the default; Manual re-requests the slider's
	//! distance and Lock the distance it held.
	void
	reset(double t);

	//! The camera re-applied (or dropped) our controls: forget what was sent,
	//! so the current wish goes out again.
	void
	resend();

	FocusRequest
	step(const FocusInput &in);

	FocusStatus
	status() const
	{
		return st_;
	}
	//! The distance the lens should be at now (commanded, else the default).
	float
	target_d() const;
	float
	manual_d() const
	{
		return manual_d_;
	}

private:
	float
	clampd(float d) const;
	void
	want(float d, bool immediate);
	FocusRequest
	emit(double t);
	void
	sweep_begin(const FocusInput &in);
	void
	sweep_step(const FocusInput &in);
	void
	sweep_abort();

	FocusCaps caps_;
	FocusParams p_;
	FocusStatus st_;

	bool have_wish_ = false;
	float wish_d_ = 0;        //!< what the lens should go to
	bool wish_immediate_ = false;
	double last_send_t_ = -1e9;
	bool sent_pending_ = false; //!< the wish differs from what was sent
	double sent_t_ = -1e9;      //!< when the current commanded distance went out

	// Linked follow.
	double beyond_since_ = -1;  //!< the subject left the dead band at this time
	// Subject stability.
	float stable_ref_d_ = 0;
	double stable_since_ = -1;
	// Refinement.
	float offset_ref_d_ = 0;    //!< subject distance the offset was measured at
	bool changed_while_rec_ = false;
	bool was_recording_ = false;
	static constexpr int kMaxPts = 8;
	float pts_[kMaxPts];
	float score_[kMaxPts];
	int nsamp_[kMaxPts];
	int npts_ = 0, extended_ = 0;
	float sweep_subject_d_ = 0;
	double step_sent_t_ = 0;
	// Tap / manual.
	bool tap_pending_ = false;
	float manual_d_ = 0;
	bool manual_final_ = false;
};

const char *
focus_phase_name(FocusPhase p);

} // namespace dxrcam
