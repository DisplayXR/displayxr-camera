// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera's frame as a video frame, see clip_frame.h.
 */

#include "clip_frame.h"

#include <algorithm>
#include <cmath>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h> // SSE2: part of every x86-64 CPU
#define DXRCAM_SSE2 1
#endif

namespace dxrcam {

namespace {

#ifdef DXRCAM_SSE2
//! The sum of halve_rows() for 16 bytes at a time, the same numbers. MSVC does
//! not vectorise the plain loop, and at 3840x2160 that was too slow for 60
//! frames a second. Returns the bytes done.
uint32_t
halve_row_sse2(const uint8_t *const r[8], uint32_t bytes, uint8_t *d)
{
	const __m128i zero = _mm_setzero_si128(), round = _mm_set1_epi32(128);
	const __m128i k_near = _mm_set1_epi32((29 << 16) | 111);                          // (r3 + r4, r2 + r5)
	const __m128i k_far = _mm_set1_epi32((int)(((uint32_t)(uint16_t)-3 << 16) | (uint16_t)-9)); // (r1 + r6, r0 + r7)
	uint32_t x = 0;
	for (; x + 16 <= bytes; x += 16) {
		__m128i lo[4], hi[4]; // the pairs' sums as 16 bits: 3+4, 2+5, 1+6, 0+7
		for (int p = 0; p < 4; p++) {
			const __m128i a = _mm_loadu_si128((const __m128i *)(r[3 - p] + x));
			const __m128i b = _mm_loadu_si128((const __m128i *)(r[4 + p] + x));
			lo[p] = _mm_add_epi16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
			hi[p] = _mm_add_epi16(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero));
		}
		const auto four = [&](__m128i near_pairs, __m128i far_pairs) {
			const __m128i v = _mm_add_epi32(_mm_madd_epi16(near_pairs, k_near), _mm_madd_epi16(far_pairs, k_far));
			return _mm_srai_epi32(_mm_add_epi32(v, round), 8);
		};
		const __m128i w0 = _mm_packs_epi32(four(_mm_unpacklo_epi16(lo[0], lo[1]), _mm_unpacklo_epi16(lo[2], lo[3])),
		                                   four(_mm_unpackhi_epi16(lo[0], lo[1]), _mm_unpackhi_epi16(lo[2], lo[3])));
		const __m128i w1 = _mm_packs_epi32(four(_mm_unpacklo_epi16(hi[0], hi[1]), _mm_unpacklo_epi16(hi[2], hi[3])),
		                                   four(_mm_unpackhi_epi16(hi[0], hi[1]), _mm_unpackhi_epi16(hi[2], hi[3])));
		_mm_storeu_si128((__m128i *)(d + x), _mm_packus_epi16(w0, w1)); // clamps to 0..255
	}
	return x;
}
#endif

//! @p rows_out rows from twice as many (@p rows_in of them exist).
void
halve_rows(const uint8_t *in, size_t pitch, uint32_t rows_in, uint32_t rows_out, uint32_t bytes, uint8_t *out)
{
	for (uint32_t o = 0; o < rows_out; o++) {
		// The output row lies between rows 2o and 2o + 1: Catmull-Rom at 1/4, 3/4, 5/4 and 7/4 of an output row.
		const uint8_t *r[8];
		for (int k = 0; k < 8; k++) {
			const int64_t i = (int64_t)o * 2 - 3 + k;
			r[k] = in + (size_t)std::min<int64_t>(std::max<int64_t>(i, 0), (int64_t)rows_in - 1) * pitch;
		}
		uint8_t *d = out + (size_t)o * bytes;
		uint32_t x = 0;
#ifdef DXRCAM_SSE2
		x = halve_row_sse2(r, bytes, d);
#endif
		for (; x < bytes; x++) {
			const int v = 111 * (r[3][x] + r[4][x]) + 29 * (r[2][x] + r[5][x]) - 9 * (r[1][x] + r[6][x]) -
			              3 * (r[0][x] + r[7][x]);
			d[x] = (uint8_t)std::min(255, std::max(0, (v + 128) >> 8));
		}
	}
}

} // namespace

bool
clip_eye_size(const CpuStereoFrame &f, uint32_t *w, uint32_t *h)
{
	const bool half = std::fabs(f.pixel_aspect - 2.0f) < 1e-3f;
	if ((!half && std::fabs(f.pixel_aspect - 1.0f) > 1e-3f) || f.width < 4 || f.width % 4 != 0 || f.data.size() == 0) {
		return false;
	}
	*w = f.width / 2;
	*h = (half ? f.height / 2 : f.height) & ~1u;
	return *h >= 2;
}

bool
clip_planes(const CpuStereoFrame &f, std::vector<uint8_t> *buf, Nv12Planes *out)
{
	uint32_t ew, h;
	if (!clip_eye_size(f, &ew, &h)) {
		return false;
	}
	const uint8_t *y = f.data.data(), *uv = f.data.data() + f.uv_offset;
	if (f.pixel_aspect < 1.5f) {
		*out = {y, uv, f.y_pitch, f.uv_pitch};
		return true;
	}
	const uint32_t w = f.width;
	buf->resize((size_t)w * h * 3 / 2);
	halve_rows(y, f.y_pitch, f.height, h, w, buf->data());
	halve_rows(uv, f.uv_pitch, (f.height + 1) / 2, h / 2, w, buf->data() + (size_t)w * h);
	*out = {buf->data(), buf->data() + (size_t)w * h, w, w};
	return true;
}

} // namespace dxrcam
