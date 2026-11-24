// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The capture pass, see capture_pass.h.
 */

#include "capture_pass.h"

#include "log.h"

#include "capture.frag.h"
#include "fullscreen.vert.h"

#include <cstring>

namespace dxrcam {

bool
CapturePass::init(const VkCtx &ctx, VkFormat target_format, VkImageLayout final_layout, uint32_t slots)
{
	ctx_ = ctx;
	slots_ = slots < kMaxSlots ? slots : kMaxSlots;
	VkDevice d = ctx.device;

	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	si.maxLod = 0.0f;
	if (vkCreateSampler(d, &si, nullptr, &sampler_) != VK_SUCCESS) {
		return false;
	}

	VkAttachmentDescription att = {};
	att.format = target_format;
	att.samples = VK_SAMPLE_COUNT_1_BIT;
	att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // every pixel is written
	att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att.finalLayout = final_layout;
	VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &ref;
	VkSubpassDependency dep[2] = {};
	// In: the swapchain image's acquire semaphore waits at COLOR_ATTACHMENT_OUTPUT;
	// a read-back target's previous copy must be done before it is overwritten.
	dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dep[0].dstSubpass = 0;
	dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].srcSubpass = 0;
	dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
	dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	VkRenderPassCreateInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rp.attachmentCount = 1;
	rp.pAttachments = &att;
	rp.subpassCount = 1;
	rp.pSubpasses = &sub;
	rp.dependencyCount = 2;
	rp.pDependencies = dep;
	if (vkCreateRenderPass(d, &rp, nullptr, &pass_) != VK_SUCCESS) {
		return false;
	}

	VkDescriptorSetLayoutBinding b[3] = {};
	for (uint32_t i = 0; i < 3; i++) {
		b[i].binding = i;
		b[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		b[i].descriptorCount = 1;
		b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 3;
	dl.pBindings = b;
	if (vkCreateDescriptorSetLayout(d, &dl, nullptr, &set_layout_) != VK_SUCCESS) {
		return false;
	}
	VkPushConstantRange pcr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &set_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pcr;
	if (vkCreatePipelineLayout(d, &pli, nullptr, &pl_) != VK_SUCCESS) {
		return false;
	}
	VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxSlots * 2},
	                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxSlots}};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = kMaxSlots;
	dpi.poolSizeCount = 2;
	dpi.pPoolSizes = ps;
	if (vkCreateDescriptorPool(d, &dpi, nullptr, &pool_) != VK_SUCCESS) {
		return false;
	}
	for (uint32_t s = 0; s < slots_; s++) {
		VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = pool_;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &set_layout_;
		if (vkAllocateDescriptorSets(d, &ai, &sets_[s]) != VK_SUCCESS) {
			return false;
		}
		if (!vk_create_host_buffer(ctx_, sizeof(RectifyUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ubo_[s])) {
			return false;
		}
	}

	VkShaderModule vs = vk_shader(d, fullscreen_vert_data, sizeof(fullscreen_vert_data));
	VkShaderModule fs = vk_shader(d, capture_frag_data, sizeof(capture_frag_data));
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
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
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
	gp.layout = pl_;
	gp.renderPass = pass_;
	const VkResult r = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe_);
	vkDestroyShaderModule(d, vs, nullptr);
	vkDestroyShaderModule(d, fs, nullptr);
	if (r != VK_SUCCESS) {
		LOGE("capture: pipeline creation failed (%d)", (int)r);
		return false;
	}
	return true;
}

void
CapturePass::destroy()
{
	if (ctx_.device == VK_NULL_HANDLE) {
		return;
	}
	VkDevice d = ctx_.device;
	for (auto &kv : fbs_) {
		vkDestroyFramebuffer(d, kv.second.fb, nullptr);
	}
	fbs_.clear();
	for (uint32_t s = 0; s < kMaxSlots; s++) {
		vk_destroy_buffer(ctx_, &ubo_[s]);
		sets_[s] = VK_NULL_HANDLE;
	}
	vkDestroyPipeline(d, pipe_, nullptr);
	vkDestroyPipelineLayout(d, pl_, nullptr);
	vkDestroyDescriptorPool(d, pool_, nullptr);
	vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
	vkDestroyRenderPass(d, pass_, nullptr);
	vkDestroySampler(d, sampler_, nullptr);
	pipe_ = VK_NULL_HANDLE;
	pl_ = VK_NULL_HANDLE;
	pool_ = VK_NULL_HANDLE;
	set_layout_ = VK_NULL_HANDLE;
	pass_ = VK_NULL_HANDLE;
	sampler_ = VK_NULL_HANDLE;
	ctx_ = VkCtx();
}

void
CapturePass::forget(VkImageView view)
{
	std::lock_guard<std::mutex> lk(fb_mutex_);
	auto it = fbs_.find(view);
	if (it != fbs_.end()) {
		vkDestroyFramebuffer(ctx_.device, it->second.fb, nullptr);
		fbs_.erase(it);
	}
}

bool
CapturePass::record(VkCommandBuffer cmd, uint32_t slot, const Draw &dr)
{
	if (pipe_ == VK_NULL_HANDLE || slot >= slots_ || dr.y == VK_NULL_HANDLE || dr.uv == VK_NULL_HANDLE ||
	    dr.target == VK_NULL_HANDLE || dr.eye_w == 0 || 2 * dr.eye_w > dr.target_w || dr.eye_h > dr.target_h) {
		return false;
	}
	VkDevice d = ctx_.device;
	std::lock_guard<std::mutex> lk(fb_mutex_);
	Fb &fb = fbs_[dr.target];
	if (fb.fb != VK_NULL_HANDLE && (fb.w != dr.target_w || fb.h != dr.target_h)) {
		vkDestroyFramebuffer(d, fb.fb, nullptr); // a recycled view handle: the old use is finished
		fb.fb = VK_NULL_HANDLE;
	}
	if (fb.fb == VK_NULL_HANDLE) {
		VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		fi.renderPass = pass_;
		fi.attachmentCount = 1;
		fi.pAttachments = &dr.target;
		fi.width = dr.target_w;
		fi.height = dr.target_h;
		fi.layers = 1;
		if (vkCreateFramebuffer(d, &fi, nullptr, &fb.fb) != VK_SUCCESS) {
			fbs_.erase(dr.target);
			return false;
		}
		fb.w = dr.target_w;
		fb.h = dr.target_h;
	}
	std::memcpy(ubo_[slot].mapped, &dr.rect, sizeof(RectifyUniforms));
	VkDescriptorImageInfo ii[2] = {{sampler_, dr.y, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	                               {sampler_, dr.uv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
	VkDescriptorBufferInfo bi = {ubo_[slot].buffer, 0, sizeof(RectifyUniforms)};
	VkWriteDescriptorSet w[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
	                             {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
	for (uint32_t i = 0; i < 3; i++) {
		w[i].dstSet = sets_[slot];
		w[i].dstBinding = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		if (i < 2) {
			w[i].pImageInfo = &ii[i];
		} else {
			w[i].pBufferInfo = &bi;
		}
	}
	vkUpdateDescriptorSets(d, 3, w, 0, nullptr);

	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = pass_;
	rb.framebuffer = fb.fb;
	rb.renderArea = {{0, 0}, {dr.target_w, dr.target_h}};
	vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_, 0, 1, &sets_[slot], 0, nullptr);
	for (uint32_t e = 0; e < 2; e++) {
		const float x0 = (float)(e * dr.eye_w);
		VkViewport v = {x0, 0.0f, (float)dr.eye_w, (float)dr.eye_h, 0.0f, 1.0f};
		VkRect2D sc = {{(int32_t)(e * dr.eye_w), 0}, {dr.eye_w, dr.eye_h}};
		vkCmdSetViewport(cmd, 0, 1, &v);
		vkCmdSetScissor(cmd, 0, 1, &sc);
		const float pc[8] = {dr.map[e].ax, dr.map[e].bx, dr.map[e].ay, dr.map[e].by,
		                     x0,           0.0f,         (float)dr.map[e].src_eye, 0.0f};
		vkCmdPushConstants(cmd, pl_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
		vkCmdDraw(cmd, 3, 1, 0, 0);
	}
	vkCmdEndRenderPass(cmd);
	return true;
}

} // namespace dxrcam
