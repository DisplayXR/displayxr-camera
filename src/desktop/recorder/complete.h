// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  From the recording to the clip: what stop() does at the end and
 *         recover() after a crash, the same code for both.
 */

#pragma once

#include "rec_file.h"
#include "recorder.h"

#include <string>

namespace dxrcam {
namespace desktop {

//! `<x>.mp4` -> `<x>.recording.mp4`, `<x>.recording.xmp`.
std::string
recording_of(const std::string &clip);
std::string
sidecar_of(const std::string &recording);

//! The clip's static metadata without its convergence, as the sidecar holds it.
dxrmedia::StereoMeta
clip_meta(const dxrmedia::StereoMeta &base, uint32_t eye_width, uint32_t eye_height);

/*!
 * Completes the recording @p f (open, at @p recording): index, metadata, fast
 * start, and the name @p clip (or the next free one like it). @p f is closed.
 * @p base: the static metadata; null = from the sidecar. On failure the file
 * stays; @p empty then says whether there is nothing in it.
 */
RecorderResult
complete_recording(RecFile *f, const std::string &recording, const std::string &clip,
                   const dxrmedia::StereoMeta *base, bool *empty);

} // namespace desktop
} // namespace dxrcam
