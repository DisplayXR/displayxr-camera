// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Android hardware buffers as Vulkan images (Review's clip playback):
 *         the decoder renders into an AImageReader, each AHardwareBuffer is
 *         imported once (VK_ANDROID_external_memory_android_hardware_buffer)
 *         and sampled through a Y'CbCr conversion. No CPU copy of a frame: the
 *         3840x1440 clips decode at their own rate this way, which the
 *         ByteBuffer path (a copy out of the decoder's tiled layout) cannot.
 *
 * Colour: a Review clip's conversion is BT.709 limited range (FORMAT.md §3.1,
 * the same as the CPU path's shader), whatever the buffer suggests: one colour
 * for both paths. A camera eye (XR_DXR_stereo_camera spec v9, §5.10.2) uses
 * what the runtime states for the frame (set_stated_colour), and the driver's
 * suggestion for what it leaves UNKNOWN (gpu_frames.h choose_ycbcr).
 *
 * The cache is keyed by the caller: the buffer's address (Review) or its index
 * in the camera's current buffer set (retire_all() when the set changes).
 * Render thread only.
 */
#pragma once

#include "deferred_release.h"
#include "vk_util.h"

#include <cstdint>
#include <unordered_map>

struct AHardwareBuffer;

namespace dxrcam {

class AhbImporter
{
public:
	//! False when the device was created without the extension (the CPU path then).
	//! @p later / @p retire_frames: where (and how long) replaced objects wait
	//! for the frames in flight before they are destroyed.
	bool
	init(const VkCtx &ctx, DeferredRelease *later, uint32_t retire_frames);
	void
	destroy();
	bool
	ready() const
	{
		return ready_;
	}

	struct Imported
	{
		VkImage image = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		uint32_t w = 0, h = 0;
	};
	/*!
	 * The buffer as a sampled image (cached per buffer: the decoder cycles a
	 * few). @p sampler: the conversion's sampler, which the image must be read
	 * with (immutable in the pipeline's layout); it changes only when the
	 * buffers' external format does.
	 */
	bool
	import(AHardwareBuffer *buffer, Imported *out, VkSampler *sampler, uint64_t *generation)
	{
		return import(buffer, (uint64_t)(uintptr_t)buffer, out, sampler, generation);
	}
	//! ... cached under @p key (an entry whose buffer is another one is replaced).
	bool
	import(AHardwareBuffer *buffer, uint64_t key, Imported *out, VkSampler *sampler, uint64_t *generation);

	//! Camera frames: the colour the runtime states (XrStereoCameraYcbcrModelDXR /
	//! RangeDXR, 0 = UNKNOWN = the driver's suggestion) instead of Review's fixed
	//! BT.709 limited range. A change makes a new conversion at the next import.
	void
	set_stated_colour(uint32_t xr_model, uint32_t xr_range)
	{
		stated_ = true;
		xr_model_ = xr_model;
		xr_range_ = xr_range;
	}
	//! The log's name for this importer ("review", "camera eye 0", ...).
	void
	set_label(const char *label)
	{
		label_ = label;
	}
	//! The conversion's Vulkan model / range (luma weights for a pass that wants Y').
	uint32_t
	model() const
	{
		return model_;
	}
	uint32_t
	range() const
	{
		return range_;
	}

	//! The acquire barrier from the decoder (foreign queue) before sampling a new frame.
	void
	acquire(VkCommandBuffer cmd, VkImage image) const;
	//! ... and the release back to it once a frame is no longer sampled (the
	//! queue-family ownership transfer has two halves).
	void
	release(VkCommandBuffer cmd, VkImage image) const;

	//! Forget every imported buffer once the frames in flight are done with it.
	void
	retire_all();
	//! Forget every imported buffer now (the device is idle).
	void
	clear();

private:
	struct Entry
	{
		Imported im;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		AHardwareBuffer *buffer = nullptr; //!< acquired: its address stays this buffer's
	};
	bool
	make_conversion(uint64_t external_format,
	                VkFormat format,
	                VkFormatFeatureFlags features,
	                uint32_t model,
	                uint32_t range,
	                const char *colour_why);

	VkCtx ctx_;
	bool ready_ = false;
	DeferredRelease *later_ = nullptr;
	uint32_t retire_frames_ = 4;
	uint64_t generation_ = 0; //!< a new number (process-wide) with every new conversion (sampler)
	void *get_props_ = nullptr; //!< PFN_vkGetAndroidHardwareBufferPropertiesANDROID
	void *create_conv_ = nullptr, *destroy_conv_ = nullptr;
	uint64_t external_format_ = 0;
	VkFormat format_ = VK_FORMAT_UNDEFINED;
	VkSamplerYcbcrConversion conv_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	std::unordered_map<uint64_t, Entry> cache_;
	bool stated_ = false; //!< camera colour (set_stated_colour), else Review's fixed one
	uint32_t xr_model_ = 0, xr_range_ = 0;
	uint32_t seen_model_ = 0, seen_range_ = 0; //!< the stated colour the cached images were made under
	uint32_t model_ = 0, range_ = 0; //!< the current conversion's (VkSamplerYcbcrModelConversion / Range)
	const char *label_ = "review";
};

} // namespace dxrcam
