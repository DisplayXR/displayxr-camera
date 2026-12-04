// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  StereoPairSource over the runtime's RECTIFIED NV12 shared-memory
 *         stream: the newest CPU frame from CameraStream is uploaded into a Y
 *         and a CbCr texture; each eye is one half of them.
 *
 * Replaced later by a RAW + AHardwareBuffer source with an in-app GPU
 * rectification pass (stereo_source.h); nothing downstream changes.
 */

#pragma once

#include "camera_stream.h"
#include "stereo_source.h"
#include "vk_util.h"

namespace dxrcam {

class Nv12PairSource : public StereoPairSource
{
public:
	bool
	init(const VkCtx &ctx, CameraStream *camera, uint32_t slots);
	void
	destroy();

	bool
	prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out) override;

	LumaPair
	latest_luma() override;

private:
	VkCtx ctx_;
	CameraStream *camera_ = nullptr;
	static constexpr uint32_t kMaxSlots = 4;
	uint32_t slots_ = 0;
	VkBufferMem staging_[kMaxSlots];
	VkImageMem y_, uv_;
	uint64_t uploaded_index_ = 0;
	uint64_t uploaded_gen_ = 0; //!< the stream of uploaded_index_ (indices restart with every stream)
	bool have_ = false;
	RectifiedStereoPair pair_;
};

} // namespace dxrcam
