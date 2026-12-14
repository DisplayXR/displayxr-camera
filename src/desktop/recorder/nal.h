// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  H.264 / HEVC as the encoders give it (start codes) into what an MP4
 *         holds: the decoder configuration and samples with length fields. Pure.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxrcam {
namespace desktop {

enum class Codec
{
	Hevc,
	H264,
};

//! The parameter sets found in @p data are added to @p sets (NAL units without
//! start codes; one that is there already is not added again).
void
collect_parameter_sets(Codec codec, const uint8_t *data, size_t size, std::vector<std::vector<uint8_t>> *sets);

//! The content of an `hvcC` / `avcC` box. Empty: the sets are incomplete or unreadable.
std::vector<uint8_t>
decoder_config(Codec codec, const std::vector<std::vector<uint8_t>> &sets);

//! One access unit as an MP4 sample: 4-byte lengths, without parameter sets
//! (they are in the configuration) and delimiters.
std::vector<uint8_t>
to_sample(Codec codec, const uint8_t *data, size_t size);

//! Whether the length fields of a sample add up to its size.
bool
sample_is_whole(const uint8_t *data, size_t size);

} // namespace desktop
} // namespace dxrcam
