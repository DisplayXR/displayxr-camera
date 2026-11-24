// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Frame layout validation, see frame_layout.h.
 */

#include "frame_layout.h"

namespace dxrcam {

uint64_t
nv12_plane_bytes(const FrameLayout &l, uint32_t plane)
{
	const uint64_t rows = plane == 0 ? l.height : (l.height + 1u) / 2u;
	return (uint64_t)l.pitch[plane] * rows;
}

bool
validate_nv12_layout(const FrameLayout &l, std::string *why)
{
	auto fail = [&](const char *w) {
		if (why != nullptr) {
			*why = w;
		}
		return false;
	};
	if (l.width < 2 || l.height < 2 || (l.width & 1u) != 0) {
		return fail("extent (NV12 needs an even width, at least 2x2)");
	}
	if (l.slot_count == 0 || l.slot >= l.slot_count) {
		return fail("slot index out of range");
	}
	if (l.slot_stride == 0 || (uint64_t)l.slot_count * l.slot_stride > l.section_size) {
		return fail("ring larger than the mapping");
	}
	// Y: one byte per pixel; CbCr: interleaved pairs for every two pixels.
	if (l.pitch[0] < l.width || l.pitch[1] < l.width) {
		return fail("row pitch smaller than a row");
	}
	for (uint32_t p = 0; p < 2; p++) {
		const uint64_t end = l.offset[p] + nv12_plane_bytes(l, p);
		if (end < l.offset[p] || end > l.slot_stride) {
			return fail(p == 0 ? "Y plane outside its slot" : "CbCr plane outside its slot");
		}
	}
	return true;
}

} // namespace dxrcam
