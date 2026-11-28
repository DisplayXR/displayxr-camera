// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The capture sizes the user chooses in the Pro panel (David,
 *         2026-11-28: "offer 2 options for pics (and videos?) for resolution
 *         to trade off speed and resolution; we never want to crop, always
 *         full width left and right eyes"), kept across launches, and the
 *         size the NEXT photo or clip will have (the capture chip). Pure but
 *         for load / save; host-tested.
 *
 *  - Photo Full: the runtime's full still (camera_modes.h choose_still_mode,
 *    4096x3072 per eye on the tablet's rear pair; a few seconds). Photo Fast:
 *    the stream frame on screen at the stream's size, saved at once. Default
 *    Fast. Offered only when the camera has a Full still (else Fast only).
 *  - Video Full: the largest stream mode. Video Smooth: the next smaller one
 *    of the same field of view (more frames per second in low light).
 *    Default Full. Offered only when there is a Smooth mode.
 * Every option is the full field of view, both eyes full width (camera_modes.h
 * same_field_of_view).
 */

#pragma once

#include "camera_modes.h"

#include <cstdint>
#include <string>

namespace dxrcam {

enum class PhotoSize : uint32_t
{
	Full = 0,
	Fast = 1,
};

struct CaptureSettings
{
	PhotoSize photo = PhotoSize::Fast;
	StreamSize video = StreamSize::Full;
	bool
	operator==(const CaptureSettings &o) const
	{
		return photo == o.photo && video == o.video;
	}
	bool
	operator!=(const CaptureSettings &o) const
	{
		return !(*this == o);
	}
};

//! "photo=fast\nvideo=full\n". Unknown keys / values are ignored (the defaults stay).
std::string
format_settings(const CaptureSettings &s);
CaptureSettings
parse_settings(const std::string &text);

//! The file in the app's private directory; a missing / unreadable file = the defaults.
CaptureSettings
load_settings(const std::string &path);
bool
save_settings(const std::string &path, const CaptureSettings &s);

//! What the open camera offers (CameraStats full_mode / smooth_mode / still_mode, mode).
struct SizeOffer
{
	ModeDesc stream; //!< the open stream's mode
	ModeDesc full;   //!< video Full (w == 0: unknown)
	ModeDesc smooth; //!< video Smooth (w == 0: none, option hidden)
	ModeDesc still;  //!< photo Full (w == 0: none, option hidden)
};

//! The photo size that applies: Full only when the camera has a Full still.
PhotoSize
effective_photo_size(const CaptureSettings &s, const SizeOffer &o);

/*!
 * The per-eye size the next photo (@p photo_mode) or clip will have: the Full
 * still, or the stream's size. 0 x 0 when nothing is known yet.
 */
void
next_capture_size(bool photo_mode, const CaptureSettings &s, const SizeOffer &o, uint32_t *w, uint32_t *h);

//! "4096 × 3072 per eye" (UTF-8); "" for 0 x 0.
std::string
format_per_eye(uint32_t w, uint32_t h);

} // namespace dxrcam
