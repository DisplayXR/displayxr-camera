// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Not a test: the depth meter's output against the TRUE near disparity
 *         on synthetic pairs (near_synth.h), through the real pipeline
 *         (Convergence + build_ui_inputs) on the phone's numbers. Prints one
 *         table per texture / background: the meter's scene_near (0 far .. 1
 *         near) after 3 s of a static hand, the ideal value for the true
 *         disparity at the same convergence in brackets, * = TOO NEAR.
 *         -v adds the near estimate, convergence, attack / release (probes) and
 *         the step-back distance.
 */
#include "near_synth.h"
#include "ui_inputs.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

using namespace dxrcam;
using namespace nearsynth;

static UiSources
src_base()
{
	UiSources s;
	s.camera.facing = Facing::Front;
	s.camera.phase = CameraPhase::Streaming;
	s.camera.camera.eye_w = 720;
	s.camera.camera.eye_h = 1280;
	s.camera.calib.valid = true;
	s.camera.calib.eye_w = 720;
	s.camera.calib.fx = 0.96f * 720;
	s.camera.calib.baseline_mm = 15.2f;
	return s;
}

struct Out
{
	float meter = -1, ideal = 0, near_d = 0, c = 0, suggest = 0;
	bool warn = false;
	int attack = -1;   // probes after the hand appears until the meter reaches 90 % of its final value
	int release = -1;  // probes after the hand leaves until the meter is back within 10 % of the background
};

static Out
run_case(const Scene &s, const std::vector<float> &bgl, const std::vector<float> &bgr, double *cost_ns, int *cost_n)
{
	const float front = 0.11f, behind = 0.13f;
	std::vector<float> gl, gr;
	grids(s, gl, gr);
	Convergence cv;
	cv.set_comfort(front, behind, true);
	uint64_t t = 1000000000ull;
	float c = 0;
	Out o;
	std::vector<float> trace;
	UiInputs u;
	float bg_meter = -1;
	for (int i = 0; i < 70; i++) {
		const bool hand = i >= 10 && i < 40;
		auto t0 = std::chrono::steady_clock::now();
		cv.probe(hand ? gl.data() : bgl.data(), hand ? gr.data() : bgr.data(), t);
		*cost_ns += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
		(*cost_n)++;
		for (int k = 0; k < 3; k++) {
			cv.value(t + k * 33333333ull, &c);
		}
		t += 100000000ull;
		UiSources us = src_base();
		us.conv = cv.status();
		us.applied_convergence = c;
		us.convergence_valid = true;
		u = build_ui_inputs(us);
		trace.push_back(u.meter.visible ? u.meter.scene_near : -1.f);
		if (i == 9) {
			bg_meter = trace.back();
		}
		if (i == 39) {
			o.meter = trace.back();
			o.near_d = us.conv.meter_valid ? us.conv.meter_near_d : us.conv.near_d;
			o.c = c;
			o.warn = u.warning.kind == UiWarning::TooNear;
			o.suggest = u.warning.suggest_m;
			o.ideal = meter_fraction(s.near_d - c, front, behind);
		}
	}
	for (int i = 10; i < 40; i++) {
		if (o.meter > bg_meter + 0.02f && trace[i] >= bg_meter + 0.9f * (o.meter - bg_meter)) {
			o.attack = i - 10;
			break;
		}
	}
	for (int i = 40; i < 70; i++) {
		if (o.meter > bg_meter + 0.02f && trace[i] <= bg_meter + 0.1f * (o.meter - bg_meter)) {
			o.release = i - 40;
			break;
		}
	}
	return o;
}

int
main(int argc, char **argv)
{
	const bool detail = argc > 1 && std::strcmp(argv[1], "-v") == 0;
	const Tex texs[] = {Tex::Strong, Tex::Low, Tex::Fingers, Tex::Flat};
	const char *tn[] = {"strong", "low", "fingers", "flat"};
	const float bgcs[] = {1.0f, 0.4f};
	const float covs[] = {0.05f, 0.15f, 0.3f, 0.5f, 0.8f};
	const float ds[] = {0.05f, 0.1f, 0.15f, 0.2f, 0.25f, 0.3f, 0.35f, 0.4f, 0.45f};
	double cost_ns = 0;
	int cost_n = 0;
	for (float bgc : bgcs) {
		Scene bg;
		bg.bg_contrast = bgc;
		std::vector<float> bgl, bgr;
		grids(bg, bgl, bgr);
		for (int ti = 0; ti < 4; ti++) {
			std::printf("\n%s patch, background contrast %.1f: meter scene_near (ideal) [* = TOO NEAR]\n", tn[ti], bgc);
			std::printf("d_true  ");
			for (float cv : covs) {
				std::printf("|  cov %2.0f%%        ", cv * 100);
			}
			std::printf("\n");
			for (float d : ds) {
				std::printf("%5.2f   ", d);
				for (float cv : covs) {
					Scene s;
					s.near_d = d;
					s.coverage = cv;
					s.tex = texs[ti];
					s.bg_contrast = bgc;
					Out o = run_case(s, bgl, bgr, &cost_ns, &cost_n);
					std::printf("| %5.2f (%4.2f)%s  ", o.meter, o.ideal, o.warn ? "*" : " ");
					if (detail) {
						std::printf("[n%.3f c%.3f a%d r%d s%.2f] ", o.near_d, o.c, o.attack, o.release, o.suggest);
					}
				}
				std::printf("\n");
			}
		}
	}
	std::printf("probe cost (host, per probe incl. all estimates): %.3f ms\n", cost_ns / cost_n / 1e6);
	return 0;
}
