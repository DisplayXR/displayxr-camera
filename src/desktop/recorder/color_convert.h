// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  NV12 of any of the camera colour spaces to what the file holds:
 *         BT.709, limited range (docs/FORMAT.md 3.1). Pure.
 */

#pragma once

#include "nv12_rows.h"
#include "recorder.h"

namespace dxrcam {
namespace desktop {

Nv12Matrix
matrix_to_bt709(ColorSpace from);

//! @p width and @p height even. The primaries are taken to be the same: only the
//! matrix and the range change.
void
to_bt709_limited(ColorSpace from,
                 const uint8_t *y, size_t y_pitch,
                 const uint8_t *uv, size_t uv_pitch,
                 uint8_t *out_y, size_t out_y_pitch,
                 uint8_t *out_uv, size_t out_uv_pitch,
                 uint32_t width, uint32_t height);

} // namespace desktop
} // namespace dxrcam
