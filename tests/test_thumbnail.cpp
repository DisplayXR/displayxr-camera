// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The last-capture thumbnail: the stored left eye (the right lens, turned, for
// a turned pair), colour conversion, the rectification applied, box downscale.
#include "capture_geometry.h"
#include "check.h"
#include "thumbnail.h"

#include <vector>

using namespace dxrcam;

int
main()
{
	const uint32_t W = 64, H = 48;
	std::vector<uint8_t> y((size_t)2 * W * H), uv((size_t)W * H); // CbCr rows: 2W bytes (both eyes)
	// Left lens: luma ramps left -> right (0..252), grey chroma. Right lens: flat 200, reddish.
	for (uint32_t j = 0; j < H; j++) {
		for (uint32_t i = 0; i < W; i++) {
			y[j * 2 * W + i] = (uint8_t)(i * 4);
			y[j * 2 * W + W + i] = 200;
		}
	}
	for (uint32_t j = 0; j < H / 2; j++) {
		for (uint32_t i = 0; i < W / 2; i++) {
			uv[j * 2 * W + 2 * i] = 128;
			uv[j * 2 * W + 2 * i + 1] = 128;
			uv[j * 2 * W + W + 2 * i] = 128;     // right eye Cb
			uv[j * 2 * W + W + 2 * i + 1] = 178; // right eye Cr (+50)
		}
	}
	Nv12Image img{y.data(), uv.data(), 2 * W, 2 * W, W, H};
	std::vector<uint8_t> t;
	uint32_t th = 0;

	std::printf("left eye, upright, no rectification\n");
	CHECK(make_thumbnail(img, nullptr, false, 16, &t, &th));
	CHECK(th == 12 && t.size() == 16u * 12 * 4);
	CHECK(t[0] < 16 && t[15 * 4] > 230);           // dark left, bright right
	CHECK(t[0] == t[1] && t[1] == t[2] && t[3] == 255); // grey

	std::printf("turned pair: the stored left eye is the right lens\n");
	CHECK(make_thumbnail(img, nullptr, true, 16, &t, &th));
	CHECK(t[0] > t[2] + 40); // red > blue: Cr +50
	CHECK(t[1] < 200);

	std::printf("an identity rectification gives the same picture\n");
	std::vector<uint8_t> a, b;
	RectifiedCalibration rc;
	rc.valid = true;
	rc.eye_w = W;
	rc.eye_h = H;
	rc.fx = rc.fy = 50;
	rc.cx_left = rc.cx_right = 31.5;
	rc.cy = 23.5;
	const Rectification id = identity_rectification(rc, W, H);
	CHECK(make_thumbnail(img, nullptr, false, 16, &a, &th));
	CHECK(make_thumbnail(img, &id, false, 16, &b, &th));
	CHECK(a == b);

	std::printf("a rectification that shifts the left eye 8 px right samples further right\n");
	Rectification sh = id;
	sh.raw[0].cx += 8; // raw = rect + 8
	CHECK(make_thumbnail(img, &sh, false, 16, &b, &th));
	CHECK(b[4 * 4] > a[4 * 4] + 20);

	CHECK(!make_thumbnail(Nv12Image(), nullptr, false, 16, &t, &th));

	std::printf("box downscale\n");
	std::vector<uint8_t> rgba((size_t)4 * 2 * 4, 0);
	for (int i = 0; i < 4; i++) {
		rgba[i * 4] = (uint8_t)(i * 60); // row 0: 0 60 120 180
		rgba[16 + i * 4] = (uint8_t)(i * 60 + 20);
	}
	std::vector<uint8_t> o;
	uint32_t oh = 0;
	downscale_rgba(rgba.data(), 4, 2, 16, 2, &o, &oh);
	CHECK(oh == 1 && o.size() == 8);
	CHECK(o[0] == 40 && o[4] == 160); // (0+60+20+80)/4, (120+180+140+200)/4
	return CHECK_DONE();
}
