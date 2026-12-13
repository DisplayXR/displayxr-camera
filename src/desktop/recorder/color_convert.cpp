// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See color_convert.h. This runs on every frame, on the thread that
 *         feeds the encoder. clang vectorises the plain loops; MSVC does not,
 *         so x86-64 has the same sums written with SSE2, which every such
 *         processor has. Both give the same bytes.
 */

#include "color_convert.h"

#include <cmath>
#include <cstring>
#include <vector>

#if defined(_M_X64) || defined(__x86_64__)
#define DXRCAM_SSE2 1
#include <emmintrin.h>
#endif

namespace dxrcam {
namespace desktop {

namespace {

struct Matrix
{
	// Both chroma differences to the new luma and chroma, 16.16; luma to luma.
	int32_t yy, yu, yv, uu, uv, vu, vv;
	int32_t y0; //!< the old black
};

Matrix
matrix_of(ColorSpace from)
{
	const bool full = from == ColorSpace::Bt601Full || from == ColorSpace::Bt709Full;
	const bool bt601 = from == ColorSpace::Bt601Full || from == ColorSpace::Bt601Limited;
	const double kr = bt601 ? 0.299 : 0.2126, kb = bt601 ? 0.114 : 0.0722, kg = 1 - kr - kb;
	const double lr = 0.2126, lb = 0.0722, lg = 1 - lr - lb;
	// The old signal to unit luma and chroma, the new one back.
	const double ys = full ? 1 / 255.0 : 1 / 219.0, cs = full ? 1 / 255.0 : 1 / 224.0;
	// R = Y + r_v V; B = Y + b_u U; G = Y - g_u U - g_v V
	const double r_v = 2 * (1 - kr), b_u = 2 * (1 - kb);
	const double g_u = kb * b_u / kg, g_v = kr * r_v / kg;
	const double y_u = -lg * g_u + lb * b_u, y_v = lr * r_v - lg * g_v;
	const double u_u = (b_u - y_u) / (2 * (1 - lb)), u_v = -y_v / (2 * (1 - lb));
	const double v_u = -y_u / (2 * (1 - lr)), v_v = (r_v - y_v) / (2 * (1 - lr));
	const auto q = [](double v) { return (int32_t)std::lround(v * 65536); };
	Matrix m;
	m.yy = q(219 * ys);
	m.yu = q(219 * cs * y_u);
	m.yv = q(219 * cs * y_v);
	m.uu = q(224 * cs * u_u);
	m.uv = q(224 * cs * u_v);
	m.vu = q(224 * cs * v_u);
	m.vv = q(224 * cs * v_v);
	m.y0 = full ? 0 : 16;
	return m;
}

inline uint8_t
clamp8(int32_t v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

void
copy(const uint8_t *y, size_t y_pitch, const uint8_t *uv, size_t uv_pitch, uint8_t *out_y, size_t out_y_pitch,
     uint8_t *out_uv, size_t out_uv_pitch, uint32_t width, uint32_t height)
{
	for (uint32_t i = 0; i < height; i++) {
		std::memcpy(out_y + i * out_y_pitch, y + i * y_pitch, width);
	}
	for (uint32_t i = 0; i < height / 2; i++) {
		std::memcpy(out_uv + i * out_uv_pitch, uv + i * uv_pitch, width);
	}
}

#ifdef DXRCAM_SSE2

//! A factor of up to 18 bits for madd: x * c = 4x * (c >> 2) + x * (c & 3).
inline __m128i
factor(int32_t c)
{
	const int32_t high = c >> 2, low = c - high * 4;
	return _mm_set1_epi32((int32_t)((uint32_t)high << 16 | (uint32_t)low));
}

inline __m128i
times(__m128i x /* 16 bits in each 32, no sign */, __m128i f)
{
	return _mm_madd_epi16(_mm_or_si128(x, _mm_slli_epi32(x, 18)), f);
}

//! One row of chroma: the new one, and what it adds to the luma below. Pairs done.
uint32_t
chroma_sse2(const Matrix &m, const uint8_t *c, uint8_t *out, int32_t *add, uint32_t pairs, int32_t luma0, int32_t chroma0)
{
	const __m128i zero = _mm_setzero_si128(), mid = _mm_set1_epi16(128), low = _mm_set1_epi32(0xFFFF);
	const __m128i yu = factor(m.yu), yv = factor(m.yv), uu = factor(m.uu), uv = factor(m.uv), vu = factor(m.vu),
	              vv = factor(m.vv), l0 = _mm_set1_epi32(luma0), c0 = _mm_set1_epi32(chroma0);
	uint32_t i = 0;
	for (; i + 8 <= pairs; i += 8) {
		const __m128i in = _mm_loadu_si128((const __m128i *)(c + 2 * i));
		__m128i done[2];
		for (int k = 0; k < 2; k++) {
			const __m128i w = _mm_sub_epi16(k == 0 ? _mm_unpacklo_epi8(in, zero) : _mm_unpackhi_epi8(in, zero), mid);
			const __m128i u = _mm_and_si128(w, low), v = _mm_srli_epi32(w, 16);
			const __m128i s = _mm_add_epi32(l0, _mm_add_epi32(times(u, yu), times(v, yv)));
			const __m128i nu = _mm_srai_epi32(_mm_add_epi32(c0, _mm_add_epi32(times(u, uu), times(v, uv))), 16);
			const __m128i nv = _mm_srai_epi32(_mm_add_epi32(c0, _mm_add_epi32(times(u, vu), times(v, vv))), 16);
			_mm_storeu_si128((__m128i *)(add + 2 * i + 8 * k), _mm_unpacklo_epi32(s, s));
			_mm_storeu_si128((__m128i *)(add + 2 * i + 8 * k + 4), _mm_unpackhi_epi32(s, s));
			done[k] = _mm_unpacklo_epi16(_mm_packs_epi32(nu, nu), _mm_packs_epi32(nv, nv));
		}
		_mm_storeu_si128((__m128i *)(out + 2 * i), _mm_packus_epi16(done[0], done[1]));
	}
	return i;
}

//! One row of luma. Pixels done.
uint32_t
luma_sse2(int32_t yy, const uint8_t *in, const int32_t *add, uint8_t *out, uint32_t width)
{
	const __m128i zero = _mm_setzero_si128(), part = _mm_set1_epi16((int16_t)(yy & 0xFFFF));
	const __m128i whole = _mm_set1_epi16((int16_t)(yy >> 16)); // 0 or 1
	uint32_t i = 0;
	for (; i + 16 <= width; i += 16) {
		const __m128i p = _mm_loadu_si128((const __m128i *)(in + i));
		__m128i o[2];
		for (int k = 0; k < 2; k++) {
			const __m128i w = k == 0 ? _mm_unpacklo_epi8(p, zero) : _mm_unpackhi_epi8(p, zero);
			const __m128i lo = _mm_mullo_epi16(w, part);
			const __m128i hi = _mm_add_epi16(_mm_mulhi_epu16(w, part), _mm_mullo_epi16(w, whole));
			const __m128i *const a = (const __m128i *)(add + i + 8 * k);
			const __m128i s0 = _mm_add_epi32(_mm_unpacklo_epi16(lo, hi), _mm_loadu_si128(a));
			const __m128i s1 = _mm_add_epi32(_mm_unpackhi_epi16(lo, hi), _mm_loadu_si128(a + 1));
			o[k] = _mm_packs_epi32(_mm_srai_epi32(s0, 16), _mm_srai_epi32(s1, 16));
		}
		_mm_storeu_si128((__m128i *)(out + i), _mm_packus_epi16(o[0], o[1]));
	}
	return i;
}

#endif // DXRCAM_SSE2

void
convert(bool fast, ColorSpace from, const uint8_t *y, size_t y_pitch, const uint8_t *uv, size_t uv_pitch,
        uint8_t *out_y, size_t out_y_pitch, uint8_t *out_uv, size_t out_uv_pitch, uint32_t width, uint32_t height)
{
	if (from == ColorSpace::Bt709Limited) {
		copy(y, y_pitch, uv, uv_pitch, out_y, out_y_pitch, out_uv, out_uv_pitch, width, height);
		return;
	}
	const Matrix m = matrix_of(from);
	const int32_t half = 32768, luma0 = 16 * 65536 + half - m.y0 * m.yy, chroma0 = 128 * 65536 + half;
	const uint32_t pairs = width / 2;
	std::vector<int32_t> add(width); // what the colour adds to each pixel of two rows
	for (uint32_t r = 0; r < height / 2; r++) {
		const uint8_t *const c = uv + r * uv_pitch;
		uint8_t *const oc = out_uv + r * out_uv_pitch;
		int32_t *const a = add.data();
		uint32_t start = 0;
#ifdef DXRCAM_SSE2
		if (fast) {
			start = chroma_sse2(m, c, oc, a, pairs, luma0, chroma0);
		}
#else
		(void)fast;
#endif
		for (uint32_t i = start; i < pairs; i++) {
			const int32_t u = c[2 * i] - 128, v = c[2 * i + 1] - 128;
			const int32_t s = m.yu * u + m.yv * v + luma0;
			a[2 * i] = s;
			a[2 * i + 1] = s;
			oc[2 * i] = clamp8((m.uu * u + m.uv * v + chroma0) >> 16);
			oc[2 * i + 1] = clamp8((m.vu * u + m.vv * v + chroma0) >> 16);
		}
		for (uint32_t k = 0; k < 2; k++) {
			const uint8_t *const in = y + (2 * r + k) * y_pitch;
			uint8_t *const o = out_y + (2 * r + k) * out_y_pitch;
			const int32_t yy = m.yy;
			start = 0;
#ifdef DXRCAM_SSE2
			if (fast) {
				start = luma_sse2(yy, in, a, o, width);
			}
#endif
			for (uint32_t i = start; i < width; i++) {
				o[i] = clamp8((yy * in[i] + a[i]) >> 16);
			}
		}
	}
}

} // namespace

void
to_bt709_limited(ColorSpace from,
                 const uint8_t *y, size_t y_pitch,
                 const uint8_t *uv, size_t uv_pitch,
                 uint8_t *out_y, size_t out_y_pitch,
                 uint8_t *out_uv, size_t out_uv_pitch,
                 uint32_t width, uint32_t height)
{
	convert(true, from, y, y_pitch, uv, uv_pitch, out_y, out_y_pitch, out_uv, out_uv_pitch, width, height);
}

void
to_bt709_limited_plain(ColorSpace from,
                       const uint8_t *y, size_t y_pitch,
                       const uint8_t *uv, size_t uv_pitch,
                       uint8_t *out_y, size_t out_y_pitch,
                       uint8_t *out_uv, size_t out_uv_pitch,
                       uint32_t width, uint32_t height)
{
	convert(false, from, y, y_pitch, uv, uv_pitch, out_y, out_y_pitch, out_uv, out_uv_pitch, width, height);
}

} // namespace desktop
} // namespace dxrcam
