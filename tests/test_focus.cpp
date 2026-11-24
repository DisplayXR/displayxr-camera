// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The stereo autofocus (src/focus_controller.h) against a simulated lens,
// and the metric depth helpers (src/depth_math.h).

#include "check.h"
#include "depth_math.h"
#include "focus_controller.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

using namespace dxrcam;

namespace {

//! A lens like the rear pair's: a request lands after 260 ms, the result
//! reports the commanded distance (APPROXIMATE calibration); the image is
//! sharpest at true_d (the stereo estimate may be biased).
struct SimLens
{
	double t_req = -1;
	float cmd = 0.5f, pos = 0.5f, prev = 0.5f;
	double settle = 0.26;
	std::vector<double> request_times;
	std::vector<float> request_values;
	void
	request(double t, float d)
	{
		prev = pos;
		cmd = d;
		t_req = t;
		request_times.push_back(t);
		request_values.push_back(d);
	}
	float
	at(double t) const
	{
		return (t_req < 0 || t - t_req >= settle) ? cmd : prev;
	}
	float
	sharpness(double t, float true_d) const
	{
		const float e = (at(t) - true_d) / 0.35f;
		return 100.0f * std::exp(-e * e) + 2.0f;
	}
};

struct Sim
{
	FocusController fc;
	SimLens lens;
	double t = 0;
	double dt = 0.1; // the convergence worker's 10 Hz
	bool recording = false;
	uint32_t sends = 0;

	Sim()
	{
		FocusCaps c;
		c.can_focus = true;
		c.nearest_d = 9.09f;
		c.default_d = 0.5f;
		fc.set_caps(c);
	}
	void
	run(double secs, std::function<bool(double, float *)> subject, float true_bias = 0.0f)
	{
		const double end = t + secs;
		while (t < end - 1e-9) {
			FocusInput in;
			in.t = t;
			in.have_subject = subject(t, &in.subject_d);
			in.recording = recording;
			in.have_lens = true;
			// The capture result lags: it reports the frame exposed ~0.1 s ago.
			in.lens_d = lens.at(t - 0.1);
			in.lens_state = LensState::Locked;
			in.have_sharp = true;
			in.sharp_capture_t = t - 0.05;
			in.sharp = lens.sharpness(t - 0.05, in.have_subject ? in.subject_d + true_bias : 0.5f);
			const FocusRequest r = fc.step(in);
			if (r.send) {
				lens.request(t, r.dioptres);
				sends++;
			}
			t += dt;
		}
	}
	//! The most requests within any 1 s window.
	uint32_t
	max_rate() const
	{
		uint32_t best = 0;
		for (size_t i = 0; i < lens.request_times.size(); i++) {
			uint32_t n = 0;
			for (size_t j = i; j < lens.request_times.size() && lens.request_times[j] < lens.request_times[i] + 1.0;
			     j++) {
				n++;
			}
			best = std::max(best, n);
		}
		return best;
	}
};

void
test_linked_follows_without_hunting()
{
	Sim s;
	FocusParams p = s.fc.params();
	p.refine = false;
	s.fc.set_params(p);
	// No estimate: the camera's default is held, nothing is sent.
	s.run(2.0, [](double, float *) { return false; });
	CHECK(s.sends == 0);
	// A subject at 1 m (1 D) with noise smaller than the dead band.
	s.run(3.0, [](double t, float *d) {
		*d = 1.0f + 0.05f * (float)std::sin(t * 7.0);
		return true;
	});
	CHECK(s.sends == 1);
	CHECK_NEAR(s.lens.cmd, 1.0f, 0.06f);
	// Small drift inside the dead band: no request.
	const uint32_t n0 = s.sends;
	s.run(3.0, [](double, float *d) {
		*d = 1.12f;
		return true;
	});
	CHECK(s.sends == n0);
	// A passing hand (0.2 s at 4 D): no request (persistence).
	s.run(0.2, [](double, float *d) {
		*d = 4.0f;
		return true;
	});
	s.run(2.0, [](double, float *d) {
		*d = 1.0f;
		return true;
	});
	CHECK(s.sends == n0);
	// A real change: follows after the persistence time, once.
	s.run(2.0, [](double, float *d) {
		*d = 3.0f;
		return true;
	});
	CHECK(s.sends == n0 + 1);
	CHECK_NEAR(s.lens.cmd, 3.0f, 1e-4);
	// Too near for the lens: clamped to 9.09 D; infinity: 0.
	s.run(2.0, [](double, float *d) {
		*d = 20.0f;
		return true;
	});
	CHECK_NEAR(s.lens.cmd, 9.09f, 1e-4);
	s.run(2.0, [](double, float *d) {
		*d = -1.0f;
		return true;
	});
	CHECK_NEAR(s.lens.cmd, 0.0f, 1e-6);
	// A subject that wanders continuously: never more than ~3 requests a second.
	s.run(10.0, [](double t, float *d) {
		*d = 2.0f + 1.5f * (float)std::sin(t * 2.0);
		return true;
	});
	CHECK(s.max_rate() <= 3);
}

void
test_refinement_finds_the_peak()
{
	// The stereo estimate says 2.0 D; the image is sharpest at 2.25 D (the
	// lens' approximate calibration). The sweep moves the lens there.
	Sim s;
	auto subj = [](double, float *d) {
		*d = 2.0f;
		return true;
	};
	s.run(1.0, subj, 0.25f);
	CHECK_NEAR(s.lens.cmd, 2.0f, 1e-4);
	s.run(8.0, subj, 0.25f);
	const FocusStatus st = s.fc.status();
	std::printf("  refinement: %u requests, sweeps %u kept %u, offset %+.3f D, lens %.3f D\n", st.requests, st.sweeps,
	            st.sweeps_kept, st.offset_d, s.lens.cmd);
	CHECK(st.refined);
	CHECK(st.sweeps == 1);
	CHECK_NEAR(s.lens.cmd, 2.25f, 0.06f);
	CHECK(s.max_rate() <= 3);
	// It does not sweep again while the subject stays.
	const uint32_t n = s.sends;
	s.run(5.0, subj, 0.25f);
	CHECK(s.sends == n);
	// The offset follows small subject moves (3 D -> refocus with the offset).
	s.run(3.0, [](double, float *d) {
		*d = 2.4f;
		return true;
	}, 0.25f);
	CHECK_NEAR(s.lens.cmd, 2.4f + st.offset_d, 0.06f);
}

void
test_refinement_extends_and_keeps_centre()
{
	// Peak far from the estimate (+0.55 D): the sweep extends past its ends.
	Sim s;
	auto subj = [](double, float *d) {
		*d = 1.0f;
		return true;
	};
	s.run(10.0, subj, 0.55f);
	CHECK(s.fc.status().refined);
	CHECK_NEAR(s.lens.cmd, 1.55f, 0.1f);
	// Peak exactly at the estimate: the lens ends where stereo put it.
	Sim c;
	c.run(10.0, subj, 0.0f);
	CHECK(c.fc.status().refined);
	CHECK_NEAR(c.lens.cmd, 1.0f, 0.03f);
	// Switch off: no sweep.
	Sim off;
	FocusParams p = off.fc.params();
	p.refine = false;
	off.fc.set_params(p);
	off.run(10.0, subj, 0.3f);
	CHECK(off.fc.status().sweeps == 0);
	CHECK(off.sends == 1);
}

void
test_no_sweep_while_recording()
{
	Sim s;
	s.recording = true;
	auto subj = [](double, float *d) {
		*d = 2.0f;
		return true;
	};
	s.run(10.0, subj, 0.3f);
	CHECK(s.fc.status().sweeps == 0);
	// The subject changes while recording: one refinement is allowed.
	s.run(10.0, [](double, float *d) {
		*d = 4.0f;
		return true;
	}, 0.3f);
	CHECK(s.fc.status().sweeps == 1);
}

void
test_sweep_aborts_when_subject_moves()
{
	Sim s;
	s.run(1.6, [](double, float *d) {
		*d = 2.0f;
		return true;
	});
	// Mid-sweep (stable after 1 s, sweep starts ~1.3 s) the subject jumps.
	s.run(0.5, [](double, float *d) {
		*d = 2.0f;
		return true;
	});
	CHECK(s.fc.status().phase == FocusPhase::Sweeping);
	s.run(2.0, [](double, float *d) {
		*d = 5.0f;
		return true;
	});
	CHECK(s.fc.status().sweeps_aborted == 1);
	CHECK_NEAR(s.lens.cmd, 5.0f, 0.05f);
}

void
test_lock_manual_tap()
{
	Sim s;
	FocusParams p = s.fc.params();
	p.refine = false;
	s.fc.set_params(p);
	s.run(2.0, [](double, float *d) {
		*d = 1.0f;
		return true;
	});
	// Lock: the subject moves, the lens does not.
	s.fc.set_mode(FocusMode::Lock, s.t);
	const uint32_t n = s.sends;
	s.run(3.0, [](double, float *d) {
		*d = 3.0f;
		return true;
	});
	CHECK(s.sends == n);
	// A tap in Lock moves the held focus once to the tapped subject.
	s.fc.tap(s.t);
	s.run(1.0, [](double, float *d) {
		*d = 3.0f;
		return true;
	});
	CHECK(s.sends == n + 1);
	CHECK_NEAR(s.lens.cmd, 3.0f, 1e-4);
	s.run(2.0, [](double, float *d) {
		*d = 6.0f;
		return true;
	});
	CHECK(s.sends == n + 1);
	// Manual: the slider; a fast drag is rate-limited, the last value lands.
	s.fc.set_mode(FocusMode::Manual, s.t);
	CHECK_NEAR(s.fc.manual_d(), 3.0f, 1e-4);
	for (int i = 0; i < 20; i++) {
		s.fc.set_manual(0.2f * i, s.t, i == 19);
		s.run(0.05, [](double, float *d) {
			*d = 6.0f;
			return true;
		});
	}
	s.run(1.0, [](double, float *d) {
		*d = 6.0f;
		return true;
	});
	CHECK_NEAR(s.lens.cmd, 3.8f, 1e-4);
	CHECK(s.max_rate() <= 3);
	// Back to Linked: follows the subject again.
	s.fc.set_mode(FocusMode::Linked, s.t);
	s.run(2.0, [](double, float *d) {
		*d = 6.0f;
		return true;
	});
	CHECK_NEAR(s.lens.cmd, 6.0f, 1e-4);
}

void
test_resend_and_fixed_focus()
{
	Sim s;
	FocusParams p = s.fc.params();
	p.refine = false;
	s.fc.set_params(p);
	s.run(2.0, [](double, float *d) {
		*d = 2.0f;
		return true;
	});
	const uint32_t n = s.sends;
	// SUSPENDED -> AVAILABLE dropped our controls: the same distance goes out again.
	s.fc.resend();
	s.run(0.2, [](double, float *d) {
		*d = 2.0f;
		return true;
	});
	CHECK(s.sends == n + 1);
	CHECK_NEAR(s.lens.cmd, 2.0f, 1e-4);
	// A new stream: Linked starts from the default (no request without a
	// subject); Manual re-requests its distance; Lock its held distance.
	s.fc.reset(s.t);
	const uint32_t n2 = s.sends;
	s.run(1.0, [](double, float *) { return false; });
	CHECK(s.sends == n2);
	s.fc.set_mode(FocusMode::Manual, s.t);
	s.fc.set_manual(3.0f, s.t, true);
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd, 3.0f, 1e-4);
	s.fc.reset(s.t);
	s.lens.request(s.t, 0.5f); // the camera's default on the new stream
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd, 3.0f, 1e-4);
	s.fc.set_mode(FocusMode::Lock, s.t);
	s.fc.reset(s.t);
	s.lens.request(s.t, 0.5f);
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd, 3.0f, 1e-4);
		// A fixed-focus camera: never a request.
	FocusController f;
	FocusInput in;
	in.have_subject = true;
	in.subject_d = 2;
	for (int i = 0; i < 50; i++) {
		in.t = i * 0.1;
		CHECK(!f.step(in).send);
	}
}

void
test_depth_math()
{
	RectifiedCalibration k;
	k.valid = true;
	k.eye_w = 1920;
	k.eye_h = 1440;
	k.fx = k.fy = 1480;
	k.cx_left = k.cx_right = 959.5f;
	k.cy = 719.5f;
	k.baseline_mm = 25;
	// Z = f B / (d W): 1 m <-> d = 1480 * 0.025 / 1920 = 0.019271.
	const float d1 = disparity_from_dioptres(1.0f, k);
	CHECK_NEAR(d1, 1480.0 * 0.025 / 1920.0, 1e-7);
	CHECK_NEAR(dioptres_from_disparity(d1, k), 1.0, 1e-5);
	CHECK_NEAR(dioptres_from_disparity(2 * d1, k), 2.0, 1e-5);
	CHECK(dioptres_from_disparity(0, k) == 0);
	CHECK(dioptres_from_disparity(-0.01f, k) == 0);
	CHECK(std::isinf(metres_from_dioptres(0)));
	CHECK_NEAR(metres_from_dioptres(4), 0.25, 1e-7);
	CHECK(dioptres_from_metres(INFINITY) == 0);
	RectifiedCalibration none;
	CHECK(dioptres_from_disparity(0.02f, none) == 0);

	// Step back: far end at infinity (0), behind bound 0.02, front 0.01, near
	// content at 0.08: the plane can reach 0.02, the nearest content is
	// comfortable at d = 0.03, i.e. Z = 1 / (0.03 / d1) m.
	const float z = step_back_distance_m(0.08f, 0.0f, 0.0f, 0.01f, 0.02f, 0.0f, k);
	CHECK_NEAR(z, d1 / 0.03f, 1e-4);
	// A cap below the reach limits the plane: 0.015 + 0.01.
	CHECK_NEAR(step_back_distance_m(0.08f, 0.0f, 0.0f, 0.01f, 0.02f, 0.015f, k), d1 / 0.025f, 1e-4);
	// Unlimited behind: the current plane is kept.
	CHECK_NEAR(step_back_distance_m(0.08f, 0.0f, 0.02f, 0.01f, 1e6f, 0.0f, k), d1 / 0.03f, 1e-4);
	// The plane could already fit it (still on its way): from the current plane.
	CHECK_NEAR(step_back_distance_m(0.025f, 0.0f, 0.005f, 0.01f, 0.02f, 0.0f, k), d1 / 0.015f, 1e-4);
	CHECK(step_back_distance_m(0.08f, 0, 0, 0.01f, 0.02f, 0, none) == 0);

	const FormatCalibration f = format_calibration(k);
	CHECK_NEAR(f.focal_frac, 1480.0 / 1920.0, 1e-6);
	CHECK_NEAR(f.cx_frac, 0.5, 1e-6);
	CHECK_NEAR(f.cy_frac, 0.5, 1e-6);
	CHECK_NEAR(f.baseline_mm, 25, 0);

	CHECK(format_exposure(33250000, 725) == "1/30 s \xC2\xB7 ISO 725");
	CHECK(format_exposure(8333333, 0) == "1/120 s");
	CHECK(format_exposure(1000000, 100) == "1/1000 s \xC2\xB7 ISO 100");
	CHECK(format_exposure(0, 400) == "ISO 400");
	CHECK(format_exposure(0, 0).empty());
	CHECK(format_exposure(1500000000LL, 50) == "1.5 s \xC2\xB7 ISO 50");

	// Gradient energy: a sharp checkerboard beats its blurred copy; flat = 0.
	const uint32_t W = 64, H = 48;
	std::vector<uint8_t> sharp(W * H), blur(W * H), flat(W * H, 128);
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			sharp[y * W + x] = ((x / 4 + y / 4) & 1) ? 200 : 50;
		}
	}
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			int s = 0, n = 0;
			for (int dy = -2; dy <= 2; dy++) {
				for (int dx = -2; dx <= 2; dx++) {
					const int xx = (int)x + dx, yy = (int)y + dy;
					if (xx >= 0 && yy >= 0 && xx < (int)W && yy < (int)H) {
						s += sharp[yy * W + xx];
						n++;
					}
				}
			}
			blur[y * W + x] = (uint8_t)(s / n);
		}
	}
	const float gs = gradient_energy(sharp.data(), W, W, H, 8, 8, 40, 30);
	const float gb = gradient_energy(blur.data(), W, W, H, 8, 8, 40, 30);
	CHECK(gs > 2 * gb);
	CHECK(gradient_energy(flat.data(), W, W, H, 0, 0, W, H) == 0);
	// Clipped windows stay inside the plane.
	CHECK(gradient_energy(sharp.data(), W, W, H, -10, -10, 200, 200) > 0);
	CHECK(gradient_energy(sharp.data(), W, W, H, 100, 100, 10, 10) == 0);
}

} // namespace

int
main()
{
	test_linked_follows_without_hunting();
	test_refinement_finds_the_peak();
	test_refinement_extends_and_keeps_centre();
	test_no_sweep_while_recording();
	test_sweep_aborts_when_subject_moves();
	test_lock_manual_tap();
	test_resend_and_fixed_focus();
	test_depth_math();
	return CHECK_DONE();
}
