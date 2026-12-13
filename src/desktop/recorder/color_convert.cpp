// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See color_convert.h. The loops are plain so that the compilers
 *         vectorise them: this runs on every frame.
 */

#include "color_convert.h"

#include <cmath>
#include <cstring>
#include <vector>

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

} // namespace

void
to_bt709_limited(ColorSpace from,
                 const uint8_t *y, size_t y_pitch,
                 const uint8_t *uv, size_t uv_pitch,
                 uint8_t *out_y, size_t out_y_pitch,
                 uint8_t *out_uv, size_t out_uv_pitch,
                 uint32_t width, uint32_t height)
{
	if (from == ColorSpace::Bt709Limited) {
		for (uint32_t i = 0; i < height; i++) {
			std::memcpy(out_y + i * out_y_pitch, y + i * y_pitch, width);
		}
		for (uint32_t i = 0; i < height / 2; i++) {
			std::memcpy(out_uv + i * out_uv_pitch, uv + i * uv_pitch, width);
		}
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
		for (uint32_t i = 0; i < pairs; i++) {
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
			for (uint32_t i = 0; i < width; i++) {
				o[i] = clamp8((yy * in[i] + a[i]) >> 16);
			}
		}
	}
}

} // namespace desktop
} // namespace dxrcam
