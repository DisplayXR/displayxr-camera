// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See color_convert.h; the sums themselves are in nv12_rows.h.
 */

#include "color_convert.h"

#include <cmath>
#include <cstring>

namespace dxrcam {
namespace desktop {

Nv12Matrix
matrix_to_bt709(ColorSpace from)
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
	Nv12Matrix m;
	m.yy = q(219 * ys);
	m.yu = q(219 * cs * y_u);
	m.yv = q(219 * cs * y_v);
	m.uu = q(224 * cs * u_u);
	m.uv = q(224 * cs * u_v);
	m.vu = q(224 * cs * v_u);
	m.vv = q(224 * cs * v_v);
	m.luma0 = 16 * 65536 + 32768 - (full ? 0 : 16) * m.yy;
	m.chroma0 = 128 * 65536 + 32768;
	return m;
}

void
to_bt709_limited(ColorSpace from,
                 const uint8_t *y, size_t y_pitch,
                 const uint8_t *uv, size_t uv_pitch,
                 uint8_t *out_y, size_t out_y_pitch,
                 uint8_t *out_uv, size_t out_uv_pitch,
                 uint32_t width, uint32_t height)
{
	const bool same = from == ColorSpace::Bt709Limited;
	const Nv12Matrix m = matrix_to_bt709(from);
	for (uint32_t r = 0; r < height / 2; r++) {
		const uint8_t *const in[2] = {y + 2 * r * y_pitch, y + (2 * r + 1) * y_pitch};
		uint8_t *const out[2] = {out_y + 2 * r * out_y_pitch, out_y + (2 * r + 1) * out_y_pitch};
		const uint8_t *const c = uv + r * uv_pitch;
		uint8_t *const oc = out_uv + r * out_uv_pitch;
		if (same) {
			std::memcpy(out[0], in[0], width);
			std::memcpy(out[1], in[1], width);
			std::memcpy(oc, c, width);
		} else {
			convert_row_pair(m, in, c, out, oc, width);
		}
	}
}

} // namespace desktop
} // namespace dxrcam
