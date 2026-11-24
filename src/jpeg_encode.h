// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  RGBA8 -> baseline JPEG. On Android the platform's encoder
 *         (AndroidBitmap_compress, API 30, looked up at run time because the
 *         app's minimum is API 29); elsewhere, or when it is missing,
 *         stb_image_write (slower, same result shape).
 */

#pragma once

#include <cstdint>
#include <vector>

namespace dxrcam {

//! @p rgba: @p w x @p h, @p stride bytes per row, alpha ignored (opaque).
//! @p used_platform (optional): true when the platform encoder made it.
bool
encode_jpeg(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, int quality, std::vector<uint8_t> *out,
            bool *used_platform = nullptr);

} // namespace dxrcam
