// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Small Vulkan helpers shared by the source and the preview.
 */

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace dxrcam {

struct VkCtx
{
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queue_family = 0;
	//! The device has VK_ANDROID_external_memory_android_hardware_buffer + Y'CbCr
	//! conversion enabled (Review's clips are then imported, not copied).
	bool ahb_import = false;
	//! VK_KHR_external_semaphore_fd with SYNC_FD: a camera frame's acquire fence is
	//! waited on the GPU (import) and its release fence comes from the GPU (export).
	//! Without them: a CPU wait on the acquire fence, a release after completion.
	bool sync_fd_import = false;
	bool sync_fd_export = false;
};

uint32_t
vk_find_memory_type(VkPhysicalDevice phys, uint32_t type_bits, VkMemoryPropertyFlags props);

struct VkBufferMem
{
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	void *mapped = nullptr;
	bool coherent = true; //!< false: vkInvalidateMappedMemoryRanges before reading GPU writes
};

//! A host-visible, coherent, persistently mapped buffer.
bool
vk_create_host_buffer(const VkCtx &c, VkDeviceSize size, VkBufferUsageFlags usage, VkBufferMem *out);
void
vk_destroy_buffer(const VkCtx &c, VkBufferMem *b);

//! A host-visible buffer the GPU writes and the CPU reads: HOST_CACHED memory
//! where the device has it (uncached memory reads at a few tens of MB/s on
//! mobile GPUs), coherent if possible. Call vk_invalidate() before reading.
bool
vk_create_readback_buffer(const VkCtx &c, VkDeviceSize size, VkBufferUsageFlags usage, VkBufferMem *out);
void
vk_invalidate(const VkCtx &c, const VkBufferMem &b);

struct VkImageMem
{
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	uint32_t w = 0, h = 0;
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

//! A device-local 2D image, sampled + transfer dst, with a view.
bool
vk_create_sampled_image(const VkCtx &c, uint32_t w, uint32_t h, VkFormat format, VkImageMem *out);
void
vk_destroy_image(const VkCtx &c, VkImageMem *img);

void
vk_image_barrier(VkCommandBuffer cmd,
                 VkImage image,
                 VkImageLayout from,
                 VkImageLayout to,
                 VkAccessFlags src_access,
                 VkAccessFlags dst_access,
                 VkPipelineStageFlags src_stage,
                 VkPipelineStageFlags dst_stage);

//! Record a staging-buffer -> image copy with the layout transitions around it
//! (ends in SHADER_READ_ONLY_OPTIMAL). @p row_texels = the buffer's row length in texels.
void
vk_record_upload(VkCommandBuffer cmd, VkBuffer src, VkDeviceSize offset, uint32_t row_texels, VkImageMem *img);

VkShaderModule
vk_shader(VkDevice device, const uint32_t *code, size_t size_bytes);

} // namespace dxrcam
