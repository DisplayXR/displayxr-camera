// camui Vulkan backend. One pipeline, one instanced quad per Prim.
//
// Lifetime rules (see vk_renderer.h for the host contract):
//  * Descriptor sets: allocated once, kMaxSlots per frame slot, never freed
//    or reset. A frame slot's sets are UPDATED in its own prepare(), when the
//    binding they hold is out of date — the previous submission using them
//    has completed by then, and nothing recorded later in the same command
//    buffer uses the old contents.
//  * Objects the renderer replaces (the atlas image on a size change, the
//    pipeline on set_render_pass) go to a retire list and are destroyed
//    after every frame slot has been prepared again.
//  * The atlas is uploaded by dirty row band through a per-slot staging
//    buffer sized to the band, not to the atlas.
#include "camui/vk_renderer.h"

#include "shaders/ui_spv.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace camui {

namespace {
struct PushConstants {
	float width, height;
	uint32_t target_srgb;
	uint32_t image_srgb;
};
}  // namespace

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
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(cfg_.device, &ai, nullptr, &b.mem) != VK_SUCCESS) {
		free_buffer(b);
		return false;
	}
	vkBindBufferMemory(cfg_.device, b.buf, b.mem, 0);
	vkMapMemory(cfg_.device, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map);
	b.size = size;
	return true;
}

void VkRenderer::free_buffer(Buffer &b)
{
	if (!cfg_.device) return;
	if (b.mem) {
		if (b.map) vkUnmapMemory(cfg_.device, b.mem);
		vkFreeMemory(cfg_.device, b.mem, nullptr);
	}
	if (b.buf) vkDestroyBuffer(cfg_.device, b.buf, nullptr);
	b = Buffer{};
}

bool VkRenderer::make_pipeline()
{
	VkDevice dev = cfg_.device;
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	mi.codeSize = sizeof camui_ui_vert;
	mi.pCode = camui_ui_vert;
	if (vkCreateShaderModule(dev, &mi, nullptr, &vs) != VK_SUCCESS) return false;
	mi.codeSize = sizeof camui_ui_frag;
	mi.pCode = camui_ui_frag;
	if (vkCreateShaderModule(dev, &mi, nullptr, &fs) != VK_SUCCESS) {
		vkDestroyShaderModule(dev, vs, nullptr);
		return false;
	}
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
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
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
	std::vector<VkPipelineColorBlendAttachmentState> ba(cfg_.color_attachment_count);
	for (auto &b : ba) b = VkPipelineColorBlendAttachmentState{};  // others: write mask 0
	ba[0].blendEnable = VK_TRUE;
	ba[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	ba[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	ba[0].colorBlendOp = VK_BLEND_OP_ADD;
	ba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	ba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	ba[0].alphaBlendOp = VK_BLEND_OP_ADD;
	ba[0].colorWriteMask = 0xF;
	VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cb.attachmentCount = cfg_.color_attachment_count;
	cb.pAttachments = ba.data();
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
	VkPipeline pl = VK_NULL_HANDLE;
	VkResult r = vkCreateGraphicsPipelines(dev, cfg_.pipeline_cache, 1, &gp, nullptr, &pl);
	vkDestroyShaderModule(dev, vs, nullptr);
	vkDestroyShaderModule(dev, fs, nullptr);
	if (r != VK_SUCCESS) return false;
	if (pipeline_) {
		Retired old;
		old.pipeline = pipeline_;
		retire(old);
	}
	pipeline_ = pl;
	return true;
}

static bool valid_samples(VkSampleCountFlagBits s)
{
	return s == VK_SAMPLE_COUNT_1_BIT || s == VK_SAMPLE_COUNT_2_BIT || s == VK_SAMPLE_COUNT_4_BIT ||
	       s == VK_SAMPLE_COUNT_8_BIT || s == VK_SAMPLE_COUNT_16_BIT;
}

bool VkRenderer::init(const Config &cfg)
{
	destroy();
	if (!cfg.physical_device || !cfg.device || !cfg.render_pass) return false;
	if (cfg.frames_in_flight < 1 || cfg.frames_in_flight > kMaxFramesInFlight) return false;
	if (cfg.color_attachment_count < 1 || !valid_samples(cfg.samples)) return false;
	cfg_ = cfg;
	vkGetPhysicalDeviceMemoryProperties(cfg_.physical_device, &mem_props_);
	VkDevice dev = cfg_.device;

	VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	si.maxLod = 0;
	if (vkCreateSampler(dev, &si, nullptr, &sampler_) != VK_SUCCESS) return fail_init();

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
	if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &set_layout_) != VK_SUCCESS) return fail_init();

	uint32_t sets = cfg_.frames_in_flight * kMaxSlots;
	VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * 2};
	VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	pi.maxSets = sets;
	pi.poolSizeCount = 1;
	pi.pPoolSizes = &ps;
	if (vkCreateDescriptorPool(dev, &pi, nullptr, &pool_) != VK_SUCCESS) return fail_init();

	VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
	VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &set_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pc;
	if (vkCreatePipelineLayout(dev, &pli, nullptr, &layout_) != VK_SUCCESS) return fail_init();
	if (!make_pipeline()) return fail_init();

	frames_.resize(cfg_.frames_in_flight);
	for (Frame &f : frames_) {
		VkDescriptorSetLayout layouts[kMaxSlots];
		for (auto &l : layouts) l = set_layout_;
		VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = pool_;
		ai.descriptorSetCount = kMaxSlots;
		ai.pSetLayouts = layouts;
		if (vkAllocateDescriptorSets(dev, &ai, f.sets) != VK_SUCCESS) return fail_init();
	}
	return true;
}

bool VkRenderer::fail_init()
{
	destroy();
	return false;
}

bool VkRenderer::set_render_pass(VkRenderPass render_pass, uint32_t subpass, uint32_t color_attachment_count,
                                 VkSampleCountFlagBits samples, bool target_srgb)
{
	if (!cfg_.device || !render_pass || color_attachment_count < 1 || !valid_samples(samples)) return false;
	Config old = cfg_;
	cfg_.render_pass = render_pass;
	cfg_.subpass = subpass;
	cfg_.color_attachment_count = color_attachment_count;
	cfg_.samples = samples;
	cfg_.target_srgb = target_srgb;
	if (!make_pipeline()) {
		cfg_ = old;
		return false;
	}
	return true;
}

void VkRenderer::retire(const Retired &r)
{
	Retired x = r;
	x.prepares_left = cfg_.frames_in_flight + 1;
	retired_.push_back(x);
}

void VkRenderer::collect()
{
	VkDevice dev = cfg_.device;
	for (size_t i = 0; i < retired_.size();) {
		Retired &r = retired_[i];
		if (--r.prepares_left > 0) {
			i++;
			continue;
		}
		if (r.pipeline) vkDestroyPipeline(dev, r.pipeline, nullptr);
		if (r.view) vkDestroyImageView(dev, r.view, nullptr);
		if (r.image) vkDestroyImage(dev, r.image, nullptr);
		if (r.mem) vkFreeMemory(dev, r.mem, nullptr);
		retired_.erase(retired_.begin() + (long)i);
	}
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
	for (Retired &r : retired_) {
		r.prepares_left = 1;
	}
	collect();
	if (pipeline_) vkDestroyPipeline(dev, pipeline_, nullptr);
	if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
	if (pool_) vkDestroyDescriptorPool(dev, pool_, nullptr);  // frees every set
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
	for (Slot &s : slots_) s = Slot{};
	cfg_ = Config{};
}

bool VkRenderer::make_atlas(int size)
{
	VkDevice dev = cfg_.device;
	VkImage img = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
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
	if (vkCreateImage(dev, &ii, nullptr, &img) != VK_SUCCESS) return false;
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(dev, img, &req);
	VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &ai, nullptr, &mem) != VK_SUCCESS) {
		vkDestroyImage(dev, img, nullptr);
		return false;
	}
	vkBindImageMemory(dev, img, mem, 0);
	VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = img;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = VK_FORMAT_R8_UNORM;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(dev, &vi, nullptr, &view) != VK_SUCCESS) {
		vkDestroyImage(dev, img, nullptr);
		vkFreeMemory(dev, mem, nullptr);
		return false;
	}
	if (atlas_) {
		// Frames in flight may still sample the old atlas: destroy it later.
		Retired old;
		old.image = atlas_;
		old.view = atlas_view_;
		old.mem = atlas_mem_;
		retire(old);
	}
	atlas_ = img;
	atlas_mem_ = mem;
	atlas_view_ = view;
	atlas_size_ = size;
	atlas_ready_ = false;
	atlas_version_++;
	return true;
}

bool VkRenderer::set_image(uint32_t slot, VkImageView view, VkImageLayout layout, bool srgb_view)
{
	if (slot == kSlotAtlas || slot >= kMaxSlots) return false;
	Slot &s = slots_[slot];
	if (s.view == view && s.layout == layout && s.srgb == srgb_view) return true;
	s.view = view;
	s.layout = layout;
	s.srgb = srgb_view;
	s.version++;
	return true;
}

bool VkRenderer::prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, Ui &ui)
{
	bool ok = prepare(cmd, frame_slot, dl, ui.atlas());
	if (ok) ui.clear_atlas_dirty();  // a failed upload is retried next frame
	return ok;
}

bool VkRenderer::prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, const AtlasView &atlas)
{
	if (!pipeline_ || frame_slot >= frames_.size()) return false;
	collect();
	Frame &f = frames_[frame_slot];

	// Atlas: (re)create at the UI's size, then upload the dirty row band.
	if (atlas.size && atlas.size != atlas_size_ && !make_atlas(atlas.size)) return false;
	int used = std::min(atlas.size, std::max(0, atlas.used_rows));
	int y0 = atlas.dirty_y0, y1 = std::min(atlas.dirty_y1, used);
	if (!atlas_ready_ || atlas.generation != atlas_gen_) {
		y0 = 0;
		y1 = used;
	}
	if (atlas.pixels && atlas_) {
		if (y1 > y0) {
			VkDeviceSize bytes = (VkDeviceSize)(y1 - y0) * (VkDeviceSize)atlas.size;
			if (f.staging.size < bytes &&
			    !make_buffer(f.staging, std::max<VkDeviceSize>(bytes, 64 * 1024), VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
				return false;
			std::memcpy(f.staging.map, atlas.pixels + (size_t)y0 * atlas.size, (size_t)bytes);
		}
		if (y1 > y0 || !atlas_ready_) {
			VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			b.srcAccessMask = atlas_ready_ ? VK_ACCESS_SHADER_READ_BIT : 0;
			b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			b.oldLayout = atlas_ready_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
			b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.image = atlas_;
			b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			vkCmdPipelineBarrier(cmd,
			                     atlas_ready_ ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
			if (y1 > y0) {
				VkBufferImageCopy c{};
				c.bufferRowLength = (uint32_t)atlas.size;
				c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
				c.imageOffset = {0, y0, 0};
				c.imageExtent = {(uint32_t)atlas.size, (uint32_t)(y1 - y0), 1};
				vkCmdCopyBufferToImage(cmd, f.staging.buf, atlas_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
			}
			b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
			                     nullptr, 0, nullptr, 1, &b);
			atlas_ready_ = true;
			atlas_gen_ = atlas.generation;
		}
	}

	// This frame slot's descriptor sets: refresh those whose binding moved.
	for (uint32_t s = 0; s < kMaxSlots; s++) {
		const Slot &sl = slots_[s];
		bool host = s != kSlotAtlas;
		uint64_t version = (sl.version << 24) ^ atlas_version_;
		f.slot_bound[s] = !host || sl.view != VK_NULL_HANDLE;
		f.slot_srgb[s] = host && sl.srgb;
		if (f.set_version[s] == version || !atlas_view_) continue;
		VkDescriptorImageInfo ii[2];
		ii[0] = {sampler_, atlas_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		ii[1] = host && sl.view ? VkDescriptorImageInfo{sampler_, sl.view, sl.layout}
		                        : VkDescriptorImageInfo{sampler_, atlas_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		VkWriteDescriptorSet w[2] = {};
		for (uint32_t i = 0; i < 2; i++) {
			w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w[i].dstSet = f.sets[s];
			w[i].dstBinding = i;
			w[i].descriptorCount = 1;
			w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w[i].pImageInfo = &ii[i];
		}
		vkUpdateDescriptorSets(cfg_.device, 2, w, 0, nullptr);
		f.set_version[s] = version;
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
		bool image = (PrimKind)(uint32_t)(p.params[1] + 0.5f) == PrimKind::Image;
		// an image prim naming the atlas slot or no slot is never drawn
		uint32_t slot = !image ? kSlotAtlas : (p.image == kSlotAtlas || p.image >= kMaxSlots) ? kMaxSlots : p.image;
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
	VkDeviceSize off = 0;
	vkCmdBindVertexBuffers(cmd, 0, 1, &f.instances.buf, &off);
	uint32_t first = 0;
	int bound = -1;
	for (const auto &run : f.runs) {
		uint32_t s = run.first;
		if (s < kMaxSlots && f.slot_bound[s]) {
			if ((int)s != bound) {
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &f.sets[s], 0, nullptr);
				PushConstants pc{f.width, f.height, cfg_.target_srgb ? 1u : 0u, f.slot_srgb[s] ? 1u : 0u};
				vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
				                   sizeof pc, &pc);
				bound = (int)s;
			}
			vkCmdDraw(cmd, 6, run.second, 0, first);
		}
		first += run.second;
	}
}

VkRenderer::Stats VkRenderer::stats() const
{
	Stats s;
	s.descriptor_sets = (uint32_t)frames_.size() * kMaxSlots;
	s.retired_pending = (uint32_t)retired_.size();
	s.pipelines = pipeline_ ? 1 : 0;
	for (const Retired &r : retired_)
		if (r.pipeline) s.pipelines++;
	for (const Frame &f : frames_) s.staging_bytes += f.staging.size;
	return s;
}

}  // namespace camui
