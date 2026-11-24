// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Validation of an acquired frame's layout against the mapped ring
 *         before any byte is read (the runtime's numbers are not trusted
 *         blindly). Pure; host-tested.
 */

#pragma once

#include <cstdint>
#include <string>

namespace dxrcam {

struct FrameLayout
{
	uint64_t section_size = 0; //!< bytes mapped
	uint32_t slot_count = 0;
	uint64_t slot_stride = 0;
	uint32_t slot = 0;
	uint32_t width = 0, height = 0; //!< full side-by-side extent
	uint32_t pitch[2] = {0, 0};     //!< NV12: Y, CbCr
	uint64_t offset[2] = {0, 0};    //!< within the slot
};

//! Bytes of each NV12 plane (rows: height, and ceil(height / 2) for CbCr).
uint64_t
nv12_plane_bytes(const FrameLayout &l, uint32_t plane);

//! True when the NV12 frame lies entirely inside its slot and the mapping.
//! @p why receives the reason otherwise.
bool
validate_nv12_layout(const FrameLayout &l, std::string *why);

} // namespace dxrcam
