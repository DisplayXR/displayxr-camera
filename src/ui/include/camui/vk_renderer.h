// camui Vulkan backend: records a camui::DrawList into a caller-supplied
// command buffer and render pass. No window, swapchain or queue ownership.
//
// Per frame (see README.md):
//   const DrawList &dl = ui.update(state, now);
//   renderer.prepare(cmd, frame_slot, dl, ui);   // OUTSIDE a render pass
//   vkCmdBeginRenderPass(...);                   // the host's pass
//   ... host draws the camera picture ...
//   renderer.draw(cmd, frame_slot, left_eye_rect);
//   renderer.draw(cmd, frame_slot, right_eye_rect);  // same UI, zero disparity
//   vkCmdEndRenderPass(...);
#pragma once

#include "camui/camui.h"

#include <vulkan/vulkan.h>

#include <vector>

namespace camui {

class VkRenderer {
public:
	struct Config {
		VkPhysicalDevice physical_device = VK_NULL_HANDLE;
		VkDevice device = VK_NULL_HANDLE;
		VkRenderPass render_pass = VK_NULL_HANDLE;  // the pass draw() is recorded in
		uint32_t subpass = 0;
		VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
		uint32_t frames_in_flight = 2;  // frame_slot ranges over [0, frames_in_flight)
		VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
	};

	VkRenderer() = default;
	~VkRenderer() { destroy(); }
	VkRenderer(const VkRenderer &) = delete;
	VkRenderer &operator=(const VkRenderer &) = delete;

	bool init(const Config &cfg);
	void destroy();  // the device must be idle

	// Bind a host image (e.g. the last-capture thumbnail) to a slot >= 1.
	// The view must stay valid, in `layout`, while frames using it run.
	bool set_image(uint32_t slot, VkImageView view,
	               VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

	// Outside any render pass: upload the atlas rows the UI rasterized since
	// the last call and this frame's prims. Clears the UI's atlas dirty range.
	bool prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, Ui &ui);
	// Same, for a DrawList built elsewhere (atlas from `atlas`).
	bool prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, const AtlasView &atlas);

	// Inside the render pass: draw the prepared frame into `target` (pixels
	// of the framebuffer). The DrawList's width x height is scaled to the
	// target; for crisp text lay the UI out at the target's own pixel size.
	void draw(VkCommandBuffer cmd, uint32_t frame_slot, const VkRect2D &target);

private:
	struct Buffer {
		VkBuffer buf = VK_NULL_HANDLE;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		void *map = nullptr;
		VkDeviceSize size = 0;
	};
	struct Frame {
		Buffer instances;
		Buffer staging;
		uint32_t count = 0;
		float width = 0, height = 0;
		std::vector<std::pair<uint32_t, uint32_t>> runs;  // (image slot, prim count)
	};

	bool make_buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage);
	void free_buffer(Buffer &b);
	uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags props) const;
	bool make_atlas(int size);
	VkDescriptorSet descriptor_for(uint32_t slot);

	Config cfg_{};
	VkPipelineLayout layout_ = VK_NULL_HANDLE;
	VkPipeline pipeline_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
	VkDescriptorPool pool_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkImage atlas_ = VK_NULL_HANDLE;
	VkDeviceMemory atlas_mem_ = VK_NULL_HANDLE;
	VkImageView atlas_view_ = VK_NULL_HANDLE;
	int atlas_size_ = 0;
	uint64_t atlas_gen_ = 0;
	bool atlas_ready_ = false;
	struct Slot {
		VkImageView view = VK_NULL_HANDLE;
		VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		VkDescriptorSet set = VK_NULL_HANDLE;
		bool dirty = true;
	};
	std::vector<Slot> slots_;
	std::vector<Frame> frames_;
	VkPhysicalDeviceMemoryProperties mem_props_{};
};

}  // namespace camui
