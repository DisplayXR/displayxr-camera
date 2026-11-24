// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Debug HUD overlay, see debug_hud.h.
 */

#include "debug_hud.h"

#include "hud.frag.h"
#include "hud.vert.h"

#include <algorithm>
#include <cstring>

namespace dxrcam {

namespace {
struct HudPush
{
	float rect[4];
	float uvMax[4];
	int32_t flags[4];
};
} // namespace

bool
DebugHud::init(const VkCtx &ctx, const OverlayTarget &target)
{
	ctx_ = ctx;
	target_ = target;
	VkDevice d = ctx.device;
	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = si.minFilter = VK_FILTER_LINEAR;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (vkCreateSampler(d, &si, nullptr, &sampler_) != VK_SUCCESS) {
		return false;
	}
	VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT};
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 1;
	dl.pBindings = &b;
	vkCreateDescriptorSetLayout(d, &dl, nullptr, &layout_);
	VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HudPush)};
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pr;
	vkCreatePipelineLayout(d, &pli, nullptr, &pl_);
	VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxSlots};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = kMaxSlots;
	dpi.poolSizeCount = 1;
	dpi.pPoolSizes = &ps;
	vkCreateDescriptorPool(d, &dpi, nullptr, &pool_);
	const uint32_t n = std::min(target.frames_in_flight, kMaxSlots);
	for (uint32_t i = 0; i < n; i++) {
		VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = pool_;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &layout_;
		vkAllocateDescriptorSets(d, &ai, &sets_[i]);
	}

	VkShaderModule vs = vk_shader(d, hud_vert_data, sizeof(hud_vert_data));
	VkShaderModule fs = vk_shader(d, hud_frag_data, sizeof(hud_frag_data));
	VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	                                         {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
	st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	st[0].module = vs;
	st[0].pName = "main";
	st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	st[1].module = fs;
	st[1].pName = "main";
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	vp.viewportCount = vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState cba = {};
	cba.colorWriteMask = 0xF;
	cba.blendEnable = VK_TRUE;
	cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	cba.colorBlendOp = VK_BLEND_OP_ADD;
	cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	cba.alphaBlendOp = VK_BLEND_OP_ADD;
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
	gp.layout = pl_;
	gp.renderPass = target.render_pass;
	gp.subpass = target.subpass;
	const VkResult r = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe_);
	vkDestroyShaderModule(d, vs, nullptr);
	vkDestroyShaderModule(d, fs, nullptr);
	return r == VK_SUCCESS && vk_create_sampled_image(ctx_, kW, kH, VK_FORMAT_R8G8B8A8_UNORM, &img_);
}

void
DebugHud::destroy()
{
	if (ctx_.device == VK_NULL_HANDLE) {
		return;
	}
	VkDevice d = ctx_.device;
	vk_destroy_image(ctx_, &img_);
	for (auto &b : staging_) {
		vk_destroy_buffer(ctx_, &b);
	}
	vkDestroyPipeline(d, pipe_, nullptr);
	vkDestroyPipelineLayout(d, pl_, nullptr);
	vkDestroyDescriptorPool(d, pool_, nullptr);
	vkDestroyDescriptorSetLayout(d, layout_, nullptr);
	vkDestroySampler(d, sampler_, nullptr);
	ctx_ = VkCtx();
}

void
DebugHud::set_pixels(const uint8_t *rgba, uint32_t w, uint32_t h)
{
	const uint32_t cw = std::min(w, kW), ch = std::min(h, kH);
	std::lock_guard<std::mutex> lk(mutex_);
	pending_.resize((size_t)cw * ch * 4);
	for (uint32_t row = 0; row < ch; row++) {
		std::memcpy(&pending_[(size_t)row * cw * 4], rgba + (size_t)row * w * 4, (size_t)cw * 4);
	}
	pending_w_ = cw;
	pending_h_ = ch;
	dirty_ = true;
}

void
DebugHud::prepare(VkCommandBuffer cmd, uint32_t slot)
{
	if (slot >= kMaxSlots) {
		return;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	if (!dirty_ || pending_w_ == 0) {
		return;
	}
	VkBufferMem &st = staging_[slot];
	const VkDeviceSize need = (VkDeviceSize)kW * kH * 4;
	if (st.size < need) {
		vk_destroy_buffer(ctx_, &st);
		if (!vk_create_host_buffer(ctx_, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st)) {
			return;
		}
	}
	std::memset(st.mapped, 0, (size_t)need);
	for (uint32_t row = 0; row < pending_h_; row++) {
		std::memcpy((uint8_t *)st.mapped + (size_t)row * kW * 4, &pending_[(size_t)row * pending_w_ * 4],
		            (size_t)pending_w_ * 4);
	}
	vk_record_upload(cmd, st.buffer, 0, kW, &img_);
	w_ = pending_w_;
	h_ = pending_h_;
	dirty_ = false;
}

void
DebugHud::draw_eye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, const VkRect2D &eye_rect)
{
	(void)eye;
	if (w_ == 0 || slot >= kMaxSlots || sets_[slot] == VK_NULL_HANDLE) {
		return;
	}
	VkDescriptorImageInfo ii = {sampler_, img_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
	w.dstSet = sets_[slot];
	w.descriptorCount = 1;
	w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	w.pImageInfo = &ii;
	if (eye == 0) {
		vkUpdateDescriptorSets(ctx_.device, 1, &w, 0, nullptr); // once per frame: before the first draw
	}
	VkViewport vp = {(float)eye_rect.offset.x, (float)eye_rect.offset.y, (float)eye_rect.extent.width,
	                 (float)eye_rect.extent.height, 0.0f, 1.0f};
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &eye_rect);
	HudPush h = {};
	const float x1 = x0_ + (float)w_ / cw_, y1 = y0_ + (float)h_ / ch_;
	h.rect[0] = x0_ * 2.0f - 1.0f;
	h.rect[1] = y0_ * 2.0f - 1.0f;
	h.rect[2] = x1 * 2.0f - 1.0f;
	h.rect[3] = y1 * 2.0f - 1.0f;
	h.uvMax[0] = (float)w_ / (float)kW;
	h.uvMax[1] = (float)h_ / (float)kH;
	h.flags[0] = target_.pass_encodes_srgb() ? 1 : 0;
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_, 0, 1, &sets_[slot], 0, nullptr);
	vkCmdPushConstants(cmd, pl_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(h), &h);
	vkCmdDraw(cmd, 4, 1, 0, 0);
}

} // namespace dxrcam
