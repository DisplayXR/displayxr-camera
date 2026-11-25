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
 * The conversion is BT.709 limited range (FORMAT.md §3.1, the same as the CPU
 * path's shader), whatever the buffer suggests: one colour for both paths.
 * Render thread only.
 */
#pragma once

#include "vk_util.h"

#include <cstdint>
#include <unordered_map>

struct AHardwareBuffer;

namespace dxrcam {

class AhbImporter
{
public:
	//! False when the device was created without the extension (the CPU path then).
	bool
	init(const VkCtx &ctx);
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
	import(AHardwareBuffer *buffer, Imported *out, VkSampler *sampler);

	//! The acquire barrier from the decoder (foreign queue) before sampling a new frame.
	void
	acquire(VkCommandBuffer cmd, VkImage image) const;

	//! Forget every imported buffer (the caller waited for the GPU).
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
	make_conversion(uint64_t external_format, VkFormat format, VkFormatFeatureFlags features);

	VkCtx ctx_;
	bool ready_ = false;
	void *get_props_ = nullptr; //!< PFN_vkGetAndroidHardwareBufferPropertiesANDROID
	void *create_conv_ = nullptr, *destroy_conv_ = nullptr;
	uint64_t external_format_ = 0;
	VkFormat format_ = VK_FORMAT_UNDEFINED;
	VkSamplerYcbcrConversion conv_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	std::unordered_map<AHardwareBuffer *, Entry> cache_;
};

} // namespace dxrcam
