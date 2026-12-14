// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Included by nv12_rows.cpp once for each register size, which the macros V(), VI,
// kBytes and DXRCAM_END() stand for. unpack and pack work within 16 bytes: what one takes apart
// the other puts together, and nothing in between minds the order.

//! The 8-tap sum of halved_row(), in 16 bits. 111 a + 29 b - 9 c - 3 d + 128 does not
//! fit, but its ends do not matter: 111 a fits without a sign, the rest with one, and
//! the two are put together with saturation. Below 0 it is 0, above 65535 it is 255,
//! which is what the clamp makes of them. Returns the bytes done.
static uint32_t
halve(const uint8_t *const r[8], uint32_t bytes, uint8_t *d)
{
	const VI zero = V(setzero)();
	const VI k111 = V(set1_epi16)(111), k29 = V(set1_epi16)(29), k3 = V(set1_epi16)(3), round = V(set1_epi16)(128);
	uint32_t x = 0;
	for (; x + kBytes <= bytes; x += kBytes) {
		VI in[8];
		for (int k = 0; k < 8; k++) {
			in[k] = V(loadu)((const VI *)(r[k] + x));
		}
		VI o[2];
		for (int h = 0; h < 2; h++) {
			const auto pair = [&](int i) {
				return h == 0 ? V(add_epi16)(V(unpacklo_epi8)(in[i], zero), V(unpacklo_epi8)(in[7 - i], zero))
				              : V(add_epi16)(V(unpackhi_epi8)(in[i], zero), V(unpackhi_epi8)(in[7 - i], zero));
			};
			const VI a = pair(3), b = pair(2), c = pair(1), e = pair(0);
			const VI minus = V(mullo_epi16)(V(add_epi16)(V(add_epi16)(c, V(add_epi16)(c, c)), e), k3);
			const VI rest = V(sub_epi16)(V(add_epi16)(V(mullo_epi16)(b, k29), round), minus);
			const VI up = V(max_epi16)(rest, zero), down = V(max_epi16)(V(sub_epi16)(zero, rest), zero);
			o[h] = V(srli_epi16)(V(subs_epu16)(V(adds_epu16)(V(mullo_epi16)(a, k111), up), down), 8);
		}
		V(storeu)((VI *)(d + x), V(packus_epi16)(o[0], o[1]));
	}
	DXRCAM_END();
	return x;
}

//! x * c for two 16-bit values in each 32 bits and factors of 18 bits: c = 4 high + low.
struct Factors
{
	VI high, low;
	Factors(int32_t a, int32_t b)
	{
		const auto two = [](int32_t u, int32_t v) {
			return V(set1_epi32)((int32_t)((uint32_t)(uint16_t)(int16_t)v << 16 | (uint16_t)(int16_t)u));
		};
		high = two(a >> 2, b >> 2);
		low = two(a & 3, b & 3);
	}
	VI
	sum(VI uv, VI add) const
	{
		return V(add_epi32)(V(add_epi32)(V(slli_epi32)(V(madd_epi16)(uv, high), 2), V(madd_epi16)(uv, low)), add);
	}
};

//! convert_row_pair(). Returns the pixels done.
static uint32_t
convert(const Nv12Matrix &m, const uint8_t *const y[2], const uint8_t *c, uint8_t *const out_y[2], uint8_t *out_c,
        uint32_t width)
{
	const VI zero = V(setzero)(), mid = V(set1_epi16)(128), low = V(set1_epi32)(0xFFFF), one = V(set1_epi16)(1);
	const Factors to_y(m.yu, m.yv), to_u(m.uu, m.uv), to_v(m.vu, m.vv);
	const VI luma0 = V(set1_epi32)(m.luma0), chroma0 = V(set1_epi32)(m.chroma0);
	const VI part = V(set1_epi16)((int16_t)(m.yy & 0xFFFF)), whole = V(set1_epi16)((int16_t)(-(m.yy >> 16))); // all ones or none
	uint32_t x = 0;
	for (; x + kBytes <= width; x += kBytes) {
		const VI in = V(loadu)((const VI *)(c + x));
		const VI luma[2] = {V(loadu)((const VI *)(y[0] + x)), V(loadu)((const VI *)(y[1] + x))};
		VI colour[2], o[2][2];
		for (int h = 0; h < 2; h++) {
			const VI uv = V(sub_epi16)(h == 0 ? V(unpacklo_epi8)(in, zero) : V(unpackhi_epi8)(in, zero), mid);
			const VI u = V(srai_epi32)(to_u.sum(uv, chroma0), 16), v = V(srai_epi32)(to_v.sum(uv, chroma0), 16);
			colour[h] = V(or)(V(and)(u, low), V(slli_epi32)(v, 16));
			// What the colour adds to both pixels of a pair, its lower and its upper 16 bits.
			const VI add = to_y.sum(uv, luma0);
			const VI add_low = V(or)(V(and)(add, low), V(slli_epi32)(add, 16));
			const VI add_high = V(add_epi16)(V(or)(V(srli_epi32)(add, 16), V(andnot)(low, add)), one);
			for (int k = 0; k < 2; k++) {
				const VI p = h == 0 ? V(unpacklo_epi8)(luma[k], zero) : V(unpackhi_epi8)(luma[k], zero);
				const VI l = V(mullo_epi16)(p, part);
				const VI carry = V(cmpeq_epi16)(V(add_epi16)(l, add_low), V(adds_epu16)(l, add_low)); // -1: there is none
				o[k][h] = V(add_epi16)(V(add_epi16)(V(mulhi_epu16)(p, part), V(and)(p, whole)), V(add_epi16)(add_high, carry));
			}
		}
		V(storeu)((VI *)(out_c + x), V(packus_epi16)(colour[0], colour[1]));
		V(storeu)((VI *)(out_y[0] + x), V(packus_epi16)(o[0][0], o[0][1]));
		V(storeu)((VI *)(out_y[1] + x), V(packus_epi16)(o[1][0], o[1][1]));
	}
	DXRCAM_END();
	return x;
}
