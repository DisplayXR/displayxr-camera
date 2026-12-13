// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See nal.h.
 */

#include "nal.h"

#include <algorithm>

namespace dxrcam {
namespace desktop {

namespace {

struct Nal
{
	const uint8_t *p;
	size_t n;
};

std::vector<Nal>
split(const uint8_t *d, size_t size)
{
	std::vector<Nal> out;
	size_t start = SIZE_MAX;
	for (size_t i = 0; i + 3 <= size;) {
		if (d[i + 2] > 1) {
			i += 3;
		} else if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
			if (start != SIZE_MAX) {
				out.push_back({d + start, i - start});
			}
			start = i + 3;
			i += 3;
		} else {
			i++;
		}
	}
	if (start != SIZE_MAX && start < size) {
		out.push_back({d + start, size - start});
	}
	for (Nal &n : out) { // the zeros before the next start code
		while (n.n > 0 && n.p[n.n - 1] == 0) {
			n.n--;
		}
	}
	out.erase(std::remove_if(out.begin(), out.end(), [](const Nal &n) { return n.n == 0; }), out.end());
	return out;
}

int
type_of(Codec c, uint8_t first)
{
	return c == Codec::Hevc ? (first >> 1) & 0x3F : first & 0x1F;
}

bool
is_set(Codec c, int t)
{
	return c == Codec::Hevc ? t >= 32 && t <= 34 : t == 7 || t == 8; // VPS SPS PPS
}

//! A NAL unit's content without its emulation prevention bytes, read bit by bit.
class Bits
{
public:
	Bits(const std::vector<uint8_t> &nal)
	{
		for (size_t i = 0; i < nal.size(); i++) {
			if (i >= 2 && nal[i] == 3 && nal[i - 1] == 0 && nal[i - 2] == 0) {
				continue;
			}
			d_.push_back(nal[i]);
		}
	}
	uint32_t
	u(int n)
	{
		uint32_t v = 0;
		while (n-- > 0) {
			if (at_ / 8 >= d_.size()) {
				bad_ = true;
				return 0;
			}
			v = v << 1 | (uint32_t)(d_[at_ / 8] >> (7 - at_ % 8) & 1);
			at_++;
		}
		return v;
	}
	uint32_t
	ue()
	{
		int zeros = 0;
		while (!bad_ && u(1) == 0 && zeros < 32) {
			zeros++;
		}
		return zeros >= 32 ? 0 : (1u << zeros) - 1 + u(zeros);
	}
	void
	skip(int n)
	{
		at_ += (size_t)n;
	}
	bool
	bad() const
	{
		return bad_;
	}

private:
	std::vector<uint8_t> d_;
	size_t at_ = 0;
	bool bad_ = false;
};

void
u16(std::vector<uint8_t> *o, size_t v)
{
	o->push_back((uint8_t)(v >> 8));
	o->push_back((uint8_t)v);
}

std::vector<uint8_t>
hevc_config(const std::vector<std::vector<uint8_t>> &sets)
{
	const std::vector<uint8_t> *sps = nullptr;
	for (const auto &s : sets) {
		if (type_of(Codec::Hevc, s[0]) == 33 && sps == nullptr) {
			sps = &s;
		}
	}
	if (sps == nullptr) {
		return {};
	}
	Bits b(*sps);
	b.skip(16 + 4);
	const uint32_t layers = b.u(3); // sps_max_sub_layers_minus1
	const uint32_t nested = b.u(1);
	uint8_t ptl[12]; // general profile space .. level: the same bytes in the box
	for (uint8_t &v : ptl) {
		v = (uint8_t)b.u(8);
	}
	if (layers > 0) {
		uint32_t present[8] = {}, level[8] = {};
		for (uint32_t i = 0; i < 8; i++) {
			const uint32_t f = b.u(2);
			if (i < layers) {
				present[i] = f >> 1;
				level[i] = f & 1;
			}
		}
		for (uint32_t i = 0; i < layers; i++) {
			b.skip((present[i] ? 88 : 0) + (level[i] ? 8 : 0));
		}
	}
	b.ue(); // id
	const uint32_t chroma = b.ue();
	if (chroma == 3) {
		b.skip(1);
	}
	b.ue(); // width
	b.ue(); // height
	if (b.u(1)) {
		for (int i = 0; i < 4; i++) {
			b.ue();
		}
	}
	const uint32_t luma_bits = b.ue(), chroma_bits = b.ue();
	if (b.bad() || chroma > 3 || luma_bits > 8 || chroma_bits > 8) {
		return {};
	}
	std::vector<uint8_t> o = {1};
	o.insert(o.end(), ptl, ptl + 12);
	o.push_back(0xF0); // min_spatial_segmentation: unknown
	o.push_back(0x00);
	o.push_back(0xFC); // parallelism: unknown
	o.push_back((uint8_t)(0xFC | chroma));
	o.push_back((uint8_t)(0xF8 | luma_bits));
	o.push_back((uint8_t)(0xF8 | chroma_bits));
	u16(&o, 0); // average frame rate: unknown
	o.push_back((uint8_t)((layers + 1) << 3 | nested << 2 | 3));
	o.push_back(3);
	for (int t = 32; t <= 34; t++) {
		size_t n = 0;
		for (const auto &s : sets) {
			n += type_of(Codec::Hevc, s[0]) == t;
		}
		if (n == 0) {
			return {};
		}
		o.push_back((uint8_t)(0x80 | t)); // all of them are here
		u16(&o, n);
		for (const auto &s : sets) {
			if (type_of(Codec::Hevc, s[0]) == t) {
				u16(&o, s.size());
				o.insert(o.end(), s.begin(), s.end());
			}
		}
	}
	return o;
}

std::vector<uint8_t>
h264_config(const std::vector<std::vector<uint8_t>> &sets)
{
	std::vector<const std::vector<uint8_t> *> sps, pps;
	for (const auto &s : sets) {
		(type_of(Codec::H264, s[0]) == 7 ? sps : pps).push_back(&s);
	}
	if (sps.empty() || pps.empty() || sps[0]->size() < 4) {
		return {};
	}
	const std::vector<uint8_t> &s = *sps[0];
	std::vector<uint8_t> o = {1, s[1], s[2], s[3], 0xFF, (uint8_t)(0xE0 | sps.size())};
	for (const auto *v : sps) {
		u16(&o, v->size());
		o.insert(o.end(), v->begin(), v->end());
	}
	o.push_back((uint8_t)pps.size());
	for (const auto *v : pps) {
		u16(&o, v->size());
		o.insert(o.end(), v->begin(), v->end());
	}
	if (s[1] == 100 || s[1] == 110 || s[1] == 122 || s[1] == 144) {
		Bits b(s);
		b.skip(32);
		b.ue();
		const uint32_t chroma = b.ue();
		if (chroma == 3) {
			b.skip(1);
		}
		const uint32_t luma_bits = b.ue(), chroma_bits = b.ue();
		if (b.bad()) {
			return {};
		}
		o.push_back((uint8_t)(0xFC | chroma));
		o.push_back((uint8_t)(0xF8 | luma_bits));
		o.push_back((uint8_t)(0xF8 | chroma_bits));
		o.push_back(0);
	}
	return o;
}

} // namespace

void
collect_parameter_sets(Codec codec, const uint8_t *data, size_t size, std::vector<std::vector<uint8_t>> *sets)
{
	for (const Nal &n : split(data, size)) {
		if (is_set(codec, type_of(codec, n.p[0]))) {
			std::vector<uint8_t> v(n.p, n.p + n.n);
			if (std::find(sets->begin(), sets->end(), v) == sets->end()) {
				sets->push_back(std::move(v));
			}
		}
	}
}

std::vector<uint8_t>
decoder_config(Codec codec, const std::vector<std::vector<uint8_t>> &sets)
{
	return codec == Codec::Hevc ? hevc_config(sets) : h264_config(sets);
}

std::vector<uint8_t>
to_sample(Codec codec, const uint8_t *data, size_t size)
{
	std::vector<uint8_t> o;
	o.reserve(size + 64);
	for (const Nal &n : split(data, size)) {
		const int t = type_of(codec, n.p[0]);
		if (is_set(codec, t) || t == (codec == Codec::Hevc ? 35 : 9)) {
			continue;
		}
		for (int s = 24; s >= 0; s -= 8) {
			o.push_back((uint8_t)(n.n >> s));
		}
		o.insert(o.end(), n.p, n.p + n.n);
	}
	return o;
}

bool
sample_is_whole(const uint8_t *d, size_t size)
{
	size_t at = 0;
	while (at + 4 < size) {
		const size_t n = (size_t)d[at] << 24 | (size_t)d[at + 1] << 16 | (size_t)d[at + 2] << 8 | d[at + 3];
		if (n == 0 || n > size - at - 4) {
			return false;
		}
		at += 4 + n;
	}
	return size > 0 && at == size;
}

} // namespace desktop
} // namespace dxrcam
