// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The stereo autofocus (src/focus_controller.h) against a simulated lens and
// camera, and the metric depth helpers (src/depth_math.h).
//
// The simulation is deliberately unkind: the camera worker applies a request
// 0-100 ms after the controller sends it; the lens then moves for 260 ms
// (reporting SEARCHING) before it reports the new distance LOCKED; frames come
// at 29.8 fps and the controller sees the newest one at 10 Hz, with THAT
// frame's capture result; the sharpness has multiplicative noise; and the
// exposure drifts (energy and mean luma both follow it).

#include "check.h"
#include "depth_math.h"
#include "focus_controller.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace dxrcam;

namespace {

struct SimLens
{
	struct Move
	{
		double t_apply; //!< when the lens starts moving
		float from, to;
	};
	std::vector<Move> moves;
	float start = 0.5f;
	double settle = 0.26;
	std::vector<double> request_times;
	std::vector<float> request_values;
	std::mt19937 rng{1234};
	double max_apply_delay = 0.1;
	void
	request(double t, float d)
	{
		std::uniform_real_distribution<double> U(0.0, max_apply_delay);
		const float from = moves.empty() ? start : moves.back().to;
		moves.push_back({t + U(rng), from, d});
		request_times.push_back(t);
		request_values.push_back(d);
	}
	//! Where the lens is at time t and whether it is moving.
	float
	at(double t, bool *moving = nullptr) const
	{
		float pos = start;
		bool mv = false;
		for (const Move &m : moves) {
			if (t < m.t_apply) {
				break;
			}
			mv = t - m.t_apply < settle;
			pos = mv ? m.from : m.to;
		}
		if (moving) {
			*moving = mv;
		}
		return pos;
	}
	float
	cmd() const
	{
		return moves.empty() ? start : moves.back().to;
	}
};

struct Sim
{
	FocusController fc;
	SimLens lens;
	double t = 0;
	double dt = 0.1; // the convergence worker's 10 Hz
	bool recording = false;
	bool frames = true;    //!< false: no sharpness window (a quarter turn)
	double noise = 0.02;   //!< relative sharpness noise (1 sigma)
	double drift = 0.3;    //!< exposure drift amplitude
	double peak_width = 0.35;
	uint32_t sends = 0;
	std::mt19937 rng{99};

	explicit Sim(FocusCalibration cal = FocusCalibration::Approximate)
	{
		FocusCaps c;
		c.can_focus = true;
		c.nearest_d = 9.09f;
		c.default_d = 0.5f;
		c.calibration = cal;
		fc.set_caps(c);
	}
	void
	run(double secs, std::function<bool(double, float *)> subject, float true_bias = 0.0f)
	{
		std::normal_distribution<double> N(0.0, 1.0);
		const double end = t + secs;
		while (t < end - 1e-9) {
			FocusInput in;
			in.t = t;
			in.have_subject = subject(t, &in.subject_d);
			in.recording = recording;
			// The newest frame: exposed up to one frame period ago, results with it.
			const double fp = 1.0 / 29.8;
			const double tc = std::floor((t - 0.05) / fp) * fp;
			bool moving = false;
			const float pos = lens.at(tc, &moving);
			in.have_lens = true;
			in.lens_d = lens.at(t - 0.05);
			in.lens_state = LensState::Locked;
			if (frames) {
				const float truth = in.have_subject ? in.subject_d + true_bias : 0.5f;
				const double e = (pos - truth) / peak_width;
				const double expo = 1.0 + drift * std::sin(tc / 3.0);
				const double sharp = (100.0 * std::exp(-e * e) + 2.0) * (1.0 + noise * N(rng));
				in.have_sharp = true;
				in.sharp_mean = (float)(60.0 * expo);
				in.sharp_energy = (float)(sharp * in.sharp_mean * in.sharp_mean / 100.0);
				in.sharp_capture_t = tc;
				in.sharp_has_lens = true;
				in.sharp_lens_d = pos;
				in.sharp_lens_state = moving ? LensState::Searching : LensState::Locked;
			}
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

std::function<bool(double, float *)>
at_d(float d)
{
	return [d](double, float *o) {
		*o = d;
		return true;
	};
}

void
no_refine(Sim &s)
{
	FocusParams p = s.fc.params();
	p.refine = false;
	s.fc.set_params(p);
}

void
test_linked_follows_without_hunting()
{
	Sim s;
	no_refine(s);
	// No estimate: the camera's default is held, nothing is sent.
	s.run(2.0, [](double, float *) { return false; });
	CHECK(s.sends == 0);
	// A subject at 1 m (1 D) with noise smaller than the dead band.
	s.run(3.0, [](double t, float *d) {
		*d = 1.0f + 0.05f * (float)std::sin(t * 7.0);
		return true;
	});
	CHECK(s.sends == 1);
	CHECK_NEAR(s.lens.cmd(), 1.0f, 0.06f);
	const uint32_t n0 = s.sends;
	s.run(3.0, at_d(1.12f)); // drift inside the dead band: no request
	CHECK(s.sends == n0);
	s.run(0.2, at_d(4.0f)); // a passing hand: no request (persistence)
	s.run(2.0, at_d(1.0f));
	CHECK(s.sends == n0);
	s.run(2.0, at_d(3.0f)); // a real change: once
	CHECK(s.sends == n0 + 1);
	CHECK_NEAR(s.lens.cmd(), 3.0f, 1e-4);
	s.run(2.0, at_d(20.0f)); // too near: the lens' nearest
	CHECK_NEAR(s.lens.cmd(), 9.09f, 1e-4);
	s.run(2.0, at_d(-1.0f)); // past infinity: 0
	CHECK_NEAR(s.lens.cmd(), 0.0f, 1e-6);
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
	// lens' approximate calibration): noise, apply delay and exposure drift on.
	Sim s;
	s.run(1.0, at_d(2.0f), 0.25f);
	CHECK_NEAR(s.lens.cmd(), 2.0f, 1e-4);
	s.run(10.0, at_d(2.0f), 0.25f);
	const FocusStatus st = s.fc.status();
	std::printf("  refinement: %u requests, sweeps %u kept %u, offset %+.3f D, lens %.3f D\n", st.requests, st.sweeps,
	            st.sweeps_kept, st.offset_d, s.lens.cmd());
	CHECK(st.refined && st.sweeps == 1 && st.sweeps_kept == 1);
	CHECK_NEAR(s.lens.cmd(), 2.25f, 0.06f);
	CHECK(s.max_rate() <= 3);
	const uint32_t n = s.sends;
	s.run(5.0, at_d(2.0f), 0.25f); // no second sweep while the subject stays
	CHECK(s.sends == n);
	s.run(3.0, at_d(2.4f), 0.25f); // the offset follows small subject moves
	CHECK_NEAR(s.lens.cmd(), 2.4f + st.offset_d, 0.06f);
}

void
test_refinement_extends_and_keeps_centre()
{
	Sim s; // peak far from the estimate: the sweep extends past its ends
	s.run(12.0, at_d(1.0f), 0.55f);
	CHECK(s.fc.status().refined);
	CHECK_NEAR(s.lens.cmd(), 1.55f, 0.1f);
	Sim c; // peak exactly at the estimate: the lens ends where stereo put it
	c.run(12.0, at_d(1.0f), 0.0f);
	CHECK(c.fc.status().refined);
	CHECK_NEAR(c.lens.cmd(), 1.0f, 1e-4);
	Sim off; // switched off: no sweep
	no_refine(off);
	off.run(12.0, at_d(1.0f), 0.3f);
	CHECK(off.fc.status().sweeps == 0 && off.sends == 1);
}

//! The reviewer's case: a subject at infinity (0 D), the lens sharpest there.
//! The sweep's candidates are {0, 0.2} (the -0.2 one clamps onto 0): the
//! centre must stay 0, not "point 1". Same at the near end.
void
test_sweep_centre_at_range_ends()
{
	for (float end : {0.0f, 9.09f}) {
		Sim s;
		s.lens.start = end;
		s.run(14.0, at_d(end), 0.0f);
		std::printf("  range end %.2f D: lens %.3f D, sweeps %u kept %u\n", end, s.lens.cmd(), s.fc.status().sweeps,
		            s.fc.status().sweeps_kept);
		CHECK(s.fc.status().sweeps >= 1);
		CHECK_NEAR(s.lens.cmd(), end, 0.03f);
	}
}

void
test_noise_keeps_the_stereo_distance()
{
	// Very noisy sharpness (high ISO, a dark scene): no sweep result beats the
	// centre by 3 standard errors: the lens stays on the stereo distance.
	int moved = 0;
	for (int k = 0; k < 10; k++) {
		Sim s;
		s.noise = 0.6;
		s.rng.seed(1000 + k);
		s.run(14.0, at_d(2.0f), 0.0f);
		moved += std::fabs(s.lens.cmd() - 2.0f) > 0.01f ? 1 : 0;
	}
	std::printf("  noisy sharpness: %d of 10 runs moved off the stereo distance\n", moved);
	CHECK(moved <= 1);
	// Exposure drift alone (no noise): normalisation keeps the right answer.
	Sim d;
	d.noise = 0;
	d.drift = 0.8;
	d.run(12.0, at_d(2.0f), 0.25f);
	CHECK_NEAR(d.lens.cmd(), 2.25f, 0.06f);
}

void
test_no_sweep_while_recording()
{
	Sim s;
	s.recording = true;
	s.run(10.0, at_d(2.0f), 0.3f);
	CHECK(s.fc.status().sweeps == 0);
	s.run(10.0, at_d(4.0f), 0.3f); // a new subject while recording: stereo only
	CHECK(s.fc.status().sweeps == 0);
	CHECK_NEAR(s.lens.cmd(), 4.0f, 1e-4);
	// Recording starts in the middle of a sweep: it stops, the lens returns.
	Sim m;
	m.run(2.2, at_d(2.0f), 0.3f);
	CHECK(m.fc.status().phase == FocusPhase::Sweeping);
	m.recording = true;
	m.run(1.0, at_d(2.0f), 0.3f);
	CHECK(m.fc.status().phase != FocusPhase::Sweeping);
	CHECK_NEAR(m.lens.cmd(), 2.0f, 1e-4);
}

void
test_sweep_aborts_and_returns()
{
	// The subject moves mid-sweep: abort, lens to the new stereo distance.
	Sim s;
	s.run(2.2, at_d(2.0f));
	CHECK(s.fc.status().phase == FocusPhase::Sweeping);
	s.run(2.0, at_d(5.0f));
	CHECK(s.fc.status().sweeps_aborted == 1);
	CHECK_NEAR(s.lens.cmd(), 5.0f, 0.05f);
	// A quarter turn mid-sweep (no sharpness window any more): the step times
	// out, the sweep aborts, the lens goes back to the stereo distance, and
	// Linked follows again.
	Sim q;
	q.run(2.2, at_d(2.0f));
	CHECK(q.fc.status().phase == FocusPhase::Sweeping);
	q.frames = false;
	q.run(6.0, at_d(2.0f)); // and no new sweep while there is nothing to measure
	CHECK(q.fc.status().phase != FocusPhase::Sweeping);
	CHECK(q.fc.status().sweeps_aborted == 1);
	CHECK_NEAR(q.lens.cmd(), 2.0f, 1e-4);
	q.run(2.0, at_d(3.0f));
	CHECK_NEAR(q.lens.cmd(), 3.0f, 1e-4);
	// No subject mid-sweep: back to where the sweep started.
	Sim n;
	n.run(2.2, at_d(2.0f));
	CHECK(n.fc.status().phase == FocusPhase::Sweeping);
	n.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(n.lens.cmd(), 2.0f, 1e-4);
	// Lock mid-sweep: back to the sweep's centre, then held.
	Sim l;
	l.run(2.2, at_d(2.0f));
	CHECK(l.fc.status().phase == FocusPhase::Sweeping);
	l.fc.set_mode(FocusMode::Lock, l.t);
	l.run(1.0, at_d(2.0f));
	CHECK_NEAR(l.lens.cmd(), 2.0f, 1e-4);
	const uint32_t k = l.sends;
	l.run(3.0, at_d(6.0f));
	CHECK(l.sends == k);
}

void
test_calibration_levels()
{
	// UNCALIBRATED: stereo dioptres are not lens units. Linked searches by
	// contrast alone (coarse over the range, then fine), never sends the
	// stereo value. Truth at 3.7 lens units; stereo claims 2.0.
	Sim u(FocusCalibration::Uncalibrated);
	u.peak_width = 0.8;
	u.run(20.0, at_d(2.0f), 1.7f);
	std::printf("  uncalibrated: lens %.3f (truth 3.7), sweeps %u\n", u.lens.cmd(), u.fc.status().sweeps);
	CHECK(!u.fc.stereo_usable());
	CHECK_NEAR(u.lens.cmd(), 3.7f, 0.25f);
	for (float v : u.lens.request_values) {
		CHECK(std::fabs(v - 2.0f) > 1e-3f); // the stereo value is never sent as such
	}
	// CALIBRATED: the stereo distance, no sweep unless asked for.
	Sim c(FocusCalibration::Calibrated);
	c.run(10.0, at_d(2.0f), 0.25f);
	CHECK(c.fc.status().sweeps == 0);
	CHECK_NEAR(c.lens.cmd(), 2.0f, 1e-4);
	Sim c2(FocusCalibration::Calibrated);
	FocusParams p = c2.fc.params();
	p.refine_calibrated = true;
	c2.fc.set_params(p);
	c2.run(12.0, at_d(2.0f), 0.25f);
	CHECK(c2.fc.status().sweeps >= 1);
}

void
test_lock_manual_tap()
{
	Sim s;
	no_refine(s);
	s.run(2.0, at_d(1.0f));
	s.fc.set_mode(FocusMode::Lock, s.t);
	const uint32_t n = s.sends;
	s.run(3.0, at_d(3.0f));
	CHECK(s.sends == n);
	s.fc.tap(s.t); // a tap in Lock moves the held focus once
	s.run(1.0, at_d(3.0f));
	CHECK(s.sends == n + 1);
	CHECK_NEAR(s.lens.cmd(), 3.0f, 1e-4);
	s.run(2.0, at_d(6.0f));
	CHECK(s.sends == n + 1);
	s.fc.set_mode(FocusMode::Manual, s.t);
	CHECK_NEAR(s.fc.manual_d(), 3.0f, 1e-4);
	for (int i = 0; i < 20; i++) {
		s.fc.set_manual(0.2f * i, s.t, i == 19);
		s.run(0.05, at_d(6.0f));
	}
	s.run(1.0, at_d(6.0f));
	CHECK_NEAR(s.lens.cmd(), 3.8f, 1e-4); // the last value lands
	CHECK(s.max_rate() <= 3);
	s.fc.set_mode(FocusMode::Linked, s.t);
	s.run(2.0, at_d(6.0f));
	CHECK_NEAR(s.lens.cmd(), 6.0f, 1e-4);
}

void
test_resend_and_fixed_focus()
{
	Sim s;
	no_refine(s);
	s.run(2.0, at_d(2.0f));
	const uint32_t n = s.sends;
	s.fc.resend();
	s.run(0.2, at_d(2.0f));
	CHECK(s.sends == n + 1);
	CHECK_NEAR(s.lens.cmd(), 2.0f, 1e-4);
	s.fc.reset(s.t); // a new stream: Linked starts from the default
	const uint32_t n2 = s.sends;
	s.run(1.0, [](double, float *) { return false; });
	CHECK(s.sends == n2);
	s.fc.set_mode(FocusMode::Manual, s.t);
	s.fc.set_manual(3.0f, s.t, true);
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd(), 3.0f, 1e-4);
	s.fc.reset(s.t);
	s.lens.request(s.t, 0.5f); // the camera's default on the new stream
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd(), 3.0f, 1e-4);
	s.fc.set_mode(FocusMode::Lock, s.t);
	s.fc.reset(s.t);
	s.lens.request(s.t, 0.5f);
	s.run(1.0, [](double, float *) { return false; });
	CHECK_NEAR(s.lens.cmd(), 3.0f, 1e-4);
	FocusController f; // fixed focus: never a request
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
	float mean = 0;
	gradient_energy(flat.data(), W, W, H, 0, 0, W, H, &mean);
	CHECK_NEAR(mean, 128, 1e-4);
	// Normalised: a doubled exposure (energy x4, mean x2) scores the same.
	std::vector<uint8_t> half(W * H), full(W * H);
	for (uint32_t i = 0; i < W * H; i++) {
		half[i] = (uint8_t)(sharp[i] / 2);
		full[i] = (uint8_t)((sharp[i] / 2) * 2);
	}
	float mh, mf;
	const float eh = gradient_energy(half.data(), W, W, H, 8, 8, 40, 30, &mh);
	const float ef = gradient_energy(full.data(), W, W, H, 8, 8, 40, 30, &mf);
	CHECK_NEAR(normalized_sharpness(ef, mf) / normalized_sharpness(eh, mh), 1.0, 0.01);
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
	test_sweep_centre_at_range_ends();
	test_noise_keeps_the_stereo_distance();
	test_no_sweep_while_recording();
	test_sweep_aborts_and_returns();
	test_calibration_levels();
	test_lock_manual_tap();
	test_resend_and_fixed_focus();
	test_depth_math();
	return CHECK_DONE();
}
