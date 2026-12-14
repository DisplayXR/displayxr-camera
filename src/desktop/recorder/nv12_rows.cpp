// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See nv12_rows.h. clang vectorises the plain loops; MSVC does not.
 */

#include "nv12_rows.h"

#include <algorithm>
#include <atomic>

#if defined(_M_X64) || defined(__x86_64__)
#define DXRCAM_X64 1
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#endif

namespace dxrcam {

namespace {

#ifdef DXRCAM_X64

namespace sse2 { // part of every x86-64 processor
typedef __m128i VI;
constexpr uint32_t kBytes = 16;
#define V(name) DXRCAM_V_##name
#define DXRCAM_END()
#define DXRCAM_V_setzero _mm_setzero_si128
#define DXRCAM_V_loadu _mm_loadu_si128
#define DXRCAM_V_storeu _mm_storeu_si128
#define DXRCAM_V_and _mm_and_si128
#define DXRCAM_V_andnot _mm_andnot_si128
#define DXRCAM_V_or _mm_or_si128
#define DXRCAM_V_add_epi16 _mm_add_epi16
#define DXRCAM_V_add_epi32 _mm_add_epi32
#define DXRCAM_V_adds_epu16 _mm_adds_epu16
#define DXRCAM_V_cmpeq_epi16 _mm_cmpeq_epi16
#define DXRCAM_V_madd_epi16 _mm_madd_epi16
#define DXRCAM_V_max_epi16 _mm_max_epi16
#define DXRCAM_V_mulhi_epu16 _mm_mulhi_epu16
#define DXRCAM_V_mullo_epi16 _mm_mullo_epi16
#define DXRCAM_V_packus_epi16 _mm_packus_epi16
#define DXRCAM_V_set1_epi16 _mm_set1_epi16
#define DXRCAM_V_set1_epi32 _mm_set1_epi32
#define DXRCAM_V_slli_epi32 _mm_slli_epi32
#define DXRCAM_V_srai_epi32 _mm_srai_epi32
#define DXRCAM_V_srli_epi16 _mm_srli_epi16
#define DXRCAM_V_srli_epi32 _mm_srli_epi32
#define DXRCAM_V_sub_epi16 _mm_sub_epi16
#define DXRCAM_V_subs_epu16 _mm_subs_epu16
#define DXRCAM_V_unpackhi_epi8 _mm_unpackhi_epi8
#define DXRCAM_V_unpacklo_epi8 _mm_unpacklo_epi8
#include "nv12_kernels.inl"
#undef V
#undef DXRCAM_END
#undef DXRCAM_V_setzero
#undef DXRCAM_V_loadu
#undef DXRCAM_V_storeu
#undef DXRCAM_V_and
#undef DXRCAM_V_andnot
#undef DXRCAM_V_or
#undef DXRCAM_V_add_epi16
#undef DXRCAM_V_add_epi32
#undef DXRCAM_V_adds_epu16
#undef DXRCAM_V_cmpeq_epi16
#undef DXRCAM_V_madd_epi16
#undef DXRCAM_V_max_epi16
#undef DXRCAM_V_mulhi_epu16
#undef DXRCAM_V_mullo_epi16
#undef DXRCAM_V_packus_epi16
#undef DXRCAM_V_set1_epi16
#undef DXRCAM_V_set1_epi32
#undef DXRCAM_V_slli_epi32
#undef DXRCAM_V_srai_epi32
#undef DXRCAM_V_srli_epi16
#undef DXRCAM_V_srli_epi32
#undef DXRCAM_V_sub_epi16
#undef DXRCAM_V_subs_epu16
#undef DXRCAM_V_unpackhi_epi8
#undef DXRCAM_V_unpacklo_epi8
} // namespace sse2

#ifdef __clang__
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)
#endif
namespace avx2 {
typedef __m256i VI;
constexpr uint32_t kBytes = 32;
#define V(name) DXRCAM_V_##name
#define DXRCAM_END() _mm256_zeroupper() // what follows is SSE
#define DXRCAM_V_setzero _mm256_setzero_si256
#define DXRCAM_V_loadu _mm256_loadu_si256
#define DXRCAM_V_storeu _mm256_storeu_si256
#define DXRCAM_V_and _mm256_and_si256
#define DXRCAM_V_andnot _mm256_andnot_si256
#define DXRCAM_V_or _mm256_or_si256
#define DXRCAM_V_add_epi16 _mm256_add_epi16
#define DXRCAM_V_add_epi32 _mm256_add_epi32
#define DXRCAM_V_adds_epu16 _mm256_adds_epu16
#define DXRCAM_V_cmpeq_epi16 _mm256_cmpeq_epi16
#define DXRCAM_V_madd_epi16 _mm256_madd_epi16
#define DXRCAM_V_max_epi16 _mm256_max_epi16
#define DXRCAM_V_mulhi_epu16 _mm256_mulhi_epu16
#define DXRCAM_V_mullo_epi16 _mm256_mullo_epi16
#define DXRCAM_V_packus_epi16 _mm256_packus_epi16
#define DXRCAM_V_set1_epi16 _mm256_set1_epi16
#define DXRCAM_V_set1_epi32 _mm256_set1_epi32
#define DXRCAM_V_slli_epi32 _mm256_slli_epi32
#define DXRCAM_V_srai_epi32 _mm256_srai_epi32
#define DXRCAM_V_srli_epi16 _mm256_srli_epi16
#define DXRCAM_V_srli_epi32 _mm256_srli_epi32
#define DXRCAM_V_sub_epi16 _mm256_sub_epi16
#define DXRCAM_V_subs_epu16 _mm256_subs_epu16
#define DXRCAM_V_unpackhi_epi8 _mm256_unpackhi_epi8
#define DXRCAM_V_unpacklo_epi8 _mm256_unpacklo_epi8
#include "nv12_kernels.inl"
#undef V
#undef DXRCAM_END
#undef DXRCAM_V_setzero
#undef DXRCAM_V_loadu
#undef DXRCAM_V_storeu
#undef DXRCAM_V_and
#undef DXRCAM_V_andnot
#undef DXRCAM_V_or
#undef DXRCAM_V_add_epi16
#undef DXRCAM_V_add_epi32
#undef DXRCAM_V_adds_epu16
#undef DXRCAM_V_cmpeq_epi16
#undef DXRCAM_V_madd_epi16
#undef DXRCAM_V_max_epi16
#undef DXRCAM_V_mulhi_epu16
#undef DXRCAM_V_mullo_epi16
#undef DXRCAM_V_packus_epi16
#undef DXRCAM_V_set1_epi16
#undef DXRCAM_V_set1_epi32
#undef DXRCAM_V_slli_epi32
#undef DXRCAM_V_srai_epi32
#undef DXRCAM_V_srli_epi16
#undef DXRCAM_V_srli_epi32
#undef DXRCAM_V_sub_epi16
#undef DXRCAM_V_subs_epu16
#undef DXRCAM_V_unpackhi_epi8
#undef DXRCAM_V_unpacklo_epi8
} // namespace avx2
#ifdef __clang__
#pragma clang attribute pop
#endif

bool
has_avx2()
{
#ifdef _MSC_VER
	int r[4];
	__cpuid(r, 0);
	if (r[0] < 7) {
		return false;
	}
	__cpuid(r, 1);
	constexpr int kSaves = 1 << 27, kAvx = 1 << 28; // the system keeps the wide registers for each thread
	if ((r[2] & kSaves) == 0 || (r[2] & kAvx) == 0 || (_xgetbv(0) & 6) != 6) {
		return false;
	}
	__cpuidex(r, 7, 0);
	return (r[1] & (1 << 5)) != 0;
#else
	return __builtin_cpu_supports("avx2") != 0;
#endif
}

#endif // DXRCAM_X64

RowPath
possible(RowPath wanted)
{
#ifdef DXRCAM_X64
	static const bool avx2_here = has_avx2();
	if (wanted == RowPath::Best || wanted == RowPath::Avx2) {
		return avx2_here ? RowPath::Avx2 : RowPath::Sse2;
	}
	return wanted;
#else
	(void)wanted;
	return RowPath::Plain;
#endif
}

std::atomic<RowPath> &
path()
{
	static std::atomic<RowPath> p{possible(RowPath::Best)};
	return p;
}

inline uint8_t
clamp8(int32_t v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

} // namespace

RowPath
set_row_path(RowPath p)
{
	path() = possible(p);
	return path();
}

void
halved_row(const uint8_t *in, size_t pitch, uint32_t rows_in, uint32_t o, uint32_t bytes, uint8_t *d)
{
	// The output row lies between rows 2o and 2o + 1: Catmull-Rom at 1/4, 3/4, 5/4 and 7/4 of an output row.
	const uint8_t *r[8];
	for (int k = 0; k < 8; k++) {
		const int64_t i = (int64_t)o * 2 - 3 + k;
		r[k] = in + (size_t)std::min<int64_t>(std::max<int64_t>(i, 0), (int64_t)rows_in - 1) * pitch;
	}
	uint32_t x = 0;
#ifdef DXRCAM_X64
	const RowPath p = path();
	if (p == RowPath::Avx2) {
		x = avx2::halve(r, bytes, d);
	} else if (p == RowPath::Sse2) {
		x = sse2::halve(r, bytes, d);
	}
#endif
	for (; x < bytes; x++) {
		const int v = 111 * (r[3][x] + r[4][x]) + 29 * (r[2][x] + r[5][x]) - 9 * (r[1][x] + r[6][x]) -
		              3 * (r[0][x] + r[7][x]);
		d[x] = (uint8_t)std::min(255, std::max(0, (v + 128) >> 8));
	}
}

void
convert_row_pair(const Nv12Matrix &m, const uint8_t *const y[2], const uint8_t *c, uint8_t *const out_y[2],
                 uint8_t *out_c, uint32_t width)
{
	uint32_t x = 0;
#ifdef DXRCAM_X64
	const RowPath p = path();
	if (p == RowPath::Avx2) {
		x = avx2::convert(m, y, c, out_y, out_c, width);
	} else if (p == RowPath::Sse2) {
		x = sse2::convert(m, y, c, out_y, out_c, width);
	}
#endif
	// A piece at a time, what the colour adds to its luma in between.
	constexpr uint32_t kPiece = 512;
	int32_t add[kPiece];
	for (; x < width; x += kPiece) {
		const uint32_t n = std::min(kPiece, width - x);
		const uint8_t *const ci = c + x;
		uint8_t *const co = out_c + x;
		for (uint32_t i = 0; i < n / 2; i++) {
			const int32_t u = ci[2 * i] - 128, v = ci[2 * i + 1] - 128;
			const int32_t s = m.yu * u + m.yv * v + m.luma0;
			add[2 * i] = s;
			add[2 * i + 1] = s;
			co[2 * i] = clamp8((m.uu * u + m.uv * v + m.chroma0) >> 16);
			co[2 * i + 1] = clamp8((m.vu * u + m.vv * v + m.chroma0) >> 16);
		}
		for (int k = 0; k < 2; k++) {
			const uint8_t *const in = y[k] + x;
			uint8_t *const o = out_y[k] + x;
			const int32_t yy = m.yy;
			for (uint32_t i = 0; i < n; i++) {
				o[i] = clamp8((yy * in[i] + add[i]) >> 16);
			}
		}
	}
}

} // namespace dxrcam
