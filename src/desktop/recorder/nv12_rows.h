// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What is done to every row of a camera's NV12 frame: a half
 *         side-by-side picture made half as high, and a change of matrix and
 *         range. Pure. The recorder and the desktop app's camera code both use it
 *         (nv12_rows.cmake).
 *
 * The sums are whole numbers and the same on every processor: the plain loops
 * say what they are, x86-64 does them 16 or 32 bytes at a time (nv12_kernels.inl).
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace dxrcam {

//! What the rows are done with. Best: what this processor has.
enum class RowPath
{
	Best,
	Plain,
	Sse2, //!< the same as Plain where there is no x86-64
	Avx2, //!< ... or no AVX2
};
//! For the tests: the path that Best means from now on. Returns the one in use.
RowPath
set_row_path(RowPath path);

//! Row @p o of a plane made half as high, from @p rows_in rows of @p bytes: an
//! 8-tap low-pass (the cubic of pixel_aspect.cpp at half scale).
void
halved_row(const uint8_t *in, size_t pitch, uint32_t rows_in, uint32_t o, uint32_t bytes, uint8_t *out);

//! Both chroma differences (value - 128) to the new luma and chroma, and luma to
//! luma, 16.16: each below 2 in size, yy not negative. luma0 and chroma0 hold the
//! new zero, the old black and the rounding.
struct Nv12Matrix
{
	int32_t yy, yu, yv, uu, uv, vu, vv;
	int32_t luma0, chroma0;
};

//! Two rows of luma and the row of chroma they share. Out may be in.
void
convert_row_pair(const Nv12Matrix &m, const uint8_t *const y[2], const uint8_t *c, uint8_t *const out_y[2],
                 uint8_t *out_c, uint32_t width);

} // namespace dxrcam
