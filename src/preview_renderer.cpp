// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The 3D viewfinder renderer, see preview_renderer.h.
 */

#include "preview_renderer.h"

#include "log.h"

// SPIR-V headers generated at build time (android/src/main/cpp/CMakeLists.txt).
#include "fullscreen.vert.h"
#include "hud.frag.h"
#include "hud.vert.h"
#include "preview.frag.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <cstring>

namespace dxrcam {

namespace {

struct EyePush
{
	float rowS[4];
	float rowT[4];
	float rect[4];
	int32_t flags[4];
};

struct HudPush
{
	float rect[4];
	float uvMax[4];
	int32_t flags[4];
};

bool
is_srgb(VkFormat f)
{
	return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB;
}

} // namespace

bool
PreviewRenderer::init(const VkCtx &ctx, VkFormat target_format, uint32_t frames_in_flight)
{
	ctx_ = ctx;
	format_ = target_format;
	srgb_ = is_srgb(target_format);
	frames_ = std::min(std::max(frames_in_flight, 1u), kMaxFrames);

	VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pci.queueFamilyIndex = ctx.queue_family;
	if (vkCreateCommandPool(ctx.device, &pci, nullptr, &pool_) != VK_SUCCESS) {
		return false;
	}
	VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.commandPool = pool_;
	cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = frames_;
	if (vkAllocateCommandBuffers(ctx.device, &cai, cmds_) != VK_SUCCESS) {
		return false;
	}
	for (uint32_t i = 0; i < frames_; i++) {
		VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		vkCreateFence(ctx.device, &fci, nullptr, &fences_[i]);
	}

	// Render pass: the whole swapchain image is cleared, then the tiles drawn.
	VkAttachmentDescription att = {};
	att.format = format_;
	att.samples = VK_SAMPLE_COUNT_1_BIT;
	att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; // what the runtime expects back
	VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &ref;
	VkSubpassDependency dep = {};
	dep.srcSubpass = VK_SUBPASS_EXTERNAL;
	dep.dstSubpass = 0;
	dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rpi.attachmentCount = 1;
	rpi.pAttachments = &att;
	rpi.subpassCount = 1;
	rpi.pSubpasses = &sub;
	rpi.dependencyCount = 1;
	rpi.pDependencies = &dep;
	if (vkCreateRenderPass(ctx.device, &rpi, nullptr, &render_pass_) != VK_SUCCESS) {
		return false;
	}

	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	si.maxLod = 0.0f;
	if (vkCreateSampler(ctx.device, &si, nullptr, &sampler_) != VK_SUCCESS) {
		return false;
	}

	if (!create_pipelines()) {
		return false;
	}

	if (!vk_create_sampled_image(ctx_, kHudW, kHudH, VK_FORMAT_R8G8B8A8_UNORM, &hud_img_)) {
		return false;
	}
	LOGW("preview: renderer ready (target format %d, %s, %u frames in flight)", (int)format_,
	     srgb_ ? "sRGB attachment" : "UNORM attachment", frames_);
	return true;
}

bool
PreviewRenderer::create_pipelines()
{
	VkDevice d = ctx_.device;
	// Eye: two combined image samplers.
	VkDescriptorSetLayoutBinding eb[2] = {};
	for (uint32_t i = 0; i < 2; i++) {
		eb[i].binding = i;
		eb[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		eb[i].descriptorCount = 1;
		eb[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 2;
	dl.pBindings = eb;
	vkCreateDescriptorSetLayout(d, &dl, nullptr, &eye_layout_);
	dl.bindingCount = 1;
	vkCreateDescriptorSetLayout(d, &dl, nullptr, &hud_layout_);

	VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(EyePush)};
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &eye_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pr;
	vkCreatePipelineLayout(d, &pli, nullptr, &eye_pl_);
	VkPushConstantRange hr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HudPush)};
	pli.pSetLayouts = &hud_layout_;
	pli.pPushConstantRanges = &hr;
	vkCreatePipelineLayout(d, &pli, nullptr, &hud_pl_);

	VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxFrames * 5};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = kMaxFrames * 3;
	dpi.poolSizeCount = 1;
	dpi.pPoolSizes = &ps;
	vkCreateDescriptorPool(d, &dpi, nullptr, &desc_pool_);
	for (uint32_t f = 0; f < frames_; f++) {
		VkDescriptorSetLayout layouts[3] = {eye_layout_, eye_layout_, hud_layout_};
		VkDescriptorSet sets[3];
		VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = desc_pool_;
		ai.descriptorSetCount = 3;
		ai.pSetLayouts = layouts;
		if (vkAllocateDescriptorSets(d, &ai, sets) != VK_SUCCESS) {
			return false;
		}
		eye_sets_[f][0] = sets[0];
		eye_sets_[f][1] = sets[1];
		hud_sets_[f] = sets[2];
	}

	VkShaderModule vs = vk_shader(d, fullscreen_vert_data, sizeof(fullscreen_vert_data));
	VkShaderModule fs = vk_shader(d, preview_frag_data, sizeof(preview_frag_data));
	VkShaderModule hvs = vk_shader(d, hud_vert_data, sizeof(hud_vert_data));
	VkShaderModule hfs = vk_shader(d, hud_frag_data, sizeof(hud_frag_data));

	VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	                                         {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
	st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	st[0].pName = "main";
	st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	st[1].pName = "main";
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	vp.viewportCount = 1;
	vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState cba = {};
	cba.colorWriteMask = 0xF;
	VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cb.attachmentCount = 1;
	cb.pAttachments = &cba;
	VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
	VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	ds.dynamicStateCount = 2;
	ds.pDynamicStates = dyn;
	VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	gp.stageCount = 2;
	gp.pStages = st;
	gp.pVertexInputState = &vi;
	gp.pInputAssemblyState = &ia;
	gp.pViewportState = &vp;
	gp.pRasterizationState = &rs;
	gp.pMultisampleState = &ms;
	gp.pColorBlendState = &cb;
	gp.pDynamicState = &ds;
	gp.renderPass = render_pass_;

	// Eyes: opaque fullscreen triangle per tile.
	st[0].module = vs;
	st[1].module = fs;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	gp.layout = eye_pl_;
	VkResult r1 = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &eye_pipe_);

	// HUD: alpha-blended quad.
	st[0].module = hvs;
	st[1].module = hfs;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	cba.blendEnable = VK_TRUE;
	cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	cba.colorBlendOp = VK_BLEND_OP_ADD;
	cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	cba.alphaBlendOp = VK_BLEND_OP_ADD;
	gp.layout = hud_pl_;
	VkResult r2 = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &hud_pipe_);

	vkDestroyShaderModule(d, vs, nullptr);
	vkDestroyShaderModule(d, fs, nullptr);
	vkDestroyShaderModule(d, hvs, nullptr);
	vkDestroyShaderModule(d, hfs, nullptr);
	if (r1 != VK_SUCCESS || r2 != VK_SUCCESS) {
		LOGE("preview: pipeline creation failed (%d, %d)", (int)r1, (int)r2);
		return false;
	}
	return true;
}

void
PreviewRenderer::wait_idle()
{
	if (ctx_.device != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(ctx_.device);
	}
}

void
PreviewRenderer::destroy()
{
	if (ctx_.device == VK_NULL_HANDLE) {
		return;
	}
	VkDevice d = ctx_.device;
	vkDeviceWaitIdle(d);
	for (auto &kv : targets_) {
		vkDestroyFramebuffer(d, kv.second.fb, nullptr);
		vkDestroyImageView(d, kv.second.view, nullptr);
	}
	targets_.clear();
	vk_destroy_image(ctx_, &hud_img_);
	for (auto &b : hud_staging_) {
		vk_destroy_buffer(ctx_, &b);
	}
	vk_destroy_buffer(ctx_, &dump_buf_);
	vkDestroyPipeline(d, eye_pipe_, nullptr);
	vkDestroyPipeline(d, hud_pipe_, nullptr);
	vkDestroyPipelineLayout(d, eye_pl_, nullptr);
	vkDestroyPipelineLayout(d, hud_pl_, nullptr);
	vkDestroyDescriptorPool(d, desc_pool_, nullptr);
	vkDestroyDescriptorSetLayout(d, eye_layout_, nullptr);
	vkDestroyDescriptorSetLayout(d, hud_layout_, nullptr);
	vkDestroySampler(d, sampler_, nullptr);
	vkDestroyRenderPass(d, render_pass_, nullptr);
	for (uint32_t i = 0; i < frames_; i++) {
		vkDestroyFence(d, fences_[i], nullptr);
	}
	vkDestroyCommandPool(d, pool_, nullptr);
	ctx_ = VkCtx();
}

void
PreviewRenderer::set_hud_pixels(const uint8_t *rgba, uint32_t w, uint32_t h)
{
	w = std::min(w, kHudW);
	h = std::min(h, kHudH);
	std::lock_guard<std::mutex> lk(hud_mutex_);
	hud_pending_.assign(rgba, rgba + (size_t)w * h * 4);
	hud_pending_w_ = w;
	hud_pending_h_ = h;
	hud_dirty_ = true;
}

uint32_t
PreviewRenderer::begin_frame(VkCommandBuffer *out_cmd)
{
	const uint32_t slot = next_;
	next_ = (next_ + 1) % frames_;
	vkWaitForFences(ctx_.device, 1, &fences_[slot], VK_TRUE, UINT64_MAX);
	vkResetCommandBuffer(cmds_[slot], 0);
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmds_[slot], &bi);
	*out_cmd = cmds_[slot];
	return slot;
}

const PreviewRenderer::Target *
PreviewRenderer::target_for(VkImage image, uint32_t w, uint32_t h)
{
	auto it = targets_.find(image);
	if (it != targets_.end() && it->second.w == w && it->second.h == h) {
		return &it->second;
	}
	Target t;
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = image;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = format_;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(ctx_.device, &vi, nullptr, &t.view) != VK_SUCCESS) {
		return nullptr;
	}
	VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	fi.renderPass = render_pass_;
	fi.attachmentCount = 1;
	fi.pAttachments = &t.view;
	fi.width = w;
	fi.height = h;
	fi.layers = 1;
	if (vkCreateFramebuffer(ctx_.device, &fi, nullptr, &t.fb) != VK_SUCCESS) {
		vkDestroyImageView(ctx_.device, t.view, nullptr);
		return nullptr;
	}
	t.w = w;
	t.h = h;
	targets_[image] = t;
	return &targets_[image];
}

bool
PreviewRenderer::render_and_submit(VkCommandBuffer cmd,
                                   uint32_t slot,
                                   VkImage image,
                                   uint32_t image_w,
                                   uint32_t image_h,
                                   const TileLayout &tiles,
                                   const RectifiedStereoPair *pair,
                                   const ViewMapping &mapping,
                                   const HudPlacement &hud,
                                   const char *dump_path)
{
	VkDevice d = ctx_.device;

	// HUD pixels changed: upload through this slot's staging buffer.
	{
		std::lock_guard<std::mutex> lk(hud_mutex_);
		if (hud_dirty_ && hud_pending_w_ > 0 && hud_pending_h_ > 0) {
			VkBufferMem &st = hud_staging_[slot];
			const VkDeviceSize need = (VkDeviceSize)kHudW * kHudH * 4;
			if (st.size < need) {
				vk_destroy_buffer(ctx_, &st);
				vk_create_host_buffer(ctx_, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st);
			}
			if (st.mapped != nullptr) {
				// Into the top-left of the fixed-size texture; the rest is never sampled.
				std::memset(st.mapped, 0, (size_t)need);
				for (uint32_t row = 0; row < hud_pending_h_; row++) {
					std::memcpy((uint8_t *)st.mapped + (size_t)row * kHudW * 4,
					            hud_pending_.data() + (size_t)row * hud_pending_w_ * 4,
					            (size_t)hud_pending_w_ * 4);
				}
				vk_record_upload(cmd, st.buffer, 0, kHudW, &hud_img_);
				hud_w_ = hud_pending_w_;
				hud_h_ = hud_pending_h_;
			}
			hud_dirty_ = false;
		}
	}

	const Target *t = target_for(image, image_w, image_h);
	if (t == nullptr) {
		vkEndCommandBuffer(cmd);
		return false;
	}

	// Descriptor sets of this slot (its previous use has finished: begin_frame waited).
	VkDescriptorImageInfo infos[5] = {};
	VkWriteDescriptorSet w[5] = {};
	uint32_t nw = 0;
	if (pair != nullptr) {
		for (uint32_t e = 0; e < 2; e++) {
			for (uint32_t b = 0; b < 2; b++) {
				VkImageView v = b == 0 ? pair->eye[e].plane0 : pair->eye[e].plane1;
				if (v == VK_NULL_HANDLE) {
					v = pair->eye[e].plane0; // RGBA: binding 1 unused, must still be valid
				}
				infos[nw] = {sampler_, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
				w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
				w[nw].dstSet = eye_sets_[slot][e];
				w[nw].dstBinding = b;
				w[nw].descriptorCount = 1;
				w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				w[nw].pImageInfo = &infos[nw];
				nw++;
			}
		}
	}
	const bool hud_on = hud_w_ > 0 && hud.x1 > hud.x0;
	if (hud_on) {
		infos[nw] = {sampler_, hud_img_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		w[nw].dstSet = hud_sets_[slot];
		w[nw].dstBinding = 0;
		w[nw].descriptorCount = 1;
		w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		w[nw].pImageInfo = &infos[nw];
		nw++;
	}
	if (nw > 0) {
		vkUpdateDescriptorSets(d, nw, w, 0, nullptr);
	}

	VkClearValue clear = {};
	clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = render_pass_;
	rb.framebuffer = t->fb;
	rb.renderArea = {{0, 0}, {image_w, image_h}};
	rb.clearValueCount = 1;
	rb.pClearValues = &clear;
	vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);

	const uint32_t views = std::min(tiles.view_count, 2u);
	for (uint32_t v = 0; v < views; v++) {
		const uint32_t tx = tiles.cols ? v % tiles.cols : 0;
		const uint32_t ty = tiles.cols ? v / tiles.cols : 0;
		VkViewport vpt = {(float)(tx * tiles.tile_w), (float)(ty * tiles.tile_h), (float)tiles.tile_w,
		                  (float)tiles.tile_h, 0.0f, 1.0f};
		VkRect2D sc = {{(int32_t)(tx * tiles.tile_w), (int32_t)(ty * tiles.tile_h)}, {tiles.tile_w, tiles.tile_h}};
		vkCmdSetViewport(cmd, 0, 1, &vpt);
		vkCmdSetScissor(cmd, 0, 1, &sc);
		if (pair != nullptr) {
			const EyeSampling &es = mapping.eye[v];
			const SampledEye &src = pair->eye[es.source_half];
			EyePush p = {};
			p.rowS[0] = es.a[0];
			p.rowS[1] = es.a[1];
			p.rowS[2] = es.a[2];
			p.rowT[0] = es.a[3];
			p.rowT[1] = es.a[4];
			p.rowT[2] = es.a[5];
			p.rect[0] = src.uv_offset[0];
			p.rect[1] = src.uv_offset[1];
			p.rect[2] = src.uv_scale[0];
			p.rect[3] = src.uv_scale[1];
			p.flags[0] = pair->kind == PixelKind::Rgba ? 1 : 0;
			p.flags[1] = srgb_ ? 1 : 0;
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, eye_pipe_);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, eye_pl_, 0, 1,
			                        &eye_sets_[slot][es.source_half], 0, nullptr);
			vkCmdPushConstants(cmd, eye_pl_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
			vkCmdDraw(cmd, 3, 1, 0, 0);
		}
		if (hud_on) {
			// The same rect in every tile: zero disparity, on the glass.
			HudPush h = {};
			h.rect[0] = hud.x0 * 2.0f - 1.0f;
			h.rect[1] = hud.y0 * 2.0f - 1.0f;
			h.rect[2] = hud.x1 * 2.0f - 1.0f;
			h.rect[3] = hud.y1 * 2.0f - 1.0f;
			h.uvMax[0] = (float)hud_w_ / (float)kHudW;
			h.uvMax[1] = (float)hud_h_ / (float)kHudH;
			h.flags[0] = srgb_ ? 1 : 0;
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_pipe_);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_pl_, 0, 1, &hud_sets_[slot], 0,
			                        nullptr);
			vkCmdPushConstants(cmd, hud_pl_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
			                   sizeof(h), &h);
			vkCmdDraw(cmd, 4, 1, 0, 0);
		}
	}
	vkCmdEndRenderPass(cmd);

	// Debug dump: read the composed tiles back.
	uint32_t dump_w = 0, dump_h = 0;
	if (dump_path != nullptr) {
		dump_w = std::min(image_w, tiles.tile_w * std::max(1u, std::min(views, tiles.cols)));
		dump_h = std::min(image_h, tiles.tile_h * std::max(1u, tiles.rows));
		const VkDeviceSize need = (VkDeviceSize)dump_w * dump_h * 4;
		if (dump_buf_.size < need) {
			vk_destroy_buffer(ctx_, &dump_buf_);
			vk_create_host_buffer(ctx_, need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dump_buf_);
		}
		if (dump_buf_.mapped != nullptr) {
			vk_image_barrier(cmd, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                 VK_PIPELINE_STAGE_TRANSFER_BIT);
			VkBufferImageCopy r = {};
			r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
			r.imageExtent = {dump_w, dump_h, 1};
			vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dump_buf_.buffer, 1, &r);
			vk_image_barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
			                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
		} else {
			dump_path = nullptr;
		}
	}

	vkEndCommandBuffer(cmd);
	vkResetFences(d, 1, &fences_[slot]);
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cmd;
	const VkResult r = vkQueueSubmit(ctx_.queue, 1, &si, fences_[slot]);
	if (r != VK_SUCCESS) {
		LOGE("preview: vkQueueSubmit -> %d", (int)r);
		return false;
	}
	if (dump_path != nullptr) {
		vkWaitForFences(d, 1, &fences_[slot], VK_TRUE, UINT64_MAX);
		write_dump(dump_path, dump_w, dump_h);
	}
	return true;
}

bool
PreviewRenderer::write_dump(const char *path, uint32_t w, uint32_t h)
{
	std::vector<uint8_t> px((size_t)w * h * 4);
	std::memcpy(px.data(), dump_buf_.mapped, px.size());
	const bool bgra = format_ == VK_FORMAT_B8G8R8A8_SRGB || format_ == VK_FORMAT_B8G8R8A8_UNORM;
	for (size_t i = 0; i < px.size(); i += 4) {
		if (bgra) {
			std::swap(px[i], px[i + 2]);
		}
		px[i + 3] = 255;
	}
	const int ok = stbi_write_png(path, (int)w, (int)h, 4, px.data(), (int)w * 4);
	LOGW("preview: debug dump %ux%u -> %s (%s)", w, h, path, ok ? "written" : "FAILED");
	return ok != 0;
}

} // namespace dxrcam
