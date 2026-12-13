// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The few file calls the capture stage makes, on every platform.
 *         Paths are UTF-8 everywhere (on Windows too).
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

bool
file_exists(const std::string &path);

/*!
 * Write a NEW file: fails when @p path exists (never overwrites a capture),
 * flushed to the disk before it returns true, removed again when a write fails.
 * @p exists (may be null) says whether an existing file was the reason.
 */
bool
write_new_file(const std::string &path, const std::vector<uint8_t> &bytes, bool *exists = nullptr);

} // namespace dxrcam
