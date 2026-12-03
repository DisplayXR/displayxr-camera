// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The depth meter with something close to the lens: the wide near
 *         search on synthetic rectified pairs (near_synth.h), the near end's
 *         attack / release / beyond-the-search hold, the bar mapping, the
 *         TOO NEAR warning and its step-back distance. And that none of it
 *         moves the screen plane.
 */

#include "check.h"
#include "depth_math.h"
#include "near_probe.h"
#include "near_synth.h"
#include "ui_inputs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dxrcam;
using namespace nearsynth;

namespace {

constexpr float kFront = 0.11f, kBehind = 0.13f; // the phone's comfort bounds (eye widths)
constexpr uint64_t kProbeNs = 100000000ull;      // ten probes a second, as the app

NearEstimate
wide(const Scene &s)
{
	std::vector<float> gl, gr;
	grids(s, gl, gr);
	return near_probe_estimate(gl.data(), gr.data());
}

UiSources
phone_sources()
{
	UiSources s;
	s.camera.facing = Facing::Front;
	s.camera.phase = CameraPhase::Streaming;
	s.camera.camera.eye_w = 720;
	s.camera.camera.eye_h = 1280;
	s.camera.calib.valid = true;
	s.camera.calib.eye_w = 720;
	s.camera.calib.fx = 0.96f * 720; // hfov 55 deg
	s.camera.calib.baseline_mm = 15.2f;
	s.conv.comfort_front = kFront;
	s.conv.comfort_behind = kBehind;
	return s;
}

//! The app's loop: a probe, then three rendered frames stepping the convergence.
struct Rig
{
	Convergence cv;
	uint64_t t = 1000000000ull;
	float c = 0;
	bool have_c = false;
	Rig()
	{
		cv.set_comfort(kFront, kBehind, true);
	}
	UiInputs
	step(const std::vector<float> &gl, const std::vector<float> &gr)
	{
		cv.probe(gl.data(), gr.data(), t);
		for (int k = 0; k < 3; k++) {
			have_c = cv.value(t + k * 33333333ull, &c) || have_c;
		}
		t += kProbeNs;
		UiSources s = phone_sources();
		s.conv = cv.status();
		s.applied_convergence = c;
		s.convergence_valid = have_c;
		return build_ui_inputs(s);
	}
};

} // namespace

int
main()
{
	std::printf("wide search: a near patch is measured out to 0.48 eye widths, never over-read\n");
	{
		const Tex texs[] = {Tex::Strong, Tex::Low};
		const float covs[] = {0.3f, 0.5f, 0.8f};
		const float ds[] = {0.05f, 0.1f, 0.15f, 0.2f, 0.25f, 0.3f, 0.35f, 0.4f, 0.45f, 0.48f};
		int measured = 0, total = 0;
		for (Tex t : texs) {
			for (float cov : covs) {
				for (float d : ds) {
					Scene s;
					s.tex = t;
					s.coverage = cov;
					s.near_d = d;
					const NearEstimate e = wide(s);
					total++;
					CHECK(e.valid);
					CHECK(e.near_d <= d + 0.01f); // never nearer than the truth
					if (std::fabs(e.near_d - d) <= 0.01f) {
						measured++;
					} else {
						std::printf("  miss: tex %d cov %.2f d %.2f -> %.3f (%u blocks)\n", (int)t, cov, d, e.near_d,
						            e.blocks);
					}
				}
			}
		}
		std::printf("  %d / %d measured within 0.01\n", measured, total);
		CHECK(measured == total);
	}

	std::printf("wide search: the tablet's landscape eye (1920x1440, background 0.012)\n");
	{
		for (float d : {0.1f, 0.3f, 0.45f}) {
			Scene s;
			s.eye_w = 1920;
			s.eye_h = 1440;
			s.aspect = 1.2f;
			s.bg_d = 0.012f;
			s.coverage = 0.3f;
			s.near_d = d;
			const NearEstimate e = wide(s);
			std::printf("  d %.2f -> %.3f\n", d, e.near_d);
			CHECK_NEAR(e.near_d, d, 0.01);
		}
	}

	std::printf("wide search: no near content -> the background; a flat patch is never invented\n");
	{
		Scene bg;
		NearEstimate e = wide(bg);
		CHECK(e.valid);
		CHECK_NEAR(e.near_d, bg.bg_d, 0.005);
		CHECK_NEAR(e.far_d, bg.bg_d, 0.005);
		CHECK(!e.saturated);
		for (float cov : {0.15f, 0.3f, 0.5f, 0.8f}) {
			for (float d : {0.1f, 0.3f, 0.45f}) {
				for (Tex t : {Tex::Flat, Tex::Fingers}) {
					for (float bgc : {1.0f, 0.4f}) {
						Scene s;
						s.tex = t;
						s.coverage = cov;
						s.near_d = d;
						s.bg_contrast = bgc;
						e = wide(s);
						if (e.valid && e.near_d > d + 0.01f) {
							std::printf("  over-read: tex %d cov %.2f d %.2f bgc %.1f -> %.3f\n", (int)t, cov, d, bgc,
							            e.near_d);
						}
						CHECK(!e.valid || e.near_d <= d + 0.01f);
					}
				}
			}
		}
	}

	std::printf("wide search: at the search's end the estimate says 'at least this near'\n");
	{
		Scene s;
		s.coverage = 0.3f;
		s.near_d = kNearSearchMax;
		NearEstimate e = wide(s);
		CHECK(e.valid && e.saturated);
		CHECK_NEAR(e.near_d, kNearSearchMax, 0.01);
		s.near_d = 0.4f;
		CHECK(!wide(s).saturated);
	}

	std::printf("bar mapping: one scale over far overshoot + comfort box, then a quarter-bar warn zone\n");
	{
		const float f = kFront, b = kBehind;
		CHECK_NEAR(meter_fraction(-1.5f * b, f, b), 0.0, 1e-6);
		CHECK_NEAR(meter_fraction(f, f, b), kMeterBoxEnd, 1e-6);
		CHECK_NEAR(meter_fraction(kMeterNearPeg * f, f, b), 1.0, 1e-6);
		CHECK_NEAR(meter_fraction(2.0f * f, f, b), 0.875, 1e-6);
		CHECK_NEAR(meter_fraction(10.0f, f, b), 1.0, 1e-6);
		CHECK_NEAR(meter_fraction(-10.0f, f, b), 0.0, 1e-6);
		// Inside the box the far and near sides share one scale: the screen tick sits
		// at b / (b + f) of the box.
		const float box0 = meter_fraction(-b, f, b), scr = meter_fraction(0, f, b);
		CHECK_NEAR((scr - box0) / (kMeterBoxEnd - box0), b / (b + f), 1e-5);
		float prev = -1;
		for (float x = -0.3f; x <= 0.5f; x += 0.01f) {
			const float v = meter_fraction(x, f, b);
			CHECK(v >= prev);
			prev = v;
		}
	}

	std::printf("pipeline: a hand at 0.30 (beyond the rule's +-0.2) fills the warn zone; the plane stays put\n");
	{
		Scene bg, hand;
		hand.coverage = 0.3f;
		hand.near_d = 0.30f;
		std::vector<float> bl, br, hl, hr;
		grids(bg, bl, br);
		grids(hand, hl, hr);
		Rig r;
		UiInputs u;
		for (int i = 0; i < 20; i++) {
			u = r.step(bl, br);
		}
		const float c_before = r.c;
		CHECK(u.meter.visible && u.warning.kind == UiWarning::None);
		float max_dc = 0;
		std::vector<float> trace;
		for (int i = 0; i < 10; i++) {
			const float c0 = r.c;
			u = r.step(hl, hr);
			max_dc = std::max(max_dc, std::fabs(r.c - c0));
			trace.push_back(u.meter.scene_near);
		}
		const float want = meter_fraction(0.30f - r.c, kFront, kBehind);
		std::printf("  meter %.3f (want %.3f), c %.4f -> %.4f, trace %.2f %.2f %.2f\n", u.meter.scene_near, want,
		            c_before, r.c, trace[0], trace[1], trace[2]);
		CHECK_NEAR(u.meter.scene_near, want, 0.01);
		CHECK(u.meter.scene_near > 0.9f); // deep into the warn zone (0.75 .. 1)
		CHECK(u.warning.kind == UiWarning::TooNear);
		// Attack: the second probe after the hand appears (100-200 ms) shows it.
		CHECK(trace[1] >= 0.9f * want);
		CHECK(trace[0] < 0.6f); // one probe alone never moves it
		// The rule cannot see the hand: the screen plane did not move at all.
		CHECK(max_dc < 1e-4f);
		// Step back: until the hand is where the rule can measure it (0.2 -> 7.3 cm).
		const double z_rule = 0.96 * 0.0152 / kRuleSearchFrac;
		std::printf("  step back to %.3f m (rule's reach %.3f m)\n", u.warning.suggest_m, z_rule);
		CHECK_NEAR(u.warning.suggest_m, z_rule, 0.002);
		CHECK(!u.warning.offer_front_camera);

		// Release: slow (kReleaseTau), not one probe.
		std::vector<float> rel;
		for (int i = 0; i < 30; i++) {
			u = r.step(bl, br);
			rel.push_back(u.meter.scene_near);
		}
		const float base = meter_fraction(bg.bg_d - r.c, kFront, kBehind);
		const float span = want - base;
		std::printf("  release after 0.3 s %.2f, 1 s %.2f, 3 s %.2f (base %.2f)\n", rel[2], rel[9], rel[29], base);
		CHECK(rel[2] > base + 0.5f * span);  // still more than half way after 300 ms
		CHECK(rel[29] < base + 0.05f * span); // gone after 3 s
		CHECK(u.warning.kind == UiWarning::None);
	}

	std::printf("pipeline: a hand moving past the search's end stays pegged (saturated), then releases\n");
	{
		Scene bg, near40, past;
		near40.coverage = past.coverage = 0.3f;
		near40.near_d = 0.40f;
		past.near_d = 0.60f; // 2.4 cm on the phone: beyond kNearSearchMax
		std::vector<float> bl, br, al, ar, pl, pr;
		grids(bg, bl, br);
		grids(near40, al, ar);
		grids(past, pl, pr);
		// What the wide search alone sees past its end: only the background.
		{
			const NearEstimate e = near_probe_estimate(pl.data(), pr.data());
			std::printf("  alone at 0.60: near %.3f, unmatched region %u\n", e.near_d, e.unmatched_region);
			CHECK(e.near_d < 0.05f && e.unmatched_region >= 6);
		}
		Rig r;
		UiInputs u;
		for (int i = 0; i < 10; i++) {
			u = r.step(bl, br);
		}
		for (int i = 0; i < 5; i++) {
			u = r.step(al, ar);
		}
		CHECK(u.meter.scene_near >= 0.99f);
		for (int i = 0; i < 20; i++) {
			u = r.step(pl, pr);
			CHECK(u.meter.scene_near >= 0.99f);
		}
		ConvStatus st = r.cv.status();
		CHECK(st.near_saturated);
		CHECK(u.warning.kind == UiWarning::TooNear);
		for (int i = 0; i < 30; i++) {
			u = r.step(bl, br);
		}
		st = r.cv.status();
		CHECK(!st.near_saturated);
		CHECK(u.meter.scene_near < 0.6f);
		// An unmatched patch the meter did NOT see coming raises nothing.
		Rig r2;
		for (int i = 0; i < 10; i++) {
			u = r2.step(bl, br);
		}
		for (int i = 0; i < 10; i++) {
			u = r2.step(pl, pr);
		}
		std::printf("  past the end without the approach: meter %.2f, saturated %d\n", u.meter.scene_near,
		            (int)r2.cv.status().near_saturated);
		CHECK(!r2.cv.status().near_saturated);
		CHECK(u.meter.scene_near < 0.6f);
	}

	std::printf("pipeline: a large near subject inside the rule's reach goes on the screen (convergence, as before)\n");
	{
		Scene bg, hand;
		hand.coverage = 0.8f;
		hand.near_d = 0.15f;
		std::vector<float> bl, br, hl, hr;
		grids(bg, bl, br);
		grids(hand, hl, hr);
		Rig r;
		UiInputs u;
		for (int i = 0; i < 10; i++) {
			u = r.step(bl, br);
		}
		for (int i = 0; i < 30; i++) {
			u = r.step(hl, hr);
		}
		std::printf("  c %.3f, meter near %.2f screen %.2f\n", r.c, u.meter.scene_near, u.meter.screen);
		CHECK_NEAR(r.c, 0.15, 0.01);
		CHECK_NEAR(u.meter.scene_near, u.meter.screen, 0.02);
		CHECK(u.warning.kind == UiWarning::None);
	}

	std::printf("warning: TOO NEAR only past a clear margin over the front bound\n");
	{
		UiSources s = phone_sources();
		s.conv.measured = true;
		s.conv.meter_valid = true;
		s.conv.near_d = s.conv.meter_near_d = 0.0f;
		s.conv.far_d = s.conv.meter_far_d = 0.0f;
		s.applied_convergence = 0.0f;
		s.convergence_valid = true;
		s.conv.meter_near_d = 1.1f * kFront;
		CHECK(build_ui_inputs(s).warning.kind == UiWarning::None);
		s.conv.meter_near_d = 1.25f * kFront;
		CHECK(build_ui_inputs(s).warning.kind == UiWarning::TooNear);
		s.conv.meter_near_d = 0.05f;
		s.conv.near_saturated = true; // beyond the search: pegged, and a warning
		UiInputs u = build_ui_inputs(s);
		CHECK(u.warning.kind == UiWarning::TooNear);
		CHECK_NEAR(u.meter.scene_near, 1.0, 1e-6);
	}

	std::printf("step back: capped at what the rule can still converge on\n");
	{
		RectifiedCalibration k;
		k.valid = true;
		k.eye_w = 720;
		k.fx = 0.96f * 720;
		k.baseline_mm = 15.2f;
		const double fb = 0.96 * 0.0152;
		// Far end at 0.005, behind 0.13, front 0.11: the plane could go to 0.135 and
		// fit content at 0.245, but the rule only measures out to 0.2.
		CHECK_NEAR(step_back_distance_m(0.35f, 0.005f, 0.005f, kFront, kBehind, 0.25f, k), fb / 0.245, 1e-4);
		CHECK_NEAR(step_back_distance_m(0.35f, 0.005f, 0.005f, kFront, kBehind, 0.25f, k, 0.2f), fb / 0.2, 1e-4);
		// The far end lost (a hand filling the frame): still the rule's reach.
		CHECK_NEAR(step_back_distance_m(0.35f, 0.3f, 0.005f, kFront, kBehind, 0.25f, k, 0.2f), fb / 0.2, 1e-4);
	}
	std::printf("near end: the peak holds kPeakHoldS, then releases with kReleaseTau\n");
	{
		NearEnvelope env;
		NearSample far_s, near_s;
		far_s.valid = near_s.valid = true;
		far_s.near_d = 0.01f;
		near_s.near_d = 0.33f; // a hand at ~5 cm on the phone
		uint64_t t = 1000000000ull;
		env.update(far_s, t);
		env.update(near_s, t += kProbeNs);
		env.update(near_s, t += kProbeNs); // two agreeing probes: attack
		CHECK_NEAR(env.value(), 0.33, 1e-6);
		const uint64_t peak = t;
		// Hand gone: held for 1 s...
		while (t + kProbeNs < peak + 1000000000ull) {
			env.update(far_s, t += kProbeNs);
			CHECK_NEAR(env.value(), 0.33, 1e-6);
		}
		// ... then the first-order release: one tau after the hold, 63 % of the way.
		env.update(far_s, t = peak + 1000000000ull);
		for (int i = 0; i < 6; i++) {
			env.update(far_s, t += kProbeNs);
		}
		const float expect = 0.01f + 0.32f * std::exp(-0.6f / NearEnvelope::kReleaseTau);
		std::printf("  0.6 s after the hold: %.3f (first-order: %.3f)\n", env.value(), expect);
		CHECK_NEAR(env.value(), expect, 0.02);
		CHECK(NearEnvelope::kPeakHoldS == 1.0f);
	}

	std::printf("far end: never behind infinity (plain surface false matches)\n");
	{
		CHECK_NEAR(far_end_clamped(-0.032f), -kFarBehindInfinityTol, 1e-7);
		CHECK_NEAR(far_end_clamped(-0.002f), -0.002, 1e-7);
		CHECK_NEAR(far_end_clamped(0.02f), 0.02, 1e-7);
		// A plain ceiling: faint luma noise, different in each eye (sensor noise
		// on a textureless surface). Whatever the blocks "match", the meter's far
		// end does not read behind infinity, and no far end from the wide search
		// is taken from the blocks below the rule's texture floor.
		for (const float noise : {2.0f, 6.0f, 10.0f, 16.0f}) {
			std::vector<float> gl(kNearGridX * kNearGridY), gr(kNearGridX * kNearGridY);
			uint32_t seed = 12345;
			auto rnd = [&]() {
				seed = seed * 1664525u + 1013904223u;
				return (float)((seed >> 8) & 0xFFFF) / 65535.0f;
			};
			// Shading that both eyes share (a slow ramp across a plain ceiling)
			// plus sensor noise of a few luma that they do not.
			for (uint32_t y = 0; y < kNearGridY; y++) {
				for (uint32_t x = 0; x < kNearGridX; x++) {
					const float shade = 110.0f + 30.0f * (float)x / kNearGridX + 4.0f * std::sin((float)x * 0.09f);
					gl[y * kNearGridX + x] = shade + noise * (rnd() - 0.5f);
					gr[y * kNearGridX + x] = shade + noise * (rnd() - 0.5f);
				}
			}
			const NearEstimate e = near_probe_estimate(gl.data(), gr.data());
			Rig r;
			for (int i = 0; i < 5; i++) {
				r.step(gl, gr);
			}
			const ConvStatus st = r.cv.status();
			std::printf("  noise %.0f: wide valid %d far_valid %d far %.4f (%u blocks); rule far %.4f (measured %d); "
			            "meter far %.4f (valid %d)\n",
			            noise, (int)e.valid, (int)e.far_valid, e.far_d, e.blocks, st.far_d, (int)st.measured,
			            st.meter_far_d, (int)st.meter_valid);
			CHECK(!e.far_valid || e.far_d >= -kFarBehindInfinityTol);
			CHECK(!st.meter_valid || st.meter_far_d >= -kFarBehindInfinityTol - 1e-6f);
		}
		// Content "behind infinity" at the wide search's far end (-0.031, what the
		// plain ceiling read): the wide far end does not take blocks pinned at its
		// search's end, and the meter and the rule's far end are clamped.
		{
			Scene bi;
			bi.bg_d = -0.031f;
			std::vector<float> bl, br;
			grids(bi, bl, br);
			const NearEstimate e = near_probe_estimate(bl.data(), br.data());
			Rig r;
			for (int i = 0; i < 5; i++) {
				r.step(bl, br);
			}
			const ConvStatus st = r.cv.status();
			std::printf("  behind infinity: wide far_valid %d far %.4f; rule far %.4f (measured %d); meter far %.4f\n",
			            (int)e.far_valid, e.far_d, st.far_d, (int)st.measured, st.meter_far_d);
			CHECK(!e.far_valid || e.far_d > -0.03f);
			CHECK(st.meter_valid);
			CHECK_NEAR(st.meter_far_d, -kFarBehindInfinityTol, 1e-6);
		}
		// A real far scene (the background at ~3 m) keeps its far end.
		Scene bg;
		std::vector<float> bl, br;
		grids(bg, bl, br);
		Rig r2;
		for (int i = 0; i < 5; i++) {
			r2.step(bl, br);
		}
		CHECK_NEAR(r2.cv.status().meter_far_d, bg.bg_d, 0.005);
	}

	std::printf("distance labels: never more precise than half a pixel of disparity\n");
	{
		RectifiedCalibration k15;
		k15.valid = true;
		k15.eye_w = 720;
		k15.fx = 700.0f;
		k15.baseline_mm = 15.0f; // the phone's front pair: fx * B = 10.5 px m
		auto d_at = [](const RectifiedCalibration &k, float z) { return k.fx * k.baseline_mm / 1000.0f / z / k.eye_w; };
		CHECK_NEAR(meter_label_cutoff_m(k15), 5.25, 1e-4);
		CHECK(meter_distance_label(d_at(k15, 0.06f), k15) == "6 cm");
		CHECK(meter_distance_label(d_at(k15, 0.452f), k15) == "45 cm");
		CHECK(meter_distance_label(d_at(k15, 0.06f), k15, true) == "< 6 cm");
		CHECK(meter_distance_label(d_at(k15, 0.998f), k15) == "1 m");
		CHECK(meter_distance_label(d_at(k15, 1.4f), k15) == "1.5 m");
		CHECK(meter_distance_label(d_at(k15, 2.2f), k15) == "2 m");
		CHECK(meter_distance_label(d_at(k15, 2.9f), k15) == "3 m");
		CHECK(meter_distance_label(d_at(k15, 4.4f), k15) == "4 m");
		CHECK(meter_distance_label(d_at(k15, 5.2f), k15) == "5 m");
		CHECK(meter_distance_label(d_at(k15, 6.0f), k15) == "> 5 m");
		CHECK(meter_distance_label(d_at(k15, 15.0f), k15) == "> 5 m");
		CHECK(meter_distance_label(0.0f, k15) == "\xE2\x88\x9E");
		CHECK(meter_distance_label(-0.004f, k15) == "\xE2\x88\x9E");
		CHECK(meter_distance_label(0.4f / 720.0f, k15) == "\xE2\x88\x9E"); // within half a pixel

		RectifiedCalibration k45 = k15;
		k45.baseline_mm = 45.0f; // a 45 mm pair with the same fx: metres further out
		CHECK_NEAR(meter_label_cutoff_m(k45), 15.75, 1e-4);
		CHECK(meter_distance_label(d_at(k45, 0.5f), k45) == "50 cm");
		CHECK(meter_distance_label(d_at(k45, 1.6f), k45) == "1.5 m");
		CHECK(meter_distance_label(d_at(k45, 6.0f), k45) == "6 m");
		CHECK(meter_distance_label(d_at(k45, 12.4f), k45) == "12 m");
		CHECK(meter_distance_label(d_at(k45, 20.0f), k45) == "> 15 m");

		// No calibration: no label.
		RectifiedCalibration none;
		CHECK(meter_distance_label(0.1f, none).empty());

		// Through the UI inputs: the near and far ends of the phone's meter.
		UiSources s = phone_sources();
		s.camera.calib.fx = 700.0f;
		s.camera.calib.baseline_mm = 15.0f;
		s.conv.meter_valid = true;
		s.conv.meter_near_d = d_at(s.camera.calib, 0.30f);
		s.conv.meter_far_d = 0.0f;
		s.applied_convergence = 0.0f;
		s.convergence_valid = true;
		const UiInputs u = build_ui_inputs(s);
		CHECK(u.meter.near_label == "30 cm");
		CHECK(u.meter.far_label == "\xE2\x88\x9E");
		s.camera.calib.valid = false;
		CHECK(build_ui_inputs(s).meter.near_label.empty());
	}

	std::printf("screen plane distance: the applied convergence through the same formatter\n");
	{
		RectifiedCalibration k15;
		k15.valid = true;
		k15.eye_w = 720;
		k15.fx = 700.0f;
		k15.baseline_mm = 15.0f;
		auto d_at = [](const RectifiedCalibration &k, float z) { return k.fx * k.baseline_mm / 1000.0f / z / k.eye_w; };
		CHECK(meter_screen_label(d_at(k15, 0.452f), true, k15) == "45 cm");
		CHECK(meter_screen_label(d_at(k15, 1.4f), true, k15) == "1.5 m");
		CHECK(meter_screen_label(d_at(k15, 9.0f), true, k15) == "> 5 m");
		CHECK(meter_screen_label(0.0f, true, k15) == "\xE2\x88\x9E");     // plane at infinity
		CHECK(meter_screen_label(-0.003f, true, k15) == "\xE2\x88\x9E");  // behind it
		CHECK(meter_screen_label(d_at(k15, 0.452f), false, k15).empty()); // no convergence
		RectifiedCalibration none;
		CHECK(meter_screen_label(0.05f, true, none).empty()); // no calibration
		// Metres (the reticle under manual focus) round as a measured end does.
		CHECK(meter_distance_label_m(0.452f, k15) == "45 cm");
		CHECK(meter_distance_label_m(1.4f, k15) == "1.5 m");
		CHECK(meter_distance_label_m(20.0f, k15) == "> 5 m");
		CHECK(meter_distance_label_m(INFINITY, k15) == "\xE2\x88\x9E");
		CHECK(meter_distance_label_m(1.4f, none).empty());

		UiSources s = phone_sources();
		s.camera.calib = k15;
		s.conv.meter_valid = true;
		s.conv.meter_near_d = d_at(k15, 0.30f);
		s.conv.meter_far_d = 0.0f;
		s.convergence_valid = true;
		// The plane at the scene's near end: SCREEN reads what NEAR's end reads.
		s.applied_convergence = s.conv.meter_near_d;
		UiInputs u = build_ui_inputs(s);
		CHECK(u.meter.screen_label == "30 cm");
		CHECK(u.meter.screen_label == u.meter.near_label);
		// The plane at the far end (infinity): "∞", as the far end.
		s.applied_convergence = 0.0f;
		u = build_ui_inputs(s);
		CHECK(u.meter.screen_label == "\xE2\x88\x9E");
		CHECK(u.meter.screen_label == u.meter.far_label);
		// It follows the APPLIED convergence, not the probe's target.
		s.applied_convergence = d_at(k15, 0.452f);
		s.conv.target = d_at(k15, 2.0f);
		CHECK(build_ui_inputs(s).meter.screen_label == "45 cm");
		// Tapped: the reticle words its distance with the same formatter.
		s.conv.mode = ConvMode::Tap;
		s.conv.screen_d = s.applied_convergence;
		u = build_ui_inputs(s);
		CHECK(u.reticle.visible);
		CHECK(u.reticle.distance_text == "45 cm");
		CHECK(u.reticle.distance_text == u.meter.screen_label);
		// Hidden without a convergence or a calibration.
		s.convergence_valid = false;
		CHECK(build_ui_inputs(s).meter.screen_label.empty());
		s.convergence_valid = true;
		s.camera.calib.valid = false;
		u = build_ui_inputs(s);
		CHECK(u.meter.screen_label.empty());
		CHECK(u.reticle.distance_text.empty());
	}

	std::printf("screen label throttle: a new text at most every kScreenLabelMinIntervalS\n");
	{
		LabelThrottle th;
		CHECK(th.update("45 cm", 10.0) == "45 cm"); // appears at once
		CHECK(th.update("46 cm", 10.05) == "45 cm"); // too soon
		CHECK(th.update("47 cm", 10.20) == "45 cm");
		CHECK(th.update("47 cm", 10.25) == "47 cm"); // the interval passed
		CHECK(th.update("45 cm", 10.26) == "47 cm");
		CHECK(th.update("", 10.27).empty());           // hides at once
		CHECK(th.update("2 m", 10.28) == "2 m");       // and comes back at once
		// A value flickering every frame changes the text at most 4 times a second.
		int changes = 0;
		std::string last = th.shown();
		for (int i = 0; i < 60; i++) {
			const std::string &t = th.update(i % 2 ? "1 m" : "1.5 m", 11.0 + i / 60.0);
			if (t != last) {
				changes++;
				last = t;
			}
		}
		CHECK(changes <= 4);
		CHECK(changes >= 3);
	}
	return CHECK_DONE();
}
