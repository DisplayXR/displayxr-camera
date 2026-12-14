// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Side-by-side layouts and colours (sbs_frame.h).
#include "../../tests/check.h"
#include "sbs_frame.h"

#include <algorithm>
#include <cmath>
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

	// Every byte is the sum it was, for every colour space, with the eyes exchanged
	// and without, over widths that are no multiple of a register's.
	{
		uint32_t seed = 1;
		int wrong = 0, low = 0, high = 0;
		for (const uint32_t w : {8u, 76u, 136u}) {
			for (int kind = 0; kind < 8; kind++) {
				const uint32_t h = 6, pitch = w + 9;
				std::vector<uint8_t> ny(pitch * h), nuv(pitch * h / 2);
				for (std::vector<uint8_t> *n : {&ny, &nuv}) {
					for (uint8_t &b : *n) {
						seed = seed * 1664525u + 1013904223u;
						b = (seed >> 29) == 0 ? 0 : (seed >> 29) == 1 ? 255 : (uint8_t)(seed >> 16);
					}
				}
				Nv12View s;
				s.y = ny.data();
				s.uv = nuv.data();
				s.y_pitch = s.uv_pitch = pitch;
				s.w = w;
				s.h = h;
				s.full_range = (kind & 1) != 0;
				s.bt709 = (kind & 2) != 0;
				const bool swap = (kind & 4) != 0;
				CHECK(fill_sbs_frame(s, EyeLayout::Half, swap, &f));
				const float ky = s.full_range ? 1.0f : 255.0f / 219.0f, kc = s.full_range ? 1.0f : 255.0f / 224.0f;
				const auto fx = [](float x) { return (int)std::lround(x * 65536.0f); };
				const int off = s.full_range ? 0 : 16;
				const auto is = [&](int got, int want) {
					low += want < 0;
					high += want > 255;
					wrong += got != std::min(255, std::max(0, want));
				};
				for (uint32_t r = 0; r < h; r++) {
					for (uint32_t x = 0; x < w; x++) {
						const uint32_t at = swap ? (x + w / 2) % w : x;
						const uint8_t *const c = &nuv[r / 2 * pitch + at / 2 * 2];
						const int cb = c[0] - 128, cr = c[1] - 128;
						const int add = s.bt709 ? fx(0.101579f * kc) * cb + fx(0.196076f * kc) * cr : 0;
						is(f.data.data()[r * w + x], ((ny[r * pitch + at] - off) * fx(ky) + add + 32768) >> 16);
						const int own = x % 2 == 0 ? cb : cr, other = x % 2 == 0 ? cr : cb;
						const int sum = s.bt709 ? fx((x % 2 == 0 ? 0.989854f : 0.983398f) * kc) * own +
						                              fx((x % 2 == 0 ? -0.110653f : -0.072453f) * kc) * other
						                        : fx(kc) * own;
						is(f.data.data()[f.uv_offset + r / 2 * w + x], 128 + ((sum + 32768) >> 16));
					}
				}
			}
		}
		CHECK(wrong == 0 && low > 0 && high > 0);
	}

	v.w = 2;
	CHECK(!fill_sbs_frame(v, EyeLayout::Full, false, &f));
	return CHECK_DONE();
}
