// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// A half side-by-side frame as a video frame (clip_frame.h): size, aspect,
// colour, no bleeding between the eyes, and a filter rather than dropped rows.
#include "../../tests/check.h"
#include "camera_fake.h"
#include "clip_frame.h"

#include <algorithm>
#include <functional>

using namespace dxrcam;

namespace {

CpuStereoFrame
frame(uint32_t w, uint32_t h, float aspect, size_t extra_pitch = 0)
{
	CpuStereoFrame f;
	f.width = w;
	f.height = h;
	f.y_pitch = f.uv_pitch = w + (uint32_t)extra_pitch;
	f.uv_offset = (size_t)f.y_pitch * h;
	f.data.resize_uninit(f.uv_offset + (size_t)f.uv_pitch * ((h + 1) / 2));
	std::fill(f.data.data(), f.data.data() + f.data.size(), (uint8_t)128);
	f.pixel_aspect = aspect;
	return f;
}

void
fill_y(CpuStereoFrame *f, const std::function<uint8_t(uint32_t, uint32_t)> &v)
{
	for (uint32_t y = 0; y < f->height; y++) {
		for (uint32_t x = 0; x < f->width; x++) {
			f->data.data()[(size_t)y * f->y_pitch + x] = v(x, y);
		}
	}
}

} // namespace

int
main()
{
	uint32_t ew = 0, eh = 0;
	std::vector<uint8_t> buf;
	Nv12Planes p;

	// The size the owner chose for the first camera, and the ones around it.
	{
		CHECK(clip_eye_size(frame(3840, 2160, 2), &ew, &eh) && ew == 1920 && eh == 1080);
		CHECK(clip_eye_size(frame(1920, 1080, 2), &ew, &eh) && ew == 960 && eh == 540);
		CHECK(clip_eye_size(frame(640, 362, 2), &ew, &eh) && eh == 180); // 181: 4:2:0 needs an even height
		CHECK(clip_eye_size(frame(3840, 1080, 1), &ew, &eh) && ew == 1920 && eh == 1080);
		CHECK(!clip_eye_size(frame(642, 360, 2), &ew, &eh));
		CHECK(!clip_eye_size(frame(640, 360, 1.5f), &ew, &eh));
	}
	// Square pixels: the frame's own planes.
	{
		const CpuStereoFrame f = frame(64, 32, 1, 16);
		CHECK(clip_planes(f, &buf, &p) && p.y == f.data.data() && p.y_pitch == 80 && p.uv == f.data.data() + f.uv_offset);
	}
	// Aspect: a circle of the scene, drawn in picture units, is round in the result.
	{
		CpuStereoFrame f = frame(1280, 720, 2);
		std::vector<uint8_t> nv12;
		draw_fake_scene(1280, 720, true, &nv12);
		CHECK(nv12.size() == f.data.size());
		// Only the shape matters: white inside the disc, black outside.
		fill_y(&f, [](uint32_t x, uint32_t y) {
			const float u = (float)(x % 640 + 0.5f) / 640 * 16 / 9 - 8.0f / 9, v = ((float)y + 0.5f) / 720 - 0.5f;
			return (uint8_t)(u * u + v * v <= 0.09f ? 255 : 0);
		});
		CHECK(clip_planes(f, &buf, &p));
		uint32_t wide = 0, tall = 0;
		for (uint32_t x = 0; x < 640; x++) {
			wide += p.y[(size_t)180 * p.y_pitch + x] > 127;
		}
		for (uint32_t y = 0; y < 360; y++) {
			tall += p.y[(size_t)y * p.y_pitch + 320] > 127;
		}
		std::printf("disc: %u x %u\n", wide, tall);
		CHECK(wide == 216 && tall == 216); // 2 * 0.3 * 360
	}
	// Every value is the filter's own sum, whatever the CPU path: noise with
	// full swings (both clamps), a width that is no multiple of 16, odd pitch.
	{
		CpuStereoFrame f = frame(76, 46, 2, 5);
		uint32_t seed = 1;
		for (size_t i = 0; i < f.data.size(); i++) {
			seed = seed * 1664525u + 1013904223u;
			f.data.data()[i] = (seed >> 30) == 0 ? 0 : (seed >> 30) == 1 ? 255 : (uint8_t)(seed >> 16);
		}
		CHECK(clip_planes(f, &buf, &p));
		static const int k[8] = {-3, -9, 29, 111, 111, 29, -9, -3};
		int wrong = 0, low = 0, high = 0;
		for (int plane = 0; plane < 2; plane++) {
			const uint8_t *in = plane == 0 ? f.data.data() : f.data.data() + f.uv_offset;
			const uint8_t *got = plane == 0 ? p.y : p.uv;
			const int rows_in = plane == 0 ? 46 : 23, rows_out = plane == 0 ? 22 : 11;
			for (int o = 0; o < rows_out; o++) {
				for (int x = 0; x < 76; x++) {
					int v = 128;
					for (int t = 0; t < 8; t++) {
						const int row = std::min(std::max(o * 2 - 3 + t, 0), rows_in - 1);
						v += k[t] * in[(size_t)row * f.y_pitch + x];
					}
					low += v < 0;
					high += (v >> 8) > 255;
					wrong += got[(size_t)o * p.y_pitch + x] != std::min(255, std::max(0, v >> 8));
				}
			}
		}
		CHECK(wrong == 0 && low > 0 && high > 0);
	}
	// Colour: flat areas keep their values, in every row and up to the seam; the
	// eyes do not mix.
	{
		CpuStereoFrame f = frame(64, 48, 2, 8);
		fill_y(&f, [](uint32_t x, uint32_t) { return (uint8_t)(x < 32 ? 76 : 235); });
		for (uint32_t y = 0; y < 24; y++) {
			for (uint32_t x = 0; x < 64; x += 2) {
				uint8_t *c = f.data.data() + f.uv_offset + (size_t)y * f.uv_pitch + x;
				c[0] = x < 32 ? 85 : 16;
				c[1] = x < 32 ? 255 : 146;
			}
		}
		CHECK(clip_planes(f, &buf, &p) && buf.size() == (size_t)64 * 24 * 3 / 2);
		bool same = true;
		for (uint32_t y = 0; y < 24; y++) {
			for (uint32_t x = 0; x < 64; x++) {
				same &= p.y[(size_t)y * p.y_pitch + x] == (x < 32 ? 76 : 235);
				if (y < 12 && x % 2 == 0) {
					const uint8_t *c = p.uv + (size_t)y * p.uv_pitch + x;
					same &= c[0] == (x < 32 ? 85 : 16) && c[1] == (x < 32 ? 255 : 146);
				}
			}
		}
		CHECK(same);
	}
	// Position: a ramp stays where it is, for luma and for chroma.
	{
		CpuStereoFrame f = frame(16, 240, 2);
		fill_y(&f, [](uint32_t, uint32_t y) { return (uint8_t)y; });
		for (uint32_t y = 0; y < 120; y++) {
			std::fill_n(f.data.data() + f.uv_offset + (size_t)y * 16, 16, (uint8_t)(y * 2));
		}
		CHECK(clip_planes(f, &buf, &p));
		for (uint32_t y = 4; y < 116; y++) {
			CHECK_NEAR(p.y[(size_t)y * 16], 2 * y + 0.5, 0.51);
		}
		for (uint32_t y = 4; y < 56; y++) {
			CHECK_NEAR(p.uv[(size_t)y * 16], 4 * y + 1, 0.51);
		}
	}
	// Filtered: rows that alternate are too fine for the result and become grey;
	// dropping every other row would give all black or all white.
	{
		CpuStereoFrame f = frame(16, 64, 2);
		fill_y(&f, [](uint32_t, uint32_t y) { return (uint8_t)(y % 2 ? 255 : 0); });
		CHECK(clip_planes(f, &buf, &p));
		for (uint32_t y = 2; y < 30; y++) {
			CHECK_NEAR(p.y[(size_t)y * 16], 127.5, 1);
		}
		// An edge between two of them stays an edge.
		fill_y(&f, [](uint32_t, uint32_t y) { return (uint8_t)(y < 32 ? 40 : 200); });
		CHECK(clip_planes(f, &buf, &p));
		CHECK(p.y[(size_t)14 * 16] < 55 && p.y[(size_t)17 * 16] > 185);
	}
	return CHECK_DONE();
}
