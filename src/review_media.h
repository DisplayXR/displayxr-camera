// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Loading a capture for the Review screen, off the render thread:
 *         a still's two MPF views decoded and scaled to display size, and what
 *         its XMP says (convergence, scale, camera); a clip's static XMP.
 *         Pure C++ (dxrmedia (DisplayXR/displayxr-media) + stb_image); host-tested on real files.
 *
 * Decoding: stb_image (the app's minimum is API 29; the platform's
 * AImageDecoder is API 30), both views on their own threads, then a box
 * downscale to at most `max_w` per eye. The pixels are sRGB-encoded RGBA8,
 * which is what the preview samples (PixelKind::Rgba).
 */
#pragma once

#include "review_model.h"

#include "dxrmedia/metadata.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

struct ReviewStill
{
	std::vector<uint8_t> left, right; //!< RGBA8, w x h each (right empty: a mono file)
	uint32_t w = 0, h = 0;            //!< the displayed size of one eye
	ReviewMedia media;
	std::vector<uint8_t> thumb;       //!< a small left eye (the rail's thumbnail), thumb_w wide
	uint32_t thumb_w = 0, thumb_h = 0;
};

//! What the Review screen shows of a file's XMP. @p facing_hint names the
//! camera when the file does not ("Rear camera" / "Front camera").
ReviewMedia
review_media_from_meta(const dxrmedia::StereoMeta &m, uint32_t eye_w, uint32_t eye_h, bool video);

//! Read all of @p fd (from its current offset) into @p out, at most @p max_bytes.
bool
read_fd_fully(int fd, std::vector<uint8_t> *out, size_t max_bytes);

/*!
 * A still (docs/FORMAT.md §1) from its bytes: both views decoded, each scaled
 * to at most @p max_w wide (aspect kept). A file that is not ours, or has no
 * second view, is shown in 2D (media.stereo false, right empty); a damaged
 * file fails with @p error set.
 */
bool
load_review_still(const std::vector<uint8_t> &file, uint32_t max_w, ReviewStill *out, std::string *error);

//! A clip's static XMP (docs/FORMAT.md §3.2) from its fd: convergence, scale,
//! camera; eye size from the XMP. Duration is the player's.
bool
load_review_clip_meta(int fd, ReviewMedia *out, std::string *error);

} // namespace dxrcam
