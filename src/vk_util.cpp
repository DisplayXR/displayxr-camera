// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Small Vulkan helpers, see vk_util.h.
 */

#include "vk_util.h"

namespace dxrcam {

uint32_t
vk_find_memory_type(VkPhysicalDevice phys, uint32_t type_bits, VkMemoryPropertyFlags props)
{
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(phys, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
		if ((type_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) {
			return i;
		}
	}
	return UINT32_MAX;
}

bool
vk_create_host_buffer(const VkCtx &c, VkDeviceSize size, VkBufferUsageFlags usage, VkBufferMem *out)
{
	VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	bi.size = size;
	bi.usage = usage;
	bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(c.device, &bi, nullptr, &out->buffer) != VK_SUCCESS) {
		return false;
	}
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(c.device, out->buffer, &req);
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = vk_find_memory_type(c.phys, req.memoryTypeBits,
	                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c.device, &ai, nullptr, &out->memory) != VK_SUCCESS) {
		vk_destroy_buffer(c, out);
		return false;
	}
	vkBindBufferMemory(c.device, out->buffer, out->memory, 0);
	if (vkMapMemory(c.device, out->memory, 0, VK_WHOLE_SIZE, 0, &out->mapped) != VK_SUCCESS) {
		vk_destroy_buffer(c, out);
		return false;
	}
	out->size = size;
	return true;
}

bool
vk_create_readback_buffer(const VkCtx &c, VkDeviceSize size, VkBufferUsageFlags usage, VkBufferMem *out)
{
	VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	bi.size = size;
	bi.usage = usage;
	bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(c.device, &bi, nullptr, &out->buffer) != VK_SUCCESS) {
		return false;
	}
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(c.device, out->buffer, &req);
	const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
	const VkMemoryPropertyFlags prefs[3] = {hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	                                        hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
	                                        hv | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = UINT32_MAX;
	VkMemoryPropertyFlags got = 0;
	for (VkMemoryPropertyFlags p : prefs) {
		ai.memoryTypeIndex = vk_find_memory_type(c.phys, req.memoryTypeBits, p);
		if (ai.memoryTypeIndex != UINT32_MAX) {
			got = p;
			break;
		}
	}
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c.device, &ai, nullptr, &out->memory) != VK_SUCCESS) {
		vk_destroy_buffer(c, out);
		return false;
	}
	vkBindBufferMemory(c.device, out->buffer, out->memory, 0);
	if (vkMapMemory(c.device, out->memory, 0, VK_WHOLE_SIZE, 0, &out->mapped) != VK_SUCCESS) {
		vk_destroy_buffer(c, out);
		return false;
	}
	out->size = size;
	out->coherent = (got & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	return true;
}

void
vk_invalidate(const VkCtx &c, const VkBufferMem &b)
{
	if (b.coherent || b.memory == VK_NULL_HANDLE) {
		return;
	}
	VkMappedMemoryRange r = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
	r.memory = b.memory;
	r.offset = 0;
	r.size = VK_WHOLE_SIZE;
	vkInvalidateMappedMemoryRanges(c.device, 1, &r);
}

void
vk_destroy_buffer(const VkCtx &c, VkBufferMem *b)
{
	if (b->buffer != VK_NULL_HANDLE) {
		vkDestroyBuffer(c.device, b->buffer, nullptr);
	}
	if (b->memory != VK_NULL_HANDLE) {
		vkFreeMemory(c.device, b->memory, nullptr);
	}
	*b = VkBufferMem();
}

bool
vk_create_sampled_image(const VkCtx &c, uint32_t w, uint32_t h, VkFormat format, VkImageMem *out)
{
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = format;
	ii.extent = {w, h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(c.device, &ii, nullptr, &out->image) != VK_SUCCESS) {
		return false;
	}
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(c.device, out->image, &req);
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = vk_find_memory_type(c.phys, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c.device, &ai, nullptr, &out->memory) != VK_SUCCESS) {
		vk_destroy_image(c, out);
		return false;
	}
	vkBindImageMemory(c.device, out->image, out->memory, 0);
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = out->image;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = format;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(c.device, &vi, nullptr, &out->view) != VK_SUCCESS) {
		vk_destroy_image(c, out);
		return false;
	}
	out->w = w;
	out->h = h;
	out->format = format;
	out->layout = VK_IMAGE_LAYOUT_UNDEFINED;
	return true;
}

void
vk_destroy_image(const VkCtx &c, VkImageMem *img)
{
	if (img->view != VK_NULL_HANDLE) {
		vkDestroyImageView(c.device, img->view, nullptr);
	}
	if (img->image != VK_NULL_HANDLE) {
		vkDestroyImage(c.device, img->image, nullptr);
	}
	if (img->memory != VK_NULL_HANDLE) {
		vkFreeMemory(c.device, img->memory, nullptr);
	}
	*img = VkImageMem();
}

void
vk_image_barrier(VkCommandBuffer cmd,
                 VkImage image,
                 VkImageLayout from,
                 VkImageLayout to,
                 VkAccessFlags src_access,
                 VkAccessFlags dst_access,
                 VkPipelineStageFlags src_stage,
                 VkPipelineStageFlags dst_stage)
{
	VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.oldLayout = from;
	b.newLayout = to;
	b.srcAccessMask = src_access;
	b.dstAccessMask = dst_access;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void
vk_record_upload(VkCommandBuffer cmd, VkBuffer src, VkDeviceSize offset, uint32_t row_texels, VkImageMem *img)
{
	// The previous frame's draw may still read the image: wait for fragment reads.
	vk_image_barrier(cmd, img->image, img->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
	                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	                 VK_PIPELINE_STAGE_TRANSFER_BIT);
	VkBufferImageCopy r = {};
	r.bufferOffset = offset;
	r.bufferRowLength = row_texels;
	r.bufferImageHeight = 0;
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent = {img->w, img->h, 1};
	vkCmdCopyBufferToImage(cmd, src, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
	vk_image_barrier(cmd, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
	                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	img->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

VkShaderModule
vk_shader(VkDevice device, const uint32_t *code, size_t size_bytes)
{
	VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	ci.codeSize = size_bytes;
	ci.pCode = code;
	VkShaderModule m = VK_NULL_HANDLE;
	vkCreateShaderModule(device, &ci, nullptr, &m);
	return m;
}

} // namespace dxrcam
