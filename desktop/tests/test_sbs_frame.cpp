// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Side-by-side layouts and colours (sbs_frame.h).
#include "../../tests/check.h"
#include "sbs_frame.h"

#include <cstdlib>
#include <vector>

using namespace dxrcam;

int
main()
{
	CHECK(resolve_layout(EyeLayout::Auto, 3840, 2160) == EyeLayout::Half);
	CHECK(resolve_layout(EyeLayout::Auto, 1280, 800) == EyeLayout::Half);
	CHECK(resolve_layout(EyeLayout::Auto, 3840, 1080) == EyeLayout::Full);
	CHECK(resolve_layout(EyeLayout::Auto, 2560, 960) == EyeLayout::Full); // two 4:3 eyes
	CHECK(resolve_layout(EyeLayout::Full, 3840, 2160) == EyeLayout::Full);
	CHECK(resolve_layout(EyeLayout::Half, 3840, 1080) == EyeLayout::Half);

	// 8 x 4, padded rows; the left half is 50, the right 200, chroma neutral.
	const size_t pitch = 16;
	std::vector<uint8_t> y(pitch * 4, 7), uv(pitch * 2, 128);
	for (int r = 0; r < 4; r++) {
		for (int x = 0; x < 8; x++) {
			y[(size_t)r * pitch + (size_t)x] = x < 4 ? 50 : 200;
		}
	}
	Nv12View v;
	v.y = y.data();
	v.uv = uv.data();
	v.y_pitch = v.uv_pitch = pitch;
	v.w = 8;
	v.h = 4;
	CpuStereoFrame f;
	CHECK(fill_sbs_frame(v, EyeLayout::Auto, false, &f));
	CHECK(f.width == 8 && f.height == 4 && f.pixel_aspect == 2.0f);
	CHECK(f.data.data()[0] == 50 && f.data.data()[4] == 200);
	CHECK(fill_sbs_frame(v, EyeLayout::Full, true, &f)); // exchanged
	CHECK(f.pixel_aspect == 1.0f && f.data.data()[0] == 200 && f.data.data()[4] == 50);

	// Limited range: 16 is black, 235 white.
	for (uint8_t &b : y) {
		b = 16;
	}
	y[1] = 235;
	v.full_range = false;
	CHECK(fill_sbs_frame(v, EyeLayout::Full, false, &f));
	CHECK(f.data.data()[0] <= 1 && f.data.data()[1] >= 254);

	v.w = 2;
	CHECK(!fill_sbs_frame(v, EyeLayout::Full, false, &f));
	return CHECK_DONE();
}
