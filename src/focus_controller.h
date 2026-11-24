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
 *    the brightness-normalised gradient energy of both eyes in a window on the
 *    subject, on frames whose own capture result says the lens was at that
 *    step; the best (parabola peak) is kept only if it beats the centre by a
 *    margin above the measured sample noise, as an offset on the stereo
 *    distance while the subject stays near it. Never while recording.
 *  - Lock: no requests; a tap still moves the held focus once.
 *  - Manual: the slider's distance (rate-limited; the final value always
 *    goes out).
 *
 * The lens' focusDistanceCalibration decides what stereo is worth:
 *  - UNCALIBRATED: lens units are not dioptres of the scene, so a stereo
 *    distance cannot be sent. Linked becomes a contrast search alone: a coarse
 *    sweep over the whole range, then a fine one around the best, when the
 *    subject (seen by stereo) is new and still. No distance is shown.
 *  - APPROXIMATE: stereo estimate + the refinement (the tablet's rear pair).
 *  - CALIBRATED: stereo estimate; the refinement is off unless asked for.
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

//! XrStereoCameraFocusCalibrationDXR.
enum class FocusCalibration : uint32_t
{
	Uncalibrated = 0,
	Approximate = 1,
	Calibrated = 2,
};

struct FocusCaps
{
	bool can_focus = false;  //!< MANUAL focus at a distance is offered
	float nearest_d = 0;     //!< minFocusDistanceDiopters
	float default_d = -1;    //!< the camera's own fixed distance (< 0 unknown)
	FocusCalibration calibration = FocusCalibration::Approximate;
};

struct FocusParams
{
	double min_interval_s = 0.35; //!< at most ~3 requests a second
	float deadband_d = 0.15f;     //!< smaller changes stay inside the depth of field (see .cpp)
	double persist_s = 0.30;      //!< a change must last this long before the lens moves
	double settle_s = 0.30;       //!< after a request: the lens has settled (measured 236-287 ms)
	double apply_margin_s = 0.10; //!< the camera worker applies a request up to one loop later
	double settle_timeout_s = 0.70; //!< give up waiting for LOCKED / the reported distance
	double step_timeout_s = 1.50; //!< a sweep step with no usable sample this long: abort the sweep
	bool refine = true;           //!< the contrast refinement switch (APPROXIMATE lenses)
	bool refine_calibrated = false; //!< ... and on CALIBRATED lenses
	float sweep_step_d = 0.20f;   //!< sweep spacing, dioptres
	int sweep_extend = 2;         //!< extra steps when the best is at an end
	int coarse_points = 7;        //!< UNCALIBRATED: the coarse sweep over the whole range
	double stable_s = 1.0;        //!< the subject must hold this long before a sweep
	float stable_band_d = 0.10f;  //!< ... within this band
	float subject_change_d = 0.50f; //!< a new subject: drop the offset, refine again
	float abort_d = 0.30f;        //!< the subject moved during a sweep: abort
	int samples_per_step = 3;     //!< sharpness samples per sweep step (their spread is the noise)
	float min_gain = 0.03f;       //!< keep a sweep's result only if 3 % sharper than its centre ...
	float noise_sigmas = 3.0f;    //!< ... AND this many standard errors above it
};

struct FocusInput
{
	double t = 0;
	bool have_subject = false;
	float subject_d = 0;  //!< the stereo estimate, dioptres (lens units are not used when UNCALIBRATED)
	bool recording = false;
	bool have_lens = false;
	float lens_d = 0;     //!< the newest capture result's focus distance
	LensState lens_state = LensState::Unknown;
	//! One sharpness sample: gradient energy and mean luma of the window, of a
	//! frame exposed at sharp_capture_t, with THAT frame's own lens report.
	bool have_sharp = false;
	float sharp_energy = 0;
	float sharp_mean = 0;
	double sharp_capture_t = 0;
	bool sharp_has_lens = false;
	float sharp_lens_d = 0;
	LensState sharp_lens_state = LensState::Unknown;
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
	bool coarse = false;    //!< the sweep under way is the UNCALIBRATED coarse one
};

//! Brightness-normalised sharpness: gradient energy / mean^2 (both scale with
//! the square of exposure: the ratio does not, so an exposure drift during a
//! sweep does not pick a step).
float
normalized_sharpness(float energy, float mean);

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
	//! mode; Manual takes it as its new distance). UNCALIBRATED: a new search.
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
	//! Stereo distances are lens units (APPROXIMATE / CALIBRATED).
	bool
	stereo_usable() const
	{
		return caps_.calibration != FocusCalibration::Uncalibrated;
	}

private:
	float
	clampd(float d) const;
	void
	want(float d, bool immediate);
	FocusRequest
	emit(double t);
	bool
	refine_enabled() const;
	void
	sweep_start(const float *pts, int n, float centre, float subject, bool coarse, double t);
	void
	sweep_step(const FocusInput &in);
	void
	sweep_finish(double t);
	void
	sweep_abort(const FocusInput *in);

	FocusCaps caps_;
	FocusParams p_;
	FocusStatus st_;

	bool have_wish_ = false;
	float wish_d_ = 0;        //!< what the lens should go to
	double last_send_t_ = -1e9;
	bool sent_pending_ = false; //!< the wish differs from what was sent
	double sent_t_ = -1e9;      //!< when the current commanded distance went out

	// Linked follow.
	double beyond_since_ = -1;  //!< the subject left the dead band at this time
	// Subject stability.
	float stable_ref_d_ = 0;
	double stable_since_ = -1;
	// Refinement / sweeps.
	float offset_ref_d_ = 0;    //!< subject distance the offset (or the search) belongs to
	bool have_offset_ref_ = false;
	static constexpr int kMaxPts = 12;
	float pts_[kMaxPts];
	double sum_[kMaxPts], sum2_[kMaxPts];
	int nsamp_[kMaxPts];
	int npts_ = 0, extended_ = 0;
	float sweep_centre_d_ = 0;   //!< where the lens was when the sweep began (its reference)
	float sweep_subject_d_ = 0;
	double step_t_ = 0;          //!< when the current step's request went out
	double last_sample_t_ = -1;  //!< the newest sample's capture time (no double counting)
	double last_sharp_seen_t_ = -1e9; //!< the last step that had a sharpness window
	// Tap / manual.
	bool tap_pending_ = false;
	float manual_d_ = 0;
};

const char *
focus_phase_name(FocusPhase p);

} // namespace dxrcam
