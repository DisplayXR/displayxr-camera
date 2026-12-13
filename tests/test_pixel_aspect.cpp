// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Square pixels for a half side-by-side camera (pixel_aspect.h).
#include "check.h"
#include "pixel_aspect.h"

#include <algorithm>
#include <cmath>

using namespace dxrcam;

static std::shared_ptr<CpuStereoFrame>
frame(uint32_t w, uint32_t h, uint32_t pad)
{
	auto f = std::make_shared<CpuStereoFrame>();
	f->width = w;
	f->height = h;
	f->y_pitch = f->uv_pitch = w + pad;
	f->uv_offset = (size_t)f->y_pitch * h;
	f->data.resize_uninit(f->uv_offset + (size_t)f->uv_pitch * (h / 2));
	f->pixel_aspect = 2.0f;
	f->external = true;
	f->stream_generation = 7;
	f->time.frame_index = 99;
	return f;
}

int
main()
{
	std::printf("a ramp stays the same ramp, twice as wide, in each eye\n");
	const uint32_t W = 128, H = 8, E = W / 2;
	auto f = frame(W, H, 16);
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			f->data.data()[y * f->y_pitch + x] = (uint8_t)(x < E ? 2 * x : 255 - 2 * (x - E));
		}
	}
	for (uint32_t y = 0; y < H / 2; y++) {
		for (uint32_t x = 0; x < W; x++) {
			// Cb: 40 left / 200 right; Cr: 90 / 160.
			f->data.data()[f->uv_offset + y * f->uv_pitch + x] =
			    (uint8_t)(x < E ? (x % 2 ? 90 : 40) : (x % 2 ? 160 : 200));
		}
	}
	auto o = square_pixels(*f);
	CHECK(o != nullptr);
	if (!o) {
		return CHECK_DONE();
	}
	CHECK(o->width == 2 * W && o->height == H && o->pixel_aspect == 1.0f);
	CHECK(o->external && o->stream_generation == 7 && o->time.frame_index == 99);
	for (uint32_t y = 0; y < H; y++) {
		const uint8_t *r = o->data.data() + y * o->y_pitch;
		for (uint32_t x = 6; x + 6 < W; x++) {
			const double src = ((double)x + 0.5) / 2.0 - 0.5; // where the sample sits in the stored eye
			CHECK_NEAR(r[x], 2 * src, 1.0);
			CHECK_NEAR(r[W + x], 255 - 2 * src, 1.0);
		}
	}
	std::printf("the eyes never bleed into each other (the seam: 126 | 255)\n");
	CHECK(o->data.data()[W - 1] <= 130);
	CHECK(o->data.data()[W] >= 250);
	for (uint32_t x = 0; x < W; x++) {
		const uint8_t *uv = o->data.data() + o->uv_offset + o->uv_pitch;
		CHECK(uv[x] == (x % 2 ? 90 : 40));
		CHECK(uv[W + x] == (x % 2 ? 160 : 200));
	}
	std::printf("the camera's own size\n");
	auto big = frame(3840, 2160, 0);
	std::fill(big->data.data(), big->data.data() + big->data.size(), (uint8_t)77);
	auto bo = square_pixels(*big);
	CHECK(bo && bo->width / 2 == 3840 && bo->height == 2160);
	CHECK(bo && bo->data.data()[0] == 77 && bo->data.data()[bo->data.size() - 1] == 77);
	std::printf("square frames are refused\n");
	f->pixel_aspect = 1.0f;
	CHECK(square_pixels(*f) == nullptr);
	return CHECK_DONE();
}
