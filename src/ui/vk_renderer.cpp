// camui Vulkan backend. One pipeline, one instanced quad per Prim.
#include "camui/vk_renderer.h"

#include "shaders/ui_spv.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace camui {

namespace {
constexpr uint32_t kMaxSets = 64;
}

uint32_t VkRenderer::memory_type(uint32_t bits, VkMemoryPropertyFlags props) const
{
	for (uint32_t i = 0; i < mem_props_.memoryTypeCount; i++)
		if ((bits & (1u << i)) && (mem_props_.memoryTypes[i].propertyFlags & props) == props) return i;
	return UINT32_MAX;
}

bool VkRenderer::make_buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage)
{
	free_buffer(b);
	VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	bi.size = size;
	bi.usage = usage;
	bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(cfg_.device, &bi, nullptr, &b.buf) != VK_SUCCESS) return false;
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(cfg_.device, b.buf, &req);
	VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex =
	    memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(cfg_.device, &ai, nullptr, &b.mem) != VK_SUCCESS)
		return false;
	vkBindBufferMemory(cfg_.device, b.buf, b.mem, 0);
	vkMapMemory(cfg_.device, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map);
	b.size = size;
	return true;
}

void VkRenderer::free_buffer(Buffer &b)
{
	if (!cfg_.device) return;
	if (b.mem) {
		vkUnmapMemory(cfg_.device, b.mem);
		vkFreeMemory(cfg_.device, b.mem, nullptr);
	}
	if (b.buf) vkDestroyBuffer(cfg_.device, b.buf, nullptr);
	b = Buffer{};
}

bool VkRenderer::init(const Config &cfg)
{
	destroy();
	cfg_ = cfg;
	if (!cfg_.frames_in_flight) cfg_.frames_in_flight = 1;
	vkGetPhysicalDeviceMemoryProperties(cfg_.physical_device, &mem_props_);
	VkDevice dev = cfg_.device;

	VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	si.maxLod = 0;
	if (vkCreateSampler(dev, &si, nullptr, &sampler_) != VK_SUCCESS) return false;

	VkDescriptorSetLayoutBinding b[2] = {};
	for (uint32_t i = 0; i < 2; i++) {
		b[i].binding = i;
		b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		b[i].descriptorCount = 1;
		b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	li.bindingCount = 2;
	li.pBindings = b;
	if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;

	VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxSets * 2};
	VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pi.maxSets = kMaxSets;
	pi.poolSizeCount = 1;
	pi.pPoolSizes = &ps;
	if (vkCreateDescriptorPool(dev, &pi, nullptr, &pool_) != VK_SUCCESS) return false;

	VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) * 2};
	VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &set_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pc;
	if (vkCreatePipelineLayout(dev, &pli, nullptr, &layout_) != VK_SUCCESS) return false;

	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	mi.codeSize = sizeof camui_ui_vert;
	mi.pCode = camui_ui_vert;
	vkCreateShaderModule(dev, &mi, nullptr, &vs);
	mi.codeSize = sizeof camui_ui_frag;
	mi.pCode = camui_ui_frag;
	vkCreateShaderModule(dev, &mi, nullptr, &fs);

	VkPipelineShaderStageCreateInfo st[2] = {};
	st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	st[0].module = vs;
	st[0].pName = "main";
	st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	st[1].module = fs;
	st[1].pName = "main";

	VkVertexInputBindingDescription vb{0, sizeof(Prim), VK_VERTEX_INPUT_RATE_INSTANCE};
	VkVertexInputAttributeDescription va[7];
	const uint32_t offs[7] = {offsetof(Prim, quad),   offsetof(Prim, shape),  offsetof(Prim, radii), offsetof(Prim, fill),
	                          offsetof(Prim, stroke), offsetof(Prim, params), offsetof(Prim, uv)};
	for (uint32_t i = 0; i < 7; i++) va[i] = {i, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offs[i]};
	VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	vi.vertexBindingDescriptionCount = 1;
	vi.pVertexBindingDescriptions = &vb;
	vi.vertexAttributeDescriptionCount = 7;
	vi.pVertexAttributeDescriptions = va;

	VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	vps.viewportCount = 1;
	vps.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = cfg_.samples;
	VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	VkPipelineColorBlendAttachmentState ba{};
	ba.blendEnable = VK_TRUE;
	ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	ba.colorBlendOp = VK_BLEND_OP_ADD;
	ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	ba.alphaBlendOp = VK_BLEND_OP_ADD;
	ba.colorWriteMask = 0xF;
	VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cb.attachmentCount = 1;
	cb.pAttachments = &ba;
	VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
	VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	dy.dynamicStateCount = 2;
	dy.pDynamicStates = dyn;

	VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	gp.stageCount = 2;
	gp.pStages = st;
	gp.pVertexInputState = &vi;
	gp.pInputAssemblyState = &ia;
	gp.pViewportState = &vps;
	gp.pRasterizationState = &rs;
	gp.pMultisampleState = &ms;
	gp.pDepthStencilState = &ds;
	gp.pColorBlendState = &cb;
	gp.pDynamicState = &dy;
	gp.layout = layout_;
	gp.renderPass = cfg_.render_pass;
	gp.subpass = cfg_.subpass;
	VkResult r = vkCreateGraphicsPipelines(dev, cfg_.pipeline_cache, 1, &gp, nullptr, &pipeline_);
	vkDestroyShaderModule(dev, vs, nullptr);
	vkDestroyShaderModule(dev, fs, nullptr);
	if (r != VK_SUCCESS) return false;

	frames_.resize(cfg_.frames_in_flight);
	slots_.resize(kSlotUser + 8);
	return true;
}

void VkRenderer::destroy()
{
	if (!cfg_.device) return;
	VkDevice dev = cfg_.device;
	for (Frame &f : frames_) {
		free_buffer(f.instances);
		free_buffer(f.staging);
	}
	frames_.clear();
	slots_.clear();
	if (pipeline_) vkDestroyPipeline(dev, pipeline_, nullptr);
	if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
	if (pool_) vkDestroyDescriptorPool(dev, pool_, nullptr);
	if (set_layout_) vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
	if (sampler_) vkDestroySampler(dev, sampler_, nullptr);
	if (atlas_view_) vkDestroyImageView(dev, atlas_view_, nullptr);
	if (atlas_) vkDestroyImage(dev, atlas_, nullptr);
	if (atlas_mem_) vkFreeMemory(dev, atlas_mem_, nullptr);
	pipeline_ = VK_NULL_HANDLE;
	layout_ = VK_NULL_HANDLE;
	pool_ = VK_NULL_HANDLE;
	set_layout_ = VK_NULL_HANDLE;
	sampler_ = VK_NULL_HANDLE;
	atlas_view_ = VK_NULL_HANDLE;
	atlas_ = VK_NULL_HANDLE;
	atlas_mem_ = VK_NULL_HANDLE;
	atlas_size_ = 0;
	atlas_ready_ = false;
	cfg_ = Config{};
}

bool VkRenderer::make_atlas(int size)
{
	VkDevice dev = cfg_.device;
	VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = VK_FORMAT_R8_UNORM;
	ii.extent = {(uint32_t)size, (uint32_t)size, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(dev, &ii, nullptr, &atlas_) != VK_SUCCESS) return false;
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(dev, atlas_, &req);
	VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &ai, nullptr, &atlas_mem_) != VK_SUCCESS) return false;
	vkBindImageMemory(dev, atlas_, atlas_mem_, 0);
	VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = atlas_;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = VK_FORMAT_R8_UNORM;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(dev, &vi, nullptr, &atlas_view_) != VK_SUCCESS) return false;
	atlas_size_ = size;
	atlas_ready_ = false;
	for (Slot &s : slots_) s.dirty = true;
	return true;
}

bool VkRenderer::set_image(uint32_t slot, VkImageView view, VkImageLayout layout)
{
	if (slot == kSlotAtlas) return false;
	if (slot >= slots_.size()) slots_.resize(slot + 1);
	Slot &s = slots_[slot];
	if (s.view == view && s.layout == layout) return true;
	s.view = view;
	s.layout = layout;
	s.dirty = true;
	return true;
}

VkDescriptorSet VkRenderer::descriptor_for(uint32_t slot)
{
	if (slot >= slots_.size()) slot = kSlotAtlas;
	Slot &s = slots_[slot];
	if (!s.dirty && s.set) return s.set;
	// A fresh set per change: the old one may still be read by a frame in
	// flight. Sets are recycled when the pool runs out (rare: one per image
	// change).
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	ai.descriptorPool = pool_;
	ai.descriptorSetCount = 1;
	ai.pSetLayouts = &set_layout_;
	if (vkAllocateDescriptorSets(cfg_.device, &ai, &set) != VK_SUCCESS) {
		vkResetDescriptorPool(cfg_.device, pool_, 0);  // only safe when idle; see README
		for (Slot &o : slots_) {
			o.set = VK_NULL_HANDLE;
			o.dirty = true;
		}
		if (vkAllocateDescriptorSets(cfg_.device, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
	}
	VkDescriptorImageInfo ii[2];
	ii[0] = {sampler_, atlas_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	bool host = slot != kSlotAtlas && s.view;
	ii[1] = {sampler_, host ? s.view : atlas_view_,
	         host ? s.layout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	VkWriteDescriptorSet w[2] = {};
	for (uint32_t i = 0; i < 2; i++) {
		w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w[i].dstSet = set;
		w[i].dstBinding = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		w[i].pImageInfo = &ii[i];
	}
	vkUpdateDescriptorSets(cfg_.device, 2, w, 0, nullptr);
	s.set = set;
	s.dirty = false;
	return set;
}

bool VkRenderer::prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, Ui &ui)
{
	bool ok = prepare(cmd, frame_slot, dl, ui.atlas());
	ui.clear_atlas_dirty();
	return ok;
}

bool VkRenderer::prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, const AtlasView &atlas)
{
	if (!pipeline_ || frame_slot >= frames_.size()) return false;
	Frame &f = frames_[frame_slot];

	// Atlas: (re)create at the UI's size, then upload the dirty rows.
	if (atlas.size && atlas.size != atlas_size_) {
		if (atlas_view_) vkDestroyImageView(cfg_.device, atlas_view_, nullptr);
		if (atlas_) vkDestroyImage(cfg_.device, atlas_, nullptr);
		if (atlas_mem_) vkFreeMemory(cfg_.device, atlas_mem_, nullptr);
		atlas_view_ = VK_NULL_HANDLE;
		atlas_ = VK_NULL_HANDLE;
		atlas_mem_ = VK_NULL_HANDLE;
		if (!make_atlas(atlas.size)) return false;
	}
	int y0 = atlas.dirty_y0, y1 = atlas.dirty_y1;
	if (!atlas_ready_ || atlas.generation != atlas_gen_) {
		y0 = 0;
		y1 = atlas.size;
	}
	if (y1 > y0 && atlas.pixels) {
		VkDeviceSize bytes = (VkDeviceSize)(y1 - y0) * (VkDeviceSize)atlas.size;
		if (f.staging.size < bytes &&
		    !make_buffer(f.staging, (VkDeviceSize)atlas.size * atlas.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
			return false;
		std::memcpy(f.staging.map, atlas.pixels + (size_t)y0 * atlas.size, (size_t)bytes);
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.srcAccessMask = atlas_ready_ ? VK_ACCESS_SHADER_READ_BIT : 0;
		b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.oldLayout = atlas_ready_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = atlas_;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy c{};
		c.bufferRowLength = (uint32_t)atlas.size;
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageOffset = {0, y0, 0};
		c.imageExtent = {(uint32_t)atlas.size, (uint32_t)(y1 - y0), 1};
		vkCmdCopyBufferToImage(cmd, f.staging.buf, atlas_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
		                     nullptr, 1, &b);
		atlas_ready_ = true;
		atlas_gen_ = atlas.generation;
	}

	// Instances + runs of equal image slot.
	VkDeviceSize need = sizeof(Prim) * std::max<size_t>(1, dl.prims.size());
	if (f.instances.size < need && !make_buffer(f.instances, need * 2, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) return false;
	if (!dl.prims.empty()) std::memcpy(f.instances.map, dl.prims.data(), sizeof(Prim) * dl.prims.size());
	f.count = (uint32_t)dl.prims.size();
	f.width = (float)dl.width;
	f.height = (float)dl.height;
	f.runs.clear();
	for (const Prim &p : dl.prims) {
		uint32_t slot = (PrimKind)(uint32_t)(p.params[1] + 0.5f) == PrimKind::Image ? p.image : kSlotAtlas;
		if (!f.runs.empty() && f.runs.back().first == slot)
			f.runs.back().second++;
		else
			f.runs.push_back({slot, 1});
	}
	return true;
}

void VkRenderer::draw(VkCommandBuffer cmd, uint32_t frame_slot, const VkRect2D &target)
{
	if (!pipeline_ || frame_slot >= frames_.size() || !atlas_ready_) return;
	Frame &f = frames_[frame_slot];
	if (!f.count) return;
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
	VkViewport vp{(float)target.offset.x, (float)target.offset.y, (float)target.extent.width,
	              (float)target.extent.height, 0.0f, 1.0f};
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &target);
	float pc[2] = {f.width, f.height};
	vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
	VkDeviceSize off = 0;
	vkCmdBindVertexBuffers(cmd, 0, 1, &f.instances.buf, &off);
	uint32_t first = 0;
	VkDescriptorSet bound = VK_NULL_HANDLE;
	for (const auto &run : f.runs) {
		VkDescriptorSet set = descriptor_for(run.first);
		if (set && set != bound) {
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
			bound = set;
		}
		if (set) vkCmdDraw(cmd, 4, run.second, 0, first);
		first += run.second;
	}
}

}  // namespace camui
