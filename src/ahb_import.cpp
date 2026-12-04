// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#define VK_USE_PLATFORM_ANDROID_KHR
#include "ahb_import.h"

#include <atomic>
#include "gpu_frames.h"
#include "log.h"

#include <android/hardware_buffer.h>
#include <vulkan/vulkan_android.h>

namespace dxrcam {

static_assert(kVkModel709 == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709, "gpu_frames.h model numbers");
static_assert(kVkModel601 == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601, "gpu_frames.h model numbers");
static_assert(kVkModel2020 == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020, "gpu_frames.h model numbers");
static_assert(kVkRangeFull == VK_SAMPLER_YCBCR_RANGE_ITU_FULL, "gpu_frames.h range numbers");
static_assert(kVkRangeNarrow == VK_SAMPLER_YCBCR_RANGE_ITU_NARROW, "gpu_frames.h range numbers");

namespace {
constexpr size_t kMaxCached = 24; // more than any decoder's pool: past it, a new pool (start over)
}

bool
AhbImporter::init(const VkCtx &ctx, DeferredRelease *later, uint32_t retire_frames)
{
	ctx_ = ctx;
	later_ = later;
	retire_frames_ = retire_frames;
	ready_ = false;
	if (!ctx.ahb_import || ctx.device == VK_NULL_HANDLE) {
		return false;
	}
	get_props_ = (void *)vkGetDeviceProcAddr(ctx.device, "vkGetAndroidHardwareBufferPropertiesANDROID");
	create_conv_ = (void *)vkGetDeviceProcAddr(ctx.device, "vkCreateSamplerYcbcrConversion");
	destroy_conv_ = (void *)vkGetDeviceProcAddr(ctx.device, "vkDestroySamplerYcbcrConversion");
	if (create_conv_ == nullptr) {
		create_conv_ = (void *)vkGetDeviceProcAddr(ctx.device, "vkCreateSamplerYcbcrConversionKHR");
		destroy_conv_ = (void *)vkGetDeviceProcAddr(ctx.device, "vkDestroySamplerYcbcrConversionKHR");
	}
	ready_ = get_props_ != nullptr && create_conv_ != nullptr && destroy_conv_ != nullptr;
	return ready_;
}

void
AhbImporter::clear()
{
	for (auto &kv : cache_) {
		Entry &e = kv.second;
		vkDestroyImageView(ctx_.device, e.im.view, nullptr);
		vkDestroyImage(ctx_.device, e.im.image, nullptr);
		vkFreeMemory(ctx_.device, e.mem, nullptr);
		AHardwareBuffer_release(e.buffer);
	}
	cache_.clear();
}

void
AhbImporter::retire_all()
{
	if (later_ == nullptr) {
		clear();
		return;
	}
	const VkDevice d = ctx_.device;
	for (auto &kv : cache_) {
		const Entry e = kv.second;
		later_->retire(
		    [d, e] {
			    vkDestroyImageView(d, e.im.view, nullptr);
			    vkDestroyImage(d, e.im.image, nullptr);
			    vkFreeMemory(d, e.mem, nullptr);
			    AHardwareBuffer_release(e.buffer);
		    },
		    retire_frames_);
	}
	cache_.clear();
}

void
AhbImporter::destroy()
{
	if (ctx_.device == VK_NULL_HANDLE) {
		return;
	}
	clear();
	if (sampler_ != VK_NULL_HANDLE) {
		vkDestroySampler(ctx_.device, sampler_, nullptr);
	}
	if (conv_ != VK_NULL_HANDLE) {
		((PFN_vkDestroySamplerYcbcrConversion)destroy_conv_)(ctx_.device, conv_, nullptr);
	}
	sampler_ = VK_NULL_HANDLE;
	conv_ = VK_NULL_HANDLE;
	external_format_ = 0;
	format_ = VK_FORMAT_UNDEFINED;
	ready_ = false;
}

bool
AhbImporter::make_conversion(uint64_t external_format,
                             VkFormat format,
                             VkFormatFeatureFlags features,
                             uint32_t model,
                             uint32_t range,
                             const char *colour_why)
{
	if (conv_ != VK_NULL_HANDLE && external_format == external_format_ && format == format_ && model == model_ &&
	    range == range_) {
		return true;
	}
	// A new format: the old images, sampler and conversion go once the frames
	// in flight (which may sample them) completed. The pipeline built on the old
	// sampler is retired by the renderer when it sees the new generation.
	retire_all();
	{
		const VkDevice d = ctx_.device;
		const VkSampler s = sampler_;
		const VkSamplerYcbcrConversion c = conv_;
		auto destroy_conv = (PFN_vkDestroySamplerYcbcrConversion)destroy_conv_;
		auto release = [d, s, c, destroy_conv] {
			if (s != VK_NULL_HANDLE) {
				vkDestroySampler(d, s, nullptr);
			}
			if (c != VK_NULL_HANDLE) {
				destroy_conv(d, c, nullptr);
			}
		};
		if (later_ != nullptr) {
			// One frame later than the pipeline that holds it immutably.
			later_->retire(release, retire_frames_ + 1);
		} else {
			release();
		}
		sampler_ = VK_NULL_HANDLE;
		conv_ = VK_NULL_HANDLE;
	}
	const bool linear = (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_YCBCR_CONVERSION_LINEAR_FILTER_BIT) != 0;
	const VkFilter filter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	VkExternalFormatANDROID ef = {VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID};
	ef.externalFormat = format == VK_FORMAT_UNDEFINED ? external_format : 0;
	VkSamplerYcbcrConversionCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO};
	ci.pNext = &ef;
	ci.format = format;
	ci.ycbcrModel = (VkSamplerYcbcrModelConversion)model;
	ci.ycbcrRange = (VkSamplerYcbcrRange)range;
	ci.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
	                 VK_COMPONENT_SWIZZLE_IDENTITY};
	ci.xChromaOffset = (features & VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT) && !(features & VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT)
	                       ? VK_CHROMA_LOCATION_COSITED_EVEN
	                       : VK_CHROMA_LOCATION_MIDPOINT;
	ci.yChromaOffset = ci.xChromaOffset;
	ci.chromaFilter = filter;
	ci.forceExplicitReconstruction = VK_FALSE;
	if (((PFN_vkCreateSamplerYcbcrConversion)create_conv_)(ctx_.device, &ci, nullptr, &conv_) != VK_SUCCESS) {
		LOGW("%s: no Y'CbCr conversion for the buffers (external format 0x%llx, format %d)", label_,
		     (unsigned long long)external_format, (int)format);
		conv_ = VK_NULL_HANDLE;
		return false;
	}
	VkSamplerYcbcrConversionInfo cinfo = {VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO};
	cinfo.conversion = conv_;
	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.pNext = &cinfo;
	si.magFilter = si.minFilter = filter;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (vkCreateSampler(ctx_.device, &si, nullptr, &sampler_) != VK_SUCCESS) {
		sampler_ = VK_NULL_HANDLE;
		return false;
	}
	external_format_ = external_format;
	format_ = format;
	model_ = model;
	range_ = range;
	// Unique across importers (Review's clips, the camera's frames): the
	// renderer keys its one external pipeline on this number alone.
	static std::atomic<uint64_t> next_generation{0};
	generation_ = ++next_generation;
	LOGW("%s: frames imported as hardware buffers (external format 0x%llx, format %d, %s chroma filter, "
	     "Y'CbCr %s %s range: %s)",
	     label_, (unsigned long long)external_format, (int)format, linear ? "linear" : "nearest",
	     model == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709    ? "BT.709"
	     : model == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601  ? "BT.601"
	     : model == VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020 ? "BT.2020"
	                                                             : "other",
	     range == VK_SAMPLER_YCBCR_RANGE_ITU_FULL ? "full" : "narrow", colour_why);
	return true;
}

bool
AhbImporter::import(AHardwareBuffer *buffer, uint64_t key, Imported *out, VkSampler *sampler, uint64_t *generation)
{
	if (!ready_ || buffer == nullptr) {
		return false;
	}
	auto it = cache_.find(key);
	if (it != cache_.end() && it->second.buffer == buffer &&
	    (!stated_ || (xr_model_ == seen_model_ && xr_range_ == seen_range_))) {
		*out = it->second.im;
		*sampler = sampler_;
		*generation = generation_;
		return true;
	}
	VkAndroidHardwareBufferFormatPropertiesANDROID fp = {
	    VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
	VkAndroidHardwareBufferPropertiesANDROID props = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
	props.pNext = &fp;
	if (((PFN_vkGetAndroidHardwareBufferPropertiesANDROID)get_props_)(ctx_.device, buffer, &props) != VK_SUCCESS ||
	    props.memoryTypeBits == 0) {
		return false;
	}
	// Colour: Review's clips are BT.709 limited range (FORMAT.md §3.1); camera
	// frames what the runtime states, else the driver's suggestion (spec §5.10.2).
	uint32_t model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709, range = VK_SAMPLER_YCBCR_RANGE_ITU_NARROW;
	const char *colour_why = "the clip format's (FORMAT.md 3.1)";
	if (stated_) {
		const YcbcrChoice c =
		    choose_ycbcr(xr_model_, xr_range_, (uint32_t)fp.suggestedYcbcrModel, (uint32_t)fp.suggestedYcbcrRange);
		model = c.model;
		range = c.range;
		colour_why = c.stated ? "as the runtime states it" : "the driver's suggestion (the runtime states none)";
		seen_model_ = xr_model_;
		seen_range_ = xr_range_;
	}
	if (!make_conversion(fp.externalFormat, fp.format, fp.formatFeatures, model, range, colour_why)) {
		return false;
	}
	it = cache_.find(key); // a new conversion retired the whole cache
	if (it != cache_.end()) {
		// Another buffer under this key (or the colour changed): its image goes once unused.
		const Entry old = it->second;
		cache_.erase(it);
		const VkDevice d = ctx_.device;
		auto drop = [d, old] {
			vkDestroyImageView(d, old.im.view, nullptr);
			vkDestroyImage(d, old.im.image, nullptr);
			vkFreeMemory(d, old.mem, nullptr);
			AHardwareBuffer_release(old.buffer);
		};
		if (later_ != nullptr) {
			later_->retire(drop, retire_frames_);
		} else {
			drop();
		}
	}
	if (cache_.size() >= kMaxCached) {
		retire_all(); // a new buffer pool: the old one's images go once unused
	}
	AHardwareBuffer_Desc desc = {};
	AHardwareBuffer_describe(buffer, &desc);

	Entry e;
	VkExternalFormatANDROID ef = {VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID};
	ef.externalFormat = format_ == VK_FORMAT_UNDEFINED ? external_format_ : 0;
	VkExternalMemoryImageCreateInfo emi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
	emi.pNext = &ef;
	emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.pNext = &emi;
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = format_;
	ii.extent = {desc.width, desc.height, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(ctx_.device, &ii, nullptr, &e.im.image) != VK_SUCCESS) {
		return false;
	}
	VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
	imp.buffer = buffer;
	VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
	ded.pNext = &imp;
	ded.image = e.im.image;
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.pNext = &ded;
	ai.allocationSize = props.allocationSize;
	ai.memoryTypeIndex = (uint32_t)__builtin_ctz(props.memoryTypeBits);
	if (vkAllocateMemory(ctx_.device, &ai, nullptr, &e.mem) != VK_SUCCESS ||
	    vkBindImageMemory(ctx_.device, e.im.image, e.mem, 0) != VK_SUCCESS) {
		if (e.mem != VK_NULL_HANDLE) {
			vkFreeMemory(ctx_.device, e.mem, nullptr);
		}
		vkDestroyImage(ctx_.device, e.im.image, nullptr);
		return false;
	}
	VkSamplerYcbcrConversionInfo cinfo = {VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO};
	cinfo.conversion = conv_;
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.pNext = &cinfo;
	vi.image = e.im.image;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = format_;
	vi.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
	                 VK_COMPONENT_SWIZZLE_IDENTITY};
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(ctx_.device, &vi, nullptr, &e.im.view) != VK_SUCCESS) {
		vkFreeMemory(ctx_.device, e.mem, nullptr);
		vkDestroyImage(ctx_.device, e.im.image, nullptr);
		return false;
	}
	e.im.w = desc.width;
	e.im.h = desc.height;
	AHardwareBuffer_acquire(buffer);
	e.buffer = buffer;
	cache_[key] = e;
	*out = e.im;
	*sampler = sampler_;
	*generation = generation_;
	return true;
}

void
AhbImporter::acquire(VkCommandBuffer cmd, VkImage image) const
{
	// The decoder wrote it outside Vulkan: take it from the foreign queue. Its
	// layout there is not one of ours; GENERAL keeps the contents (UNDEFINED
	// would allow the driver to drop them, compressed metadata included).
	VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.srcAccessMask = 0;
	b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
	b.dstQueueFamilyIndex = ctx_.queue_family;
	b.image = image;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
	                     0, nullptr, 1, &b);
}

void
AhbImporter::release(VkCommandBuffer cmd, VkImage image) const
{
	VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
	b.dstAccessMask = 0;
	b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	b.newLayout = VK_IMAGE_LAYOUT_GENERAL; // the layout the next acquire starts from
	b.srcQueueFamilyIndex = ctx_.queue_family;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
	b.image = image;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
	                     nullptr, 0, nullptr, 1, &b);
}

} // namespace dxrcam
