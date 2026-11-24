// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The convergence wrapper on a synthetic rectified pair: a textured
 *         subject at a KNOWN file-format disparity d (x_left - x_right) in front
 *         of a textured background at infinity (d = 0). The rule must put the
 *         subject on the screen plane, i.e. deliver convergence ~ d, in the
 *         file sign — the sign conversion around the vendored rule is what this
 *         pins.
 */

#include "convergence.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace dxrcam;

static int g_fail = 0;
#define CHECK(cond)                                                                                                    \
	do {                                                                                                           \
		if (!(cond)) {                                                                                         \
			std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)
#define CHECK_NEAR(a, b, tol)                                                                                          \
	do {                                                                                                           \
		const double _a = (a), _b = (b);                                                                       \
		if (!(std::fabs(_a - _b) <= (tol))) {                                                                  \
			std::printf("  FAIL %s:%d: %s = %.5f, expected %.5f +- %.5f\n", __FILE__, __LINE__, #a, _a,   \
			            _b, (double)(tol));                                                                \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)

namespace {

constexpr uint32_t kEyeW = 1280, kEyeH = 720;

//! Blocky random texture: one value per 10x40 px tile, so it survives the 5x30 px grid cells.
struct Texture
{
	uint32_t seed;
	uint8_t
	at(int x, int y) const
	{
		uint32_t h = (uint32_t)((x >= 0 ? x : x - 9) / 10) * 73856093u ^ (uint32_t)(y / 40) * 19349663u ^ seed;
		h ^= h >> 13;
		h *= 0x5bd1e995u;
		h ^= h >> 15;
		return (uint8_t)(30 + h % 200);
	}
};

/*!
 * An SBS Y plane (pitch 2*kEyeW): background at infinity, a subject rectangle
 * (centred, 50 % x 70 %) at disparity @p d_px = x_left - x_right in pixels.
 */
std::vector<uint8_t>
make_pair(int d_px, int move_px = 0, int width_div = 2)
{
	const Texture bg{0x1234u}, subj{0xbeefu};
	std::vector<uint8_t> y((size_t)2 * kEyeW * kEyeH);
	const int half = (int)kEyeW / (2 * width_div);
	const int sx0 = (int)kEyeW / 2 - half + move_px, sx1 = (int)kEyeW / 2 + half + move_px;
	const int sy0 = (int)(kEyeH * 0.15), sy1 = (int)(kEyeH * 0.85);
	for (int row = 0; row < (int)kEyeH; row++) {
		uint8_t *l = &y[(size_t)row * 2 * kEyeW];
		uint8_t *r = l + kEyeW;
		const bool in_rows = row >= sy0 && row < sy1;
		for (int x = 0; x < (int)kEyeW; x++) {
			// Left eye: the subject at [sx0, sx1).
			l[x] = (in_rows && x >= sx0 && x < sx1) ? subj.at(x - sx0, row) : bg.at(x, row);
			// Right eye: the same subject d_px further LEFT (x_right = x_left - d).
			const int rx0 = sx0 - d_px, rx1 = sx1 - d_px;
			r[x] = (in_rows && x >= rx0 && x < rx1) ? subj.at(x - rx0, row) : bg.at(x, row);
		}
	}
	return y;
}

//! Upright grids of both eyes through the APP's own code (upright_grids). With
//! @p rot180 the frame is delivered turned by half a turn (as a camera held the
//! other way up delivers it), and upright_grids must turn it back AND swap the
//! lenses.
void
grids(const std::vector<uint8_t> &y, bool rot180, std::vector<float> &gl, std::vector<float> &gr)
{
	gl.assign(U_STEREO_AUTO_CELLS, 0.0f);
	gr.assign(U_STEREO_AUTO_CELLS, 0.0f);
	const uint32_t W = 2 * kEyeW;
	if (!rot180) {
		CHECK(upright_grids(y.data(), y.data() + kEyeW, W, kEyeW, kEyeH, 0, gl.data(), gr.data()));
		return;
	}
	std::vector<uint8_t> t(y.size());
	for (uint32_t row = 0; row < kEyeH; row++) {
		for (uint32_t x = 0; x < W; x++) {
			t[(size_t)(kEyeH - 1 - row) * W + (W - 1 - x)] = y[(size_t)row * W + x];
		}
	}
	// The delivered (turned) frame's halves, as the source hands them over.
	CHECK(upright_grids(t.data(), t.data() + kEyeW, W, kEyeW, kEyeH, 180, gl.data(), gr.data()));
}

float
run(Convergence &c, const std::vector<float> &gl, const std::vector<float> &gr, int probes)
{
	static uint64_t t = 1000000000ull; // one clock for the whole test: never goes back
	for (int i = 0; i < probes; i++) {
		c.probe(gl.data(), gr.data(), t);
		float x;
		(void)c.value(t, &x); // the render loop steps the follower every frame
		t += 100000000ull;
	}
	float v = NAN;
	CHECK(c.value(t, &v));
	return v;
}

} // namespace

int
main()
{
	const int d_px = 77; // ~6 % of the eye width
	const float d = (float)d_px / kEyeW;
	const auto y = make_pair(d_px);
	std::vector<float> gl, gr;

	std::printf("auto: a centred subject at d = %.4f goes on the screen plane\n", d);
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false); // no comfort clamp: test the rule itself
		const float v = run(c, gl, gr, 6);
		const ConvStatus s = c.status();
		std::printf("  convergence %.4f; near %.4f screen %.4f far %.4f, %u blocks\n", v, s.near_d, s.screen_d,
		            s.far_d, s.blocks);
		CHECK_NEAR(v, d, 0.006);
		CHECK(s.measured);
		CHECK_NEAR(s.near_d, d, 0.006); // file sign: the nearest content has the LARGEST d
		CHECK_NEAR(s.far_d, 0.0, 0.006); // the background at infinity
		CHECK(s.near_d > s.far_d);
		CHECK(!s.clamped);
	}

	std::printf("auto: the same scene delivered turned by 180 degrees\n");
	{
		grids(y, true, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		const float v = run(c, gl, gr, 6);
		std::printf("  convergence %.4f\n", v);
		CHECK_NEAR(v, d, 0.006);
	}

	std::printf("auto: swapped eyes give the opposite sign (the conversion is not symmetric by accident)\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		uint64_t t = 1000000000ull;
		for (int i = 0; i < 6; i++, t += 100000000ull) {
			c.probe(gr.data(), gl.data(), t);
		}
		const ConvStatus s = c.status();
		std::printf("  near %.4f far %.4f\n", s.near_d, s.far_d);
		CHECK(s.measured);
		CHECK_NEAR(std::fmin(s.near_d, s.far_d), -d, 0.006);
	}

	std::printf("tap: on the background -> ~0; on the subject -> ~d\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		c.tap(0.08f, 0.5f);
		float v = run(c, gl, gr, 6);
		ConvStatus s = c.status();
		std::printf("  background tap: convergence %.4f (mode %u)\n", v, (unsigned)s.mode);
		CHECK(s.mode == ConvMode::Tap);
		CHECK_NEAR(v, 0.0, 0.006);
		c.tap(0.5f, 0.5f);
		v = run(c, gl, gr, 5); // a tap is a cut: a fast ramp (a few frames), not the slow drift
		s = c.status();
		std::printf("  subject tap: convergence %.4f (target %.4f)\n", v, s.target);
		CHECK_NEAR(s.target, d, 0.006);
		CHECK_NEAR(v, d, 0.002);
		c.automatic();
		CHECK(c.status().mode == ConvMode::Auto);
	}

	std::printf("tap: a small subject that moves is followed, and so is its new depth\n");
	{
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		grids(make_pair(d_px, 0, 6), false, gl, gr); // a subject 1/6 of the width
		c.tap(0.5f, 0.5f);
		run(c, gl, gr, 3);
		CHECK_NEAR(c.status().target, d, 0.006);
		int x = 0;
		for (int i = 0; i < 6; i++) { // 30 px per probe to the right
			x += 30;
			grids(make_pair(d_px, x, 6), false, gl, gr);
			run(c, gl, gr, 1);
		}
		ConvStatus s = c.status();
		std::printf("  after moving %d px: mode %u, block at u=%.3f (expected ~%.3f), target %.4f\n", x,
		            (unsigned)s.mode, s.tap_u, 0.5 + (double)x / kEyeW, s.target);
		CHECK(s.mode == ConvMode::Tap);
		CHECK_NEAR(s.tap_u, 0.5 + (double)x / kEyeW, 0.02);
		CHECK_NEAR(s.target, d, 0.006);
		const int d2 = 102; // the subject comes nearer
		grids(make_pair(d2, x, 6), false, gl, gr);
		run(c, gl, gr, 4);
		s = c.status();
		std::printf("  nearer: target %.4f (expected %.4f)\n", s.target, (double)d2 / kEyeW);
		CHECK_NEAR(s.target, (double)d2 / kEyeW, 0.006);
	}

	std::printf("comfort: at most 0.02 behind -> the background limits the convergence\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 0.02f, false);
		const float v = run(c, gl, gr, 6);
		const ConvStatus s = c.status();
		std::printf("  convergence %.4f, clamped %d\n", v, (int)s.clamped);
		CHECK_NEAR(v, 0.02, 0.003); // c <= d_far + behind = 0 + 0.02
		CHECK(s.clamped);
	}

	std::printf("filter: a small change inside the dead band does not move the delivered value\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		const float v0 = run(c, gl, gr, 3);
		const auto y2 = make_pair(d_px + 2); // +0.0016: below the 0.003 dead band
		std::vector<float> gl2, gr2;
		grids(y2, false, gl2, gr2);
		const float v1 = run(c, gl2, gr2, 10);
		std::printf("  %.4f -> %.4f\n", v0, v1);
		CHECK_NEAR(v1, v0, 0.0005);
	}

	std::printf("a quarter turn has no stereo: upright_grids refuses it\n");
	{
		std::vector<float> a(U_STEREO_AUTO_CELLS), b2(U_STEREO_AUTO_CELLS);
		CHECK(!upright_grids(y.data(), y.data() + kEyeW, 2 * kEyeW, kEyeW, kEyeH, 90, a.data(), b2.data()));
	}

	std::printf("hold freezes the delivered value; reset drops the hold (a new camera)\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		const float v0 = run(c, gl, gr, 4);
		c.hold(true);
		CHECK(c.held());
		const auto y2 = make_pair(20); // the scene changes a lot
		std::vector<float> gl2, gr2;
		grids(y2, false, gl2, gr2);
		const float v1 = run(c, gl2, gr2, 10);
		CHECK_NEAR(v1, v0, 1e-6);
		c.reset();
		CHECK(!c.held());
	}

	std::printf("manual focus: the plane eases to the focus distance's disparity, the rule keeps measuring\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		const float v0 = run(c, gl, gr, 4);
		c.set_manual(true, 0.05f);
		CHECK(c.manual());
		const float v1 = run(c, gl, gr, 3); // 0.3 s
		CHECK_NEAR(v1, 0.05, 1e-3);
		CHECK(c.status().probes >= 7); // still measuring
		c.set_manual(false);
		CHECK(!c.manual());
		const float v2 = run(c, gl, gr, 30); // back to the rule, ramped
		CHECK_NEAR(v2, v0, 0.002);
		// Outside the comfort bounds (and past the cap): clamped, and said so.
		c.set_comfort(0.02f, 0.02f, false);
		c.set_manual(true, 0.28f);
		const float vc = run(c, gl, gr, 5);
		const ConvStatus cs = c.status();
		float lo = -cs.cap, hi = cs.cap;
		if (cs.measured) {
			lo = std::max(lo, cs.near_d - 0.02f);
			hi = std::min(hi, cs.far_d + 0.02f);
		}
		const float want = lo <= hi ? std::min(hi, std::max(lo, 0.28f)) : 0.5f * (lo + hi);
		std::printf("  manual 0.28 -> %.4f (measured %d, near %.4f far %.4f cap %.2f)\n", vc, (int)cs.measured, cs.near_d,
		            cs.far_d, cs.cap);
		CHECK(cs.manual_clamped);
		CHECK_NEAR(vc, want, 2e-3);
		CHECK(vc < 0.28f);
		c.set_manual(true, 0.08f);
		c.reset();
		CHECK(!c.manual());
	}

	std::printf("per stream: a new stream's frames get no convergence until the rule measured THEM\n");
	{
		grids(y, false, gl, gr);
		Convergence c;
		c.set_comfort(1.0f, 1.0f, false);
		c.reset(5);
		run(c, gl, gr, 4);
		float v = 0;
		CHECK(c.value_for_stream(5, 2000000000000ull, &v));
		CHECK_NEAR(v, d, 0.006);
		// The camera switched: frames of stream 6 arrive before the worker resets.
		CHECK(!c.value_for_stream(6, 2000000000000ull, &v)); // no slide from stream 5's value
		c.reset(6);
		CHECK(!c.value_for_stream(6, 2000000000000ull, &v)); // reset, nothing measured yet
		const auto y2 = make_pair(30);
		std::vector<float> gl2, gr2;
		grids(y2, false, gl2, gr2);
		run(c, gl2, gr2, 1);
		CHECK(c.value_for_stream(6, 2000000000000ull, &v));
		CHECK_NEAR(v, 30.0 / kEyeW, 0.006); // the first measurement of the new stream, snapped
		CHECK(!c.value_for_stream(5, 2000000000000ull, &v));
	}

	std::printf("unit mapping round-trips\n");
	CHECK_NEAR(unit_to_conv(conv_to_unit(0.123f)), 0.123, 1e-6);

	std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
	return g_fail ? 1 : 0;
}
