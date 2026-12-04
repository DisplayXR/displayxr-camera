// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  RAW pair source with the GPU rectification pass, see raw_pair_source.h.
 */

#include "raw_pair_source.h"

#include "log.h"

#include "fullscreen.vert.h"
#include "rectify.frag.h"

#include <time.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

extern "C" int
stbi_write_png(char const *filename, int w, int h, int comp, const void *data, int stride_in_bytes);

namespace dxrcam {

namespace {

int64_t
now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

bool
create_image(const VkCtx &c, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageMem *out)
{
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = format;
	ii.extent = {w, h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = usage;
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

} // namespace

bool
RawPairSource::init(const VkCtx &ctx, CameraStream *camera, uint32_t slots)
{
	ctx_ = ctx;
	camera_ = camera;
	slots_ = std::min(slots, kMaxSlots);
	VkDevice d = ctx.device;

	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (vkCreateSampler(d, &si, nullptr, &sampler_) != VK_SUCCESS) {
		return false;
	}

	// The rectify pass: one RGBA8 attachment, fully overwritten (DONT_CARE),
	// left ready for the preview's sampling.
	VkAttachmentDescription att = {};
	att.format = VK_FORMAT_R8G8B8A8_UNORM;
	att.samples = VK_SAMPLE_COUNT_1_BIT;
	att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &ref;
	VkSubpassDependency dep[2] = {};
	// Earlier frames' preview (fragment) and dump (transfer) reads of this image first.
	dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dep[0].dstSubpass = 0;
	dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[0].srcAccessMask = 0;
	dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].srcSubpass = 0;
	dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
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
	if (!create_pipeline()) {
		return false;
	}
	for (uint32_t s = 0; s < slots_; s++) {
		if (!vk_create_host_buffer(ctx_, sizeof(RectifyUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ubo_[s])) {
			return false;
		}
	}

	// GPU timestamps, where the queue has them.
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(ctx.phys, &qn, nullptr);
	std::vector<VkQueueFamilyProperties> qf(qn);
	vkGetPhysicalDeviceQueueFamilyProperties(ctx.phys, &qn, qf.data());
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(ctx.phys, &props);
	if (ctx.queue_family < qn && qf[ctx.queue_family].timestampValidBits > 0) {
		VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
		qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
		qi.queryCount = 4 * kMaxSlots;
		if (vkCreateQueryPool(d, &qi, nullptr, &queries_) == VK_SUCCESS) {
			ts_period_ns_ = props.limits.timestampPeriod;
		}
	}
	{
		VkPhysicalDeviceMemoryProperties mp;
		vkGetPhysicalDeviceMemoryProperties(ctx.phys, &mp);
		std::string types;
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
			char b[24];
			std::snprintf(b, sizeof(b), " %u:0x%x", i, (unsigned)mp.memoryTypes[i].propertyFlags);
			types += b;
		}
		LOGW("source: RAW path ready (GPU rectification; timestamps %s); memory types%s",
		     ts_period_ns_ > 0 ? "on" : "off", types.c_str());
	}
	return true;
}

bool
RawPairSource::create_pipeline()
{
	VkDevice d = ctx_.device;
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
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &set_layout_;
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
	}
	VkShaderModule vs = vk_shader(d, fullscreen_vert_data, sizeof(fullscreen_vert_data));
	VkShaderModule fs = vk_shader(d, rectify_frag_data, sizeof(rectify_frag_data));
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
		LOGE("source: rectify pipeline creation failed (%d)", (int)r);
		return false;
	}
	return true;
}

void
RawPairSource::destroy()
{
	if (ctx_.device == VK_NULL_HANDLE) {
		return;
	}
	for (int i = 0; i < 500 && dump_workers_.load() > 0; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	VkDevice d = ctx_.device;
	for (uint32_t s = 0; s < kMaxSlots; s++) {
		vk_destroy_buffer(ctx_, &staging_[s]);
		vk_destroy_buffer(ctx_, &ubo_[s]);
	}
	vk_destroy_buffer(ctx_, &dump_buf_);
	if (fb_ != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(d, fb_, nullptr);
	}
	vk_destroy_image(ctx_, &y_);
	vk_destroy_image(ctx_, &uv_);
	vk_destroy_image(ctx_, &out_);
	if (queries_ != VK_NULL_HANDLE) {
		vkDestroyQueryPool(d, queries_, nullptr);
	}
	vkDestroyPipeline(d, pipe_, nullptr);
	vkDestroyPipelineLayout(d, pl_, nullptr);
	vkDestroyDescriptorPool(d, pool_, nullptr);
	vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
	vkDestroyRenderPass(d, pass_, nullptr);
	vkDestroySampler(d, sampler_, nullptr);
	fb_ = VK_NULL_HANDLE;
	queries_ = VK_NULL_HANDLE;
	pipe_ = VK_NULL_HANDLE;
	pl_ = VK_NULL_HANDLE;
	pool_ = VK_NULL_HANDLE;
	set_layout_ = VK_NULL_HANDLE;
	pass_ = VK_NULL_HANDLE;
	sampler_ = VK_NULL_HANDLE;
	for (bool &t : timed_) {
		t = false;
	}
	ts_period_ns_ = 0;
	dump_slot_ = -1;
	dump_raw_.reset();
	have_ = false;
	uploaded_index_ = 0;
	rectified_ = 0;
	summary_logged_ = false;
	cost_t0_ = 0;
	cpu_copy_ms_ = gpu_upload_ms_ = 0;
	cost_n_ = gpu_n_ = 0;
	{
		std::lock_guard<std::mutex> lk(luma_mutex_);
		luma_.reset();
		remap_rect_.reset();
		luma_index_ = 0;
	}
	{
		std::lock_guard<std::mutex> lk(dump_mutex_);
		dump_request_.clear();
	}
	ctx_ = VkCtx();
}

bool
RawPairSource::ensure_images(uint32_t sbs_w, uint32_t h)
{
	if (out_.w == sbs_w && out_.h == h && out_.image != VK_NULL_HANDLE) {
		return true;
	}
	// A new stream size: the GPU must be done with the old images.
	vkDeviceWaitIdle(ctx_.device);
	if (fb_ != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(ctx_.device, fb_, nullptr);
		fb_ = VK_NULL_HANDLE;
	}
	vk_destroy_image(ctx_, &y_);
	vk_destroy_image(ctx_, &uv_);
	vk_destroy_image(ctx_, &out_);
	for (bool &t : timed_) {
		t = false;
	}
	const bool ok =
	    vk_create_sampled_image(ctx_, sbs_w, h, VK_FORMAT_R8_UNORM, &y_) &&
	    vk_create_sampled_image(ctx_, sbs_w / 2, h / 2, VK_FORMAT_R8G8_UNORM, &uv_) &&
	    create_image(ctx_, sbs_w, h, VK_FORMAT_R8G8B8A8_UNORM,
	                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
	                 &out_);
	if (!ok) {
		LOGE("source: cannot create the %ux%u RAW / rectified images", sbs_w, h);
		return false;
	}
	VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	fi.renderPass = pass_;
	fi.attachmentCount = 1;
	fi.pAttachments = &out_.view;
	fi.width = sbs_w;
	fi.height = h;
	fi.layers = 1;
	if (vkCreateFramebuffer(ctx_.device, &fi, nullptr, &fb_) != VK_SUCCESS) {
		return false;
	}
	LOGW("source: RAW %ux%u NV12 -> rectified RGBA %ux%u (one pass, both eyes)", sbs_w, h, sbs_w, h);
	return true;
}

void
RawPairSource::harvest(uint32_t slot)
{
	// The slot's fence signalled (begin_frame waited): its timestamps are final.
	if (timed_[slot] && queries_ != VK_NULL_HANDLE) {
		uint64_t ts[3] = {};
		if (vkGetQueryPoolResults(ctx_.device, queries_, slot * 4, 2, 2 * sizeof(uint64_t), ts, sizeof(uint64_t),
		                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			gpu_upload_ms_ += (double)(ts[1] - ts[0]) * ts_period_ns_ / 1e6;
			gpu_n_++;
		}
		// The intermediate pass ran only on a dump frame (query 2 written then).
		if (dump_slot_ == (int)slot &&
		    vkGetQueryPoolResults(ctx_.device, queries_, slot * 4 + 2, 1, sizeof(uint64_t), &ts[2], sizeof(uint64_t),
		                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			LOGW("source: intermediate rectify pass (dump frame): %.2f ms GPU", (double)(ts[2] - ts[1]) * ts_period_ns_ / 1e6);
		}
	}
	timed_[slot] = false;
	if (dump_slot_ == (int)slot) {
		dump_slot_ = -1;
		vk_invalidate(ctx_, dump_buf_);
		const uint8_t *src = (const uint8_t *)dump_buf_.mapped;
		const uint32_t w = dump_w_, h = dump_h_;
		const std::string dir = dump_dir_;
		auto raw = dump_raw_;
		dump_raw_.reset();
		dump_workers_++;
		std::thread([this, src, w, h, dir, raw]() {
			std::vector<uint8_t> px((size_t)w * h * 4);
			std::memcpy(px.data(), src, px.size());
			const std::string a = dir + "/rectified_pair.png";
			const int ok = stbi_write_png(a.c_str(), (int)w, (int)h, 4, px.data(), (int)w * 4);
			int ok2 = 0;
			const std::string b = dir + "/raw_pair_luma.png";
			if (raw) {
				ok2 = stbi_write_png(b.c_str(), (int)raw->width, (int)raw->height, 1, raw->data.data(),
				                     (int)raw->y_pitch);
			}
			LOGW("source: dump: rectified pair %ux%u -> %s (%s); raw luma -> %s (%s)", w, h, a.c_str(),
			     ok ? "written" : "FAILED", b.c_str(), ok2 ? "written" : "FAILED");
			dump_workers_--;
		}).detach();
	}
}

void
RawPairSource::request_dump(const std::string &dir)
{
	std::lock_guard<std::mutex> lk(dump_mutex_);
	dump_request_ = dir;
}

bool
RawPairSource::prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out)
{
	if (slot >= slots_) {
		return false;
	}
	harvest(slot);
	auto f = camera_->latest();
	const bool held = !f;
	if (held) {
		f = camera_->held(); // switching cameras: the closed stream's last frame, not black
	}
	if (!f || !f->rect) {
		have_ = false;
		uploaded_index_ = 0;
		return false;
	}
	pair_.held = held;
	if ((f->time.frame_index != uploaded_index_ || f->stream_generation != uploaded_gen_) && f->width >= 16 &&
	    f->height >= 8) {
		const Rectification &rect = *f->rect;
		const uint32_t sbs_w = f->width, h = f->height, eye_w = sbs_w / 2;
		if (rect.width != eye_w || rect.height != h) {
			if (logged_w_ != sbs_w || logged_h_ != h) {
				logged_w_ = sbs_w;
				logged_h_ = h;
				LOGW("source: RAW frame %ux%u does not match its rectification (%ux%u per eye): not shown", sbs_w, h,
				     rect.width, rect.height);
			}
			return have_ ? (*out = pair_, true) : false;
		}
		if (!ensure_images(sbs_w, h)) {
			return false;
		}
		VkBufferMem &st = staging_[slot];
		if (st.size < f->data.size()) {
			vk_destroy_buffer(ctx_, &st);
			if (!vk_create_host_buffer(ctx_, f->data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st)) {
				LOGE("source: cannot create a staging buffer");
				return false;
			}
		}
		const int64_t c0 = now_ns();
		std::memcpy(st.mapped, f->data.data(), f->data.size());
		cpu_copy_ms_ += (now_ns() - c0) / 1e6;
		cost_n_++;

		const bool timed = queries_ != VK_NULL_HANDLE;
		if (timed) {
			vkCmdResetQueryPool(cmd, queries_, slot * 4, 4);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, slot * 4 + 0);
		}
		vk_record_upload(cmd, st.buffer, 0, f->y_pitch, &y_);
		vk_record_upload(cmd, st.buffer, f->uv_offset, f->uv_pitch / 2, &uv_);
		if (timed) {
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, queries_, slot * 4 + 1);
		}

		// The viewfinder rectifies as it samples (PixelKind::Nv12Raw, one
		// resample). The intermediate pass below runs only for a pixel consumer:
		// today the debug dump (dump trigger, main.cpp); the encoder stage
		// should rectify straight into its own input with the same map instead.
		std::string dump_dir;
		{
			std::lock_guard<std::mutex> lk(dump_mutex_);
			if (!dump_request_.empty() && dump_slot_ < 0 && dump_workers_.load() == 0) {
				dump_dir.swap(dump_request_);
			}
		}
		if (!dump_dir.empty()) {
			// The frame's own rectification.
			rectify_uniforms(rect, (RectifyUniforms *)ubo_[slot].mapped);
			VkDescriptorImageInfo ii[2] = {{sampler_, y_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
			                               {sampler_, uv_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
			VkDescriptorBufferInfo bi = {ubo_[slot].buffer, 0, sizeof(RectifyUniforms)};
			VkWriteDescriptorSet w[3] = {};
			for (int i = 0; i < 3; i++) {
				w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
				w[i].dstSet = sets_[slot];
				w[i].dstBinding = (uint32_t)i;
				w[i].descriptorCount = 1;
				w[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
				if (i < 2) {
					w[i].pImageInfo = &ii[i];
				} else {
					w[i].pBufferInfo = &bi;
				}
			}
			vkUpdateDescriptorSets(ctx_.device, 3, w, 0, nullptr);

			VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
			rb.renderPass = pass_;
			rb.framebuffer = fb_;
			rb.renderArea = {{0, 0}, {sbs_w, h}};
			vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
			VkViewport vp = {0, 0, (float)sbs_w, (float)h, 0, 1};
			VkRect2D sc = {{0, 0}, {sbs_w, h}};
			vkCmdSetViewport(cmd, 0, 1, &vp);
			vkCmdSetScissor(cmd, 0, 1, &sc);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_, 0, 1, &sets_[slot], 0, nullptr);
			vkCmdDraw(cmd, 3, 1, 0, 0);
			vkCmdEndRenderPass(cmd); // out_ is now SHADER_READ_ONLY_OPTIMAL
			if (timed) {
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, queries_, slot * 4 + 2);
			}
			const VkDeviceSize need = (VkDeviceSize)sbs_w * h * 4;
			if (dump_buf_.size < need) {
				vk_destroy_buffer(ctx_, &dump_buf_);
				vk_create_readback_buffer(ctx_, need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dump_buf_);
			}
			if (dump_buf_.mapped != nullptr) {
				vk_image_barrier(cmd, out_.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
				                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
				                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				                 VK_PIPELINE_STAGE_TRANSFER_BIT);
				VkBufferImageCopy dc = {};
				dc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
				dc.imageExtent = {sbs_w, h, 1};
				vkCmdCopyImageToBuffer(cmd, out_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dump_buf_.buffer, 1,
				                       &dc);
				VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
				hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0,
				                     nullptr, 0, nullptr);
				vk_image_barrier(cmd, out_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
				                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
				dump_slot_ = (int)slot;
				dump_w_ = sbs_w;
				dump_h_ = h;
				dump_dir_ = dump_dir;
				dump_raw_ = f;
			}
		}
		timed_[slot] = timed;

		uploaded_index_ = f->time.frame_index;
		uploaded_gen_ = f->stream_generation;
		rectified_++;
		pair_.kind = PixelKind::Nv12Raw;
		rectify_uniforms(rect, &pair_.rect);
		pair_.eye_w = eye_w;
		pair_.eye_h = h;
		pair_.calib.valid = true;
		pair_.calib.eye_w = eye_w;
		pair_.calib.eye_h = h;
		pair_.calib.fx = pair_.calib.fy = (float)rect.f;
		pair_.calib.cx_left = pair_.calib.cx_right = (float)rect.cx;
		pair_.calib.cy = (float)rect.cy;
		pair_.calib.baseline_mm = (float)rect.baseline_mm;
		pair_.calib.generation = rect.generation;
		pair_.time = f->time;
		pair_.id = f->id;
		for (uint32_t e = 0; e < 2; e++) {
			pair_.eye[e].plane0 = y_.view; // the RAW pair; the preview rectifies as it samples
			pair_.eye[e].plane1 = uv_.view;
			pair_.eye[e].uv_offset[0] = 0.5f * (float)e;
			pair_.eye[e].uv_offset[1] = 0.0f;
			pair_.eye[e].uv_scale[0] = 0.5f;
			pair_.eye[e].uv_scale[1] = 1.0f;
		}
		have_ = true;

		// Costs: INFO every 2 s, one WARN summary after 300 frames.
		const int64_t t = now_ns();
		if (cost_t0_ == 0) {
			cost_t0_ = t;
		}
		if (t - cost_t0_ >= 2000000000LL && cost_n_ > 0) {
			const double n = cost_n_, g = gpu_n_ ? gpu_n_ : 1;
			const double mb = f->data.size() / 1e6;
			// Atomics, never the worker's lock: the render thread must not wait
			// on a 25 ms remap.
			const uint64_t rn = remap_n_.exchange(0), rns = remap_ns_sum_.exchange(0);
			const double remap_ms = rn ? (double)rns / rn / 1e6 : 0.0;
			if (rectified_ >= 300 && !summary_logged_) {
				summary_logged_ = true;
				LOGW("source: RAW path cost (%ux%u NV12, %.1f MB/frame): staging copy %.2f ms CPU (render thread); "
				     "GPU upload %.2f ms; convergence luma %.2f ms CPU (worker); rectified while sampled by the preview "
				     "(means over %.0f frames)",
				     sbs_w, h, mb, cpu_copy_ms_ / n, gpu_upload_ms_ / g, remap_ms, n);
			} else {
				LOGI("source: staging copy %.2f ms CPU; GPU upload %.2f ms; convergence luma %.2f ms", cpu_copy_ms_ / n,
				     gpu_upload_ms_ / g, remap_ms);
			}
			cpu_copy_ms_ = gpu_upload_ms_ = 0;
			cost_n_ = gpu_n_ = 0;
			cost_t0_ = t;
		}
	}
	if (have_) {
		*out = pair_;
	}
	return have_;
}

LumaPair
RawPairSource::latest_luma()
{
	// The convergence worker only: remap_ / remap_rect_ are its own; the long
	// remap runs WITHOUT luma_mutex_ (held only to publish / read the result).
	LumaPair l;
	auto f = camera_->latest();
	if (!f || !f->rect || f->width < 4) {
		return l;
	}
	{
		std::lock_guard<std::mutex> lk(luma_mutex_);
		if (luma_ && luma_index_ == f->time.frame_index && luma_generation_ == f->stream_generation) {
			return cached_locked();
		}
	}
	const int64_t t0 = now_ns();
	if (!remap_rect_ || (remap_rect_ != f->rect && max_map_difference_px(*remap_rect_, *f->rect) > 0.25)) {
		// A new rectification (stream, mode, calibration, or a vertical
		// correction that moved by more than a quarter pixel): its LUT, once.
		if (!build_luma_remap(*f->rect, kLumaEyeW, &remap_)) {
			return l;
		}
		remap_rect_ = f->rect;
	}
	if (remap_.raw_w * 2 != f->width || remap_.raw_h != f->height) {
		return l;
	}
	auto y = std::make_shared<std::vector<uint8_t>>((size_t)2 * remap_.eye_w * remap_.eye_h);
	apply_luma_remap(remap_, f->data.data(), f->y_pitch, y->data());
	remap_ns_sum_ += (uint64_t)(now_ns() - t0);
	remap_n_++;
	std::lock_guard<std::mutex> lk(luma_mutex_);
	luma_ = y;
	luma_index_ = f->time.frame_index;
	luma_generation_ = f->stream_generation;
	luma_w_ = remap_.eye_w;
	luma_h_ = remap_.eye_h;
	return cached_locked();
}

LumaPair
RawPairSource::cached_luma()
{
	std::lock_guard<std::mutex> lk(luma_mutex_);
	return cached_locked();
}

LumaPair
RawPairSource::cached_locked() const
{
	LumaPair l;
	if (!luma_) {
		return l;
	}
	l.keepalive = luma_;
	l.left = luma_->data();
	l.right = luma_->data() + luma_w_;
	l.pitch = 2 * luma_w_;
	l.eye_w = luma_w_;
	l.eye_h = luma_h_;
	l.frame_index = luma_index_;
	l.stream_generation = luma_generation_;
	return l;
}

} // namespace dxrcam
