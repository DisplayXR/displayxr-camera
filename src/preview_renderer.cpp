// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The 3D viewfinder renderer, see preview_renderer.h.
 */

#include <ctime>
#include "preview_renderer.h"

#include "log.h"

// SPIR-V headers generated at build time (android/src/main/cpp/CMakeLists.txt).
#include "fullscreen.vert.h"
#include "preview.frag.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

namespace dxrcam {

namespace {
int64_t
os_now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
} // namespace

namespace {

struct EyePush
{
	float rowS[4];
	float rowT[4];
	float rect[4];
	int32_t flags[4];
	float clip_c[4]; //!< .xy = the clip's centre (EyeSampling::clip_c)
	float rowU[4]; //!< ExternalRaw: published eye -> buffer UV (shaders/preview.frag)
	float rowV[4];
};
static_assert(sizeof(EyePush) == 112, "shaders/preview.frag push block");

VkFormat
unorm_of(VkFormat f)
{
	switch (f) {
	case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
	case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
	default: return f;
	}
}

} // namespace

VkRenderPass
PreviewRenderer::make_pass(VkFormat format, bool clear)
{
	VkAttachmentDescription att = {};
	att.format = format;
	att.samples = VK_SAMPLE_COUNT_1_BIT;
	att.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
	att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att.initialLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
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
	dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
	VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rpi.attachmentCount = 1;
	rpi.pAttachments = &att;
	rpi.subpassCount = 1;
	rpi.pSubpasses = &sub;
	rpi.dependencyCount = 1;
	rpi.pDependencies = &dep;
	VkRenderPass rp = VK_NULL_HANDLE;
	vkCreateRenderPass(ctx_.device, &rpi, nullptr, &rp);
	return rp;
}

bool
PreviewRenderer::init(const VkCtx &ctx, VkFormat target_format, bool mutable_format, uint32_t frames_in_flight)
{
	ctx_ = ctx;
	format_ = target_format;
	unorm_format_ = unorm_of(target_format);
	srgb_ = unorm_format_ != format_;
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
	{
		VkPhysicalDeviceProperties pp;
		vkGetPhysicalDeviceProperties(ctx.phys, &pp);
		ts_period_ns_ = pp.limits.timestampPeriod;
		VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
		qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
		qi.queryCount = 2 * kMaxFrames;
		if (ts_period_ns_ <= 0 || vkCreateQueryPool(ctx.device, &qi, nullptr, &queries_) != VK_SUCCESS) {
			queries_ = VK_NULL_HANDLE;
		}
		for (bool &w : ts_written_) {
			w = false;
		}
	}
	for (uint32_t i = 0; i < frames_; i++) {
		VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		vkCreateFence(ctx.device, &fci, nullptr, &fences_[i]);
	}

	render_pass_ = make_pass(format_, true);
	if (render_pass_ == VK_NULL_HANDLE) {
		return false;
	}
	overlay_target_.swapchain_format = format_;
	overlay_target_.swapchain_srgb = srgb_;
	overlay_target_.frames_in_flight = frames_;
	overlay_target_.subpass = 0;
	if (srgb_ && mutable_format) {
		overlay_pass_ = make_pass(unorm_format_, false);
	}
	if (overlay_pass_ != VK_NULL_HANDLE) {
		overlay_target_.unorm_view = true;
		overlay_target_.pass_format = unorm_format_;
		overlay_target_.render_pass = overlay_pass_;
	} else {
		overlay_target_.unorm_view = false;
		overlay_target_.pass_format = format_;
		overlay_target_.render_pass = render_pass_; // drawn inside the picture pass
	}

	VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	si.magFilter = VK_FILTER_LINEAR;
	si.minFilter = VK_FILTER_LINEAR;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (vkCreateSampler(ctx.device, &si, nullptr, &sampler_) != VK_SUCCESS) {
		return false;
	}
	if (!create_pipelines()) {
		return false;
	}
	LOGW("preview: renderer ready (swapchain format %d %s; overlay pass %s; %u frames in flight)", (int)format_,
	     srgb_ ? "_SRGB" : "UNORM",
	     overlay_target_.unorm_view ? "through a UNORM view (MUTABLE_FORMAT)" : "inside the picture pass", frames_);
	return true;
}

bool
PreviewRenderer::create_pipelines()
{
	VkDevice d = ctx_.device;
	// 0, 1: the pair's planes; 2: the rectification map of a RAW pair.
	VkDescriptorSetLayoutBinding eb[3] = {};
	for (uint32_t i = 0; i < 3; i++) {
		eb[i].binding = i;
		eb[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		eb[i].descriptorCount = 1;
		eb[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 3;
	dl.pBindings = eb;
	vkCreateDescriptorSetLayout(d, &dl, nullptr, &eye_layout_);

	VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(EyePush)};
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &eye_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pr;
	vkCreatePipelineLayout(d, &pli, nullptr, &eye_pl_);

	VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxFrames * 4},
	                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxFrames * 2}};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = kMaxFrames * 2;
	dpi.poolSizeCount = 2;
	dpi.pPoolSizes = ps;
	vkCreateDescriptorPool(d, &dpi, nullptr, &desc_pool_);
	for (uint32_t f = 0; f < frames_; f++) {
		VkDescriptorSetLayout layouts[2] = {eye_layout_, eye_layout_};
		VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = desc_pool_;
		ai.descriptorSetCount = 2;
		ai.pSetLayouts = layouts;
		if (vkAllocateDescriptorSets(d, &ai, eye_sets_[f]) != VK_SUCCESS) {
			return false;
		}
		if (!vk_create_host_buffer(ctx_, sizeof(RectifyUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &rect_ubo_[f])) {
			return false;
		}
	}

	eye_pipe_ = build_eye_pipeline(eye_pl_);
	return eye_pipe_ != VK_NULL_HANDLE;
}

VkPipeline
PreviewRenderer::build_eye_pipeline(VkPipelineLayout layout)
{
	VkDevice d = ctx_.device;
	VkPipeline pipe = VK_NULL_HANDLE;
	VkShaderModule vs = vk_shader(d, fullscreen_vert_data, sizeof(fullscreen_vert_data));
	VkShaderModule fs = vk_shader(d, preview_frag_data, sizeof(preview_frag_data));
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
	gp.layout = layout;
	gp.renderPass = render_pass_;
	const VkResult r = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe);
	vkDestroyShaderModule(d, vs, nullptr);
	vkDestroyShaderModule(d, fs, nullptr);
	if (r != VK_SUCCESS) {
		LOGE("preview: pipeline creation failed (%d)", (int)r);
		return VK_NULL_HANDLE;
	}
	return pipe;
}

bool
PreviewRenderer::ensure_external(VkSampler ycbcr, uint64_t gen)
{
	if (gen == ext_gen_ && ext_pipe_ != VK_NULL_HANDLE) {
		return true;
	}
	VkDevice d = ctx_.device;
	// A new conversion (another clip's format): the frames in flight still use
	// the old pipeline and sets, which go once they completed (never a device
	// wait: the runtime shares this device and queue).
	{
		const VkPipeline p = ext_pipe_;
		const VkDescriptorPool dp = ext_pool_;
		const VkPipelineLayout pl = ext_pl_;
		const VkDescriptorSetLayout dl = ext_layout_;
		later_.retire(
		    [d, p, dp, pl, dl] {
			    if (p != VK_NULL_HANDLE) {
				    vkDestroyPipeline(d, p, nullptr);
			    }
			    if (dp != VK_NULL_HANDLE) {
				    vkDestroyDescriptorPool(d, dp, nullptr);
			    }
			    if (pl != VK_NULL_HANDLE) {
				    vkDestroyPipelineLayout(d, pl, nullptr);
			    }
			    if (dl != VK_NULL_HANDLE) {
				    vkDestroyDescriptorSetLayout(d, dl, nullptr);
			    }
		    },
		    frames_ + 1);
		ext_pipe_ = VK_NULL_HANDLE;
		ext_pool_ = VK_NULL_HANDLE;
		ext_pl_ = VK_NULL_HANDLE;
		ext_layout_ = VK_NULL_HANDLE;
		ext_gen_ = 0;
	}
	if (ycbcr == VK_NULL_HANDLE) {
		return false;
	}
	// Bindings 0 and 1 read the imported buffer through the conversion's
	// sampler, which must be immutable in the layout; 2 as the main layout.
	VkSampler imm[1] = {ycbcr};
	VkDescriptorSetLayoutBinding eb[3] = {};
	for (uint32_t i = 0; i < 3; i++) {
		eb[i].binding = i;
		eb[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		eb[i].descriptorCount = 1;
		eb[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		eb[i].pImmutableSamplers = i < 2 ? imm : nullptr;
	}
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 3;
	dl.pBindings = eb;
	if (vkCreateDescriptorSetLayout(d, &dl, nullptr, &ext_layout_) != VK_SUCCESS) {
		ext_layout_ = VK_NULL_HANDLE;
		return false;
	}
	VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(EyePush)};
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &ext_layout_;
	pli.pushConstantRangeCount = 1;
	pli.pPushConstantRanges = &pr;
	if (vkCreatePipelineLayout(d, &pli, nullptr, &ext_pl_) != VK_SUCCESS) {
		ext_pl_ = VK_NULL_HANDLE;
		destroy_external();
		return false;
	}
	// A Y'CbCr sampler may take several descriptors (multi-planar): room for 3 each.
	VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxFrames * 4 * 3},
	                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxFrames * 2}};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = kMaxFrames * 2;
	dpi.poolSizeCount = 2;
	dpi.pPoolSizes = ps;
	if (vkCreateDescriptorPool(d, &dpi, nullptr, &ext_pool_) != VK_SUCCESS) {
		ext_pool_ = VK_NULL_HANDLE;
		destroy_external();
		return false;
	}
	for (uint32_t f = 0; f < frames_; f++) {
		VkDescriptorSetLayout layouts[2] = {ext_layout_, ext_layout_};
		VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		ai.descriptorPool = ext_pool_;
		ai.descriptorSetCount = 2;
		ai.pSetLayouts = layouts;
		if (vkAllocateDescriptorSets(d, &ai, ext_sets_[f]) != VK_SUCCESS) {
			destroy_external();
			return false;
		}
	}
	ext_pipe_ = build_eye_pipeline(ext_pl_);
	if (ext_pipe_ == VK_NULL_HANDLE) {
		destroy_external();
		return false;
	}
	ext_gen_ = gen;
	return true;
}

void
PreviewRenderer::destroy_external()
{
	VkDevice d = ctx_.device;
	if (ext_pipe_ != VK_NULL_HANDLE) {
		vkDestroyPipeline(d, ext_pipe_, nullptr);
	}
	if (ext_pool_ != VK_NULL_HANDLE) {
		vkDestroyDescriptorPool(d, ext_pool_, nullptr);
	}
	if (ext_pl_ != VK_NULL_HANDLE) {
		vkDestroyPipelineLayout(d, ext_pl_, nullptr);
	}
	if (ext_layout_ != VK_NULL_HANDLE) {
		vkDestroyDescriptorSetLayout(d, ext_layout_, nullptr);
	}
	ext_pipe_ = VK_NULL_HANDLE;
	ext_pool_ = VK_NULL_HANDLE;
	ext_pl_ = VK_NULL_HANDLE;
	ext_layout_ = VK_NULL_HANDLE;
	ext_gen_ = 0;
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
	for (int i = 0; i < 500 && dump_workers_.load() > 0; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10)); // a PNG still being written
	}
	for (auto &kv : targets_) {
		vkDestroyFramebuffer(d, kv.second.fb, nullptr);
		vkDestroyImageView(d, kv.second.view, nullptr);
		if (kv.second.unorm_fb != VK_NULL_HANDLE) {
			vkDestroyFramebuffer(d, kv.second.unorm_fb, nullptr);
			vkDestroyImageView(d, kv.second.unorm_view, nullptr);
		}
	}
	targets_.clear();
	vk_destroy_buffer(ctx_, &dump_buf_);
	for (auto &b : rect_ubo_) {
		vk_destroy_buffer(ctx_, &b);
	}
	later_.flush(); // the device is idle (destroy's contract)
	destroy_external();
	vkDestroyPipeline(d, eye_pipe_, nullptr);
	vkDestroyPipelineLayout(d, eye_pl_, nullptr);
	vkDestroyDescriptorPool(d, desc_pool_, nullptr);
	vkDestroyDescriptorSetLayout(d, eye_layout_, nullptr);
	vkDestroySampler(d, sampler_, nullptr);
	vkDestroyRenderPass(d, render_pass_, nullptr);
	if (overlay_pass_ != VK_NULL_HANDLE) {
		vkDestroyRenderPass(d, overlay_pass_, nullptr);
	}
	for (uint32_t i = 0; i < frames_; i++) {
		vkDestroyFence(d, fences_[i], nullptr);
	}
	if (queries_ != VK_NULL_HANDLE) {
		vkDestroyQueryPool(d, queries_, nullptr);
		queries_ = VK_NULL_HANDLE;
	}
	vkDestroyCommandPool(d, pool_, nullptr);
	// Back to the constructed state: a rebuilt session calls init() again.
	pool_ = VK_NULL_HANDLE;
	render_pass_ = overlay_pass_ = VK_NULL_HANDLE;
	eye_pipe_ = VK_NULL_HANDLE;
	eye_pl_ = VK_NULL_HANDLE;
	eye_layout_ = VK_NULL_HANDLE;
	desc_pool_ = VK_NULL_HANDLE;
	sampler_ = VK_NULL_HANDLE;
	overlays_.clear();
	overlay_target_ = OverlayTarget();
	dump_slot_ = -1;
	next_ = 0;
	ctx_ = VkCtx();
}

void
PreviewRenderer::collect_dump()
{
	// The slot's fence has signalled: the read-back is complete. The worker
	// copies and encodes straight from the mapped buffer (no 18 MB copy on the
	// render thread); a new dump waits until it is done (dump_workers_).
	const uint8_t *src = (const uint8_t *)dump_buf_.mapped;
	const bool bgra = format_ == VK_FORMAT_B8G8R8A8_SRGB || format_ == VK_FORMAT_B8G8R8A8_UNORM;
	const uint32_t w = dump_w_, h = dump_h_;
	const std::string path = dump_path_;
	dump_slot_ = -1;
	dump_workers_++;
	std::thread([this, src, w, h, path, bgra]() {
		std::vector<uint8_t> px((size_t)w * h * 4);
		std::memcpy(px.data(), src, px.size());
		for (size_t i = 0; i < px.size(); i += 4) {
			if (bgra) {
				std::swap(px[i], px[i + 2]);
			}
			px[i + 3] = 255;
		}
		const int ok = stbi_write_png(path.c_str(), (int)w, (int)h, 4, px.data(), (int)w * 4);
		LOGW("preview: debug dump %ux%u -> %s (%s)", w, h, path.c_str(), ok ? "written" : "FAILED");
		dump_workers_--;
	}).detach();
}

uint32_t
PreviewRenderer::begin_frame(VkCommandBuffer *out_cmd)
{
	const uint32_t slot = next_;
	next_ = (next_ + 1) % frames_;
	vkWaitForFences(ctx_.device, 1, &fences_[slot], VK_TRUE, UINT64_MAX);
	later_.frame_begun(); // this slot's last use completed: older retirements may go
	if (dump_slot_ == (int)slot) {
		collect_dump();
	}
	vkResetCommandBuffer(cmds_[slot], 0);
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmds_[slot], &bi);
	if (queries_ != VK_NULL_HANDLE) {
		if (ts_written_[slot]) {
			uint64_t t[2] = {};
			if (vkGetQueryPoolResults(ctx_.device, queries_, 2 * slot, 2, sizeof t, t, sizeof(uint64_t),
			                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
			    t[1] > t[0]) {
				prof_gpu_ns_ += (int64_t)((double)(t[1] - t[0]) * ts_period_ns_);
				prof_gpu_n_++;
			}
		}
		ts_written_[slot] = false;
		vkCmdResetQueryPool(cmds_[slot], queries_, 2 * slot, 2);
		vkCmdWriteTimestamp(cmds_[slot], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, 2 * slot);
	}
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
	auto make = [&](VkFormat f, VkRenderPass rp, VkImageView *view, VkFramebuffer *fb) -> bool {
		VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		vi.image = image;
		vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vi.format = f;
		vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		if (vkCreateImageView(ctx_.device, &vi, nullptr, view) != VK_SUCCESS) {
			return false;
		}
		VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		fi.renderPass = rp;
		fi.attachmentCount = 1;
		fi.pAttachments = view;
		fi.width = w;
		fi.height = h;
		fi.layers = 1;
		return vkCreateFramebuffer(ctx_.device, &fi, nullptr, fb) == VK_SUCCESS;
	};
	Target t;
	if (!make(format_, render_pass_, &t.view, &t.fb)) {
		return nullptr;
	}
	if (overlay_pass_ != VK_NULL_HANDLE && !make(unorm_format_, overlay_pass_, &t.unorm_view, &t.unorm_fb)) {
		// The overlay's pipelines are built for the UNORM pass; without the view
		// it is skipped on this image rather than drawn through a mismatched pass.
		LOGW("preview: no UNORM view of a swapchain image: no overlay on it");
		t.unorm_view = VK_NULL_HANDLE;
		t.unorm_fb = VK_NULL_HANDLE;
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
                                   const char *dump_path)
{
	VkDevice d = ctx_.device;
	const int64_t to0 = os_now_ns();
	for (EyeOverlay *o : overlays_) {
		o->prepare(cmd, slot); // uploads: outside any render pass
	}
	prof_overlay_ns_ += os_now_ns() - to0;
	const Target *t = target_for(image, image_w, image_h);
	if (t == nullptr) {
		vkEndCommandBuffer(cmd);
		waits_.clear(); // not submitted: the callers handle their own sync
		wait_stages_.clear();
		signals_.clear();
		return false;
	}

	// An imported hardware buffer: the layout with its conversion's sampler.
	const bool ext =
	    pair != nullptr && (pair->kind == PixelKind::External || pair->kind == PixelKind::ExternalRaw);
	if (ext && !ensure_external(pair->ycbcr_sampler, pair->ycbcr_gen)) {
		// No pipeline for this conversion: black this frame, and the caller
		// (take_external_failure) reloads the clip on the CPU path.
		LOGW("preview: no pipeline for the imported frames' conversion: the CPU path instead");
		ext_failed_ = true;
		pair = nullptr;
	}
	VkDescriptorSet(*sets)[2] = ext ? ext_sets_ : eye_sets_;
	const VkPipeline pipe = ext ? ext_pipe_ : eye_pipe_;
	const VkPipelineLayout pl = ext ? ext_pl_ : eye_pl_;

	// Eye descriptor sets of this slot (its previous use finished: begin_frame waited).
	if (pair != nullptr) {
		// The RAW pair's map (ignored by the shader for the other kinds, but bound).
		std::memcpy(rect_ubo_[slot].mapped, &pair->rect, sizeof(RectifyUniforms));
		VkDescriptorBufferInfo ubo = {rect_ubo_[slot].buffer, 0, sizeof(RectifyUniforms)};
		VkDescriptorImageInfo infos[4] = {};
		VkWriteDescriptorSet w[6] = {};
		uint32_t nw = 0;
		for (uint32_t e = 0; e < 2; e++) {
			w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
			w[nw].dstSet = sets[slot][e];
			w[nw].dstBinding = 2;
			w[nw].descriptorCount = 1;
			w[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			w[nw].pBufferInfo = &ubo;
			nw++;
		}
		uint32_t ni = 0;
		for (uint32_t e = 0; e < 2; e++) {
			for (uint32_t b = 0; b < 2; b++) {
				VkImageView v = b == 0 ? pair->eye[e].plane0 : pair->eye[e].plane1;
				if (v == VK_NULL_HANDLE) {
					v = pair->eye[e].plane0; // RGBA: binding 1 unused but must be valid
				}
				infos[ni] = {ext ? VK_NULL_HANDLE : sampler_, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
				w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
				w[nw].dstSet = sets[slot][e];
				w[nw].dstBinding = b;
				w[nw].descriptorCount = 1;
				w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				w[nw].pImageInfo = &infos[ni];
				nw++;
				ni++;
			}
		}
		vkUpdateDescriptorSets(d, nw, w, 0, nullptr);
	}

	const uint32_t views = std::min(tiles.view_count, 2u);
	VkRect2D eye_rect[2];
	for (uint32_t v = 0; v < views; v++) {
		const uint32_t tx = tiles.cols ? v % tiles.cols : 0;
		const uint32_t ty = tiles.cols ? v / tiles.cols : 0;
		eye_rect[v] = {{(int32_t)(tx * tiles.tile_w), (int32_t)(ty * tiles.tile_h)}, {tiles.tile_w, tiles.tile_h}};
	}

	// Pass 1: the stereo picture.
	VkClearValue clear = {};
	clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = render_pass_;
	rb.framebuffer = t->fb;
	rb.renderArea = {{0, 0}, {image_w, image_h}};
	rb.clearValueCount = 1;
	rb.pClearValues = &clear;
	vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
	for (uint32_t v = 0; v < views && pair != nullptr; v++) {
		VkViewport vpt = {(float)eye_rect[v].offset.x, (float)eye_rect[v].offset.y, (float)tiles.tile_w,
		                  (float)tiles.tile_h, 0.0f, 1.0f};
		vkCmdSetViewport(cmd, 0, 1, &vpt);
		vkCmdSetScissor(cmd, 0, 1, &eye_rect[v]);
		const EyeSampling &es = mapping.eye[v];
		const SampledEye &src = pair->eye[es.source_half];
		EyePush p = {};
		p.rowS[0] = es.a[0];
		p.rowS[1] = es.a[1];
		p.rowS[2] = es.a[2];
		p.rowS[3] = es.clip[0]; // the common window's frame (view_math.h); 0.5 = the whole tile
		p.rowT[0] = es.a[3];
		p.rowT[1] = es.a[4];
		p.rowT[2] = es.a[5];
		p.rowT[3] = es.clip[1];
		p.clip_c[0] = es.clip_c[0];
		p.clip_c[1] = es.clip_c[1];
		p.rect[0] = src.uv_offset[0];
		p.rect[1] = src.uv_offset[1];
		p.rect[2] = src.uv_scale[0];
		p.rect[3] = src.uv_scale[1];
		p.flags[0] = pair->kind == PixelKind::Rgba || pair->kind == PixelKind::External ? 1
		             : pair->kind == PixelKind::Nv12Raw     ? 2
		             : pair->kind == PixelKind::Nv12Video   ? 3
		             : pair->kind == PixelKind::ExternalRaw ? 4
		                                                    : 0;
		p.flags[1] = srgb_ ? 1 : 0;
		p.flags[2] = (int32_t)std::lround((1.0f - std::min(1.0f, std::max(0.0f, picture_gain_))) * 1024.0f);
		if (pair->kind == PixelKind::ExternalRaw) {
			// The eye's own buffer: rectified in the shader, then eyeRect + eyeRotation.
			p.flags[3] = (int32_t)es.source_half;
			for (int i = 0; i < 3; i++) {
				p.rowU[i] = src.buf_a[i];
				p.rowV[i] = src.buf_a[3 + i];
			}
			p.rect[0] = src.lo[0];
			p.rect[1] = src.lo[1];
			p.rect[2] = src.hi[0];
			p.rect[3] = src.hi[1];
		}
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &sets[slot][es.source_half], 0,
		                        nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
		vkCmdDraw(cmd, 3, 1, 0, 0);
	}
	const bool overlay_in_own_pass = overlay_pass_ != VK_NULL_HANDLE && t->unorm_fb != VK_NULL_HANDLE;
	if (overlay_pass_ == VK_NULL_HANDLE) {
		for (EyeOverlay *o : overlays_) {
			for (uint32_t v = 0; v < views; v++) {
				o->draw_eye(cmd, slot, v, eye_rect[v]);
			}
		}
	}
	vkCmdEndRenderPass(cmd);

	// Pass 2: the overlay through the UNORM view (blends in the encoded space).
	if (!overlays_.empty() && overlay_in_own_pass) {
		rb.renderPass = overlay_pass_;
		rb.framebuffer = t->unorm_fb;
		rb.clearValueCount = 0;
		rb.pClearValues = nullptr;
		vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
		for (EyeOverlay *o : overlays_) {
			for (uint32_t v = 0; v < views; v++) {
				o->draw_eye(cmd, slot, v, eye_rect[v]);
			}
		}
		vkCmdEndRenderPass(cmd);
	}

	// Debug dump: read the composed tiles back; collected when this slot comes round.
	if (dump_path != nullptr && dump_slot_ < 0 && dump_workers_.load() == 0) {
		const uint32_t w = std::min(image_w, tiles.tile_w * std::max(1u, std::min(views, tiles.cols)));
		const uint32_t h = std::min(image_h, tiles.tile_h * std::max(1u, tiles.rows));
		const VkDeviceSize need = (VkDeviceSize)w * h * 4;
		if (dump_buf_.size < need) {
			vk_destroy_buffer(ctx_, &dump_buf_);
			vk_create_host_buffer(ctx_, need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dump_buf_);
		}
		if (dump_buf_.mapped != nullptr) {
			vk_image_barrier(cmd, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
			                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
			VkBufferImageCopy r = {};
			r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
			r.imageExtent = {w, h, 1};
			vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dump_buf_.buffer, 1, &r);
			vk_image_barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			                 VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
			dump_slot_ = (int)slot;
			dump_w_ = w;
			dump_h_ = h;
			dump_path_ = dump_path;
		}
	}

	if (queries_ != VK_NULL_HANDLE) {
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, 2 * slot + 1);
		ts_written_[slot] = true;
	}
	vkEndCommandBuffer(cmd);
	vkResetFences(d, 1, &fences_[slot]);
	const int64_t tq0 = os_now_ns();
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cmd;
	si.waitSemaphoreCount = (uint32_t)waits_.size();
	si.pWaitSemaphores = waits_.data();
	si.pWaitDstStageMask = wait_stages_.data();
	si.signalSemaphoreCount = (uint32_t)signals_.size();
	si.pSignalSemaphores = signals_.data();
	const VkResult r = vkQueueSubmit(ctx_.queue, 1, &si, fences_[slot]);
	prof_queue_ns_ += os_now_ns() - tq0;
	waits_.clear();
	wait_stages_.clear();
	signals_.clear();
	if (r != VK_SUCCESS) {
		LOGE("preview: vkQueueSubmit -> %d", (int)r); // (extra sync was cleared above: not signalled)
		return false;
	}
	return true;
}

void
PreviewRenderer::take_profile(float *gpu_ms, float *overlay_ms, float *queue_ms, uint32_t frames)
{
	*gpu_ms = prof_gpu_n_ ? (float)(prof_gpu_ns_ / 1e6 / prof_gpu_n_) : 0.0f;
	*overlay_ms = frames ? (float)(prof_overlay_ns_ / 1e6 / frames) : 0.0f;
	*queue_ms = frames ? (float)(prof_queue_ns_ / 1e6 / frames) : 0.0f;
	prof_gpu_ns_ = prof_overlay_ns_ = prof_queue_ns_ = 0;
	prof_gpu_n_ = 0;
}

} // namespace dxrcam
