// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The Review screen's picture as a RectifiedStereoPair, so it goes
 *         through the viewfinder's own stereo submit (PreviewRenderer): a
 *         still's two decoded views (RGBA, one side-by-side image), or a
 *         clip's decoded frame (NV12, BT.709 limited range, side by side as
 *         stored). The pixels are rectified and unconverged (FORMAT.md §0):
 *         the convergence is applied when they are sampled (view_math.h).
 *
 * Threads: set_*() from any thread (the loader, the clip decoder); prepare()
 * on the render thread, outside the render pass, in the frame's command
 * buffer. Images change size only when a different capture opens; the GPU is
 * then waited for once (as Nv12PairSource does on a new stream size).
 */
#pragma once

#include "stereo_source.h"
#include "vk_util.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace dxrcam {

//! A decoded clip frame: NV12, the full side-by-side width, packed.
struct ClipFrame
{
	std::vector<uint8_t> nv12; //!< Y (w x h) then interleaved CbCr (w x h/2)
	uint32_t w = 0, h = 0;     //!< full frame (both eyes side by side)
	int64_t pts_us = 0;
	uint64_t serial = 0;       //!< increases with every decoded frame, from 1 (upload once)
	bool show_now = false;     //!< the first frame after a seek: shown at once, whatever its time
};

//! A decoded still pair: RGBA8, sRGB-encoded.
struct StillPixels
{
	std::vector<uint8_t> left, right; //!< right empty: a mono file (both eyes show left)
	uint32_t w = 0, h = 0;
};

class ReviewSource
{
public:
	static constexpr uint32_t kMaxSlots = 4;

	bool
	init(const VkCtx &ctx, uint32_t slots);
	void
	destroy(); //!< the device must be idle

	void
	set_still(std::shared_ptr<const StillPixels> s);
	void
	set_frame(std::shared_ptr<const ClipFrame> f);
	//! Nothing to show (a capture is loading, or the screen closed).
	void
	clear();

	/*!
	 * Upload what changed and describe the pair. @p two_d: both displayed eyes
	 * show the left view (the 2D toggle, a mono file). False while there is
	 * nothing to show.
	 */
	bool
	prepare(VkCommandBuffer cmd, uint32_t slot, bool two_d, RectifiedStereoPair *out);

private:
	bool
	ensure(VkImageMem *img, uint32_t w, uint32_t h, VkFormat f);
	bool
	ensure_staging(uint32_t slot, size_t bytes);

	VkCtx ctx_;
	uint32_t slots_ = 0;
	std::mutex mutex_;
	std::shared_ptr<const StillPixels> still_;   //!< mutex_
	std::shared_ptr<const ClipFrame> frame_;     //!< mutex_
	uint64_t gen_ = 0;                           //!< mutex_: bumps on every set_* / clear
	uint64_t uploaded_gen_ = 0;
	uint64_t uploaded_serial_ = 0;
	enum class Shown { None, Still, Clip } shown_ = Shown::None;
	bool mono_ = false;
	uint32_t eye_w_ = 0, eye_h_ = 0;
	VkImageMem rgba_; //!< still: left | right, side by side
	VkImageMem y_, uv_;
	VkBufferMem staging_[kMaxSlots];
};

} // namespace dxrcam
