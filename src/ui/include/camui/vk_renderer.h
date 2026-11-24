// camui Vulkan backend: records a camui::DrawList into a caller-supplied
// command buffer and render pass. No window, swapchain or queue ownership.
//
// Per frame (see README.md "Integrating it in the host"):
//   const DrawList &dl = ui.update(state, now);
//   renderer.prepare(cmd, frame_slot, dl, ui);   // OUTSIDE a render pass
//   vkCmdBeginRenderPass(...);                   // the host's pass
//   ... host draws the camera picture ...
//   renderer.draw(cmd, frame_slot, left_eye_rect);
//   renderer.draw(cmd, frame_slot, right_eye_rect);  // same UI, zero disparity
//   vkCmdEndRenderPass(...);
//
// Host contract (asserted where Vulkan lets us, documented where it cannot):
//  * frame_slot: one per frame in flight, [0, frames_in_flight). prepare()
//    for slot N may only be called once the GPU has finished the previous
//    submission that used slot N (the host waits that slot's fence anyway
//    before reusing its command buffer). Everything per-slot (instance
//    buffer, staging rows, descriptor sets) relies on it.
//  * The render pass: draw() is recorded in `render_pass`/`subpass`, whose
//    colour attachment 0 receives the UI (any other colour attachments are
//    left untouched: write mask 0), at `samples`. The pipeline is built for
//    that render pass; when the host's pass changes (new format, new sample
//    count, recreated swapchain with a new pass) call set_render_pass().
//  * draw() leaves dynamic state changed: it binds its pipeline, vertex
//    buffer and descriptor set, sets the viewport and scissor to the target
//    rect and pushes its constants. A host that draws after it re-binds its
//    pipeline and re-sets viewport/scissor (Vulkan has no state to restore
//    from).
//  * Colour encoding: the mock-ups were blended in sRGB-encoded space (a
//    browser). Exact fidelity needs a UNORM view of the target (on an OpenXR
//    swapchain: create it with XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT and make
//    a UNORM view of the _SRGB image). Drawing into an _SRGB view instead:
//    set target_srgb, so the shader writes linear values and the hardware
//    encodes them — colours of opaque elements then match, but every
//    translucent element (scrims, anti-aliased edges, text) blends in linear
//    light: scrims look lighter and text thinner than the approved renders.
//    Without target_srgb an _SRGB target double-encodes every colour (the
//    rail scrim over black reads (84,90,107) instead of (22,26,37)).
#pragma once

#include "camui/camui.h"

#include <vulkan/vulkan.h>

#include <vector>

namespace camui {

class VkRenderer {
public:
	static constexpr uint32_t kMaxFramesInFlight = 8;
	static constexpr uint32_t kMaxSlots = 8;  // image slots: 0 = atlas, 1..7 host images

	struct Config {
		VkPhysicalDevice physical_device = VK_NULL_HANDLE;
		VkDevice device = VK_NULL_HANDLE;
		VkRenderPass render_pass = VK_NULL_HANDLE;  // the pass draw() is recorded in
		uint32_t subpass = 0;
		uint32_t color_attachment_count = 1;  // of that subpass; the UI writes attachment 0
		VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
		bool target_srgb = false;  // attachment 0's view is an *_SRGB format (see above)
		uint32_t frames_in_flight = 2;  // frame_slot ranges over [0, frames_in_flight)
		VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
	};

	VkRenderer() = default;
	~VkRenderer() { destroy(); }
	VkRenderer(const VkRenderer &) = delete;
	VkRenderer &operator=(const VkRenderer &) = delete;

	// false on an invalid Config or a Vulkan failure (log it once, run without UI).
	bool init(const Config &cfg);
	void destroy();  // the device must be idle

	// The host's render pass changed: rebuild the pipeline for it. The old
	// pipeline is destroyed once every frame slot has been prepared again.
	bool set_render_pass(VkRenderPass render_pass, uint32_t subpass, uint32_t color_attachment_count,
	                     VkSampleCountFlagBits samples, bool target_srgb);

	// Bind a host image (the last-capture thumbnail) to slot 1..kMaxSlots-1.
	// `srgb_view`: the view is an *_SRGB format (sampling decodes to linear).
	// VK_NULL_HANDLE unbinds: prims for that slot are then not drawn at all
	// (the UI's own placeholder under them shows), never atlas contents.
	// Takes effect for a frame slot at its next prepare(). The host keeps a
	// replaced view alive until every frame slot has been prepared once more
	// (frames_in_flight frames).
	bool set_image(uint32_t slot, VkImageView view,
	               VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, bool srgb_view = false);

	// Outside any render pass: upload the atlas rows rasterized since the
	// last successful upload and this frame's prims. On success clears the
	// UI's atlas dirty range; on failure keeps it (retried next frame).
	bool prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, Ui &ui);
	// Same for a DrawList built elsewhere; the caller clears the dirty range on true.
	bool prepare(VkCommandBuffer cmd, uint32_t frame_slot, const DrawList &dl, const AtlasView &atlas);

	// Inside the render pass: draw the prepared frame into `target` (pixels
	// of the framebuffer). The DrawList's width x height is scaled to the
	// target; for crisp text lay the UI out at the target's own pixel size.
	void draw(VkCommandBuffer cmd, uint32_t frame_slot, const VkRect2D &target);

	// Live object counts (tests: nothing may grow under churn).
	struct Stats {
		uint32_t descriptor_sets = 0, retired_pending = 0, pipelines = 0;
		VkDeviceSize staging_bytes = 0;
	};
	Stats stats() const;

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
		VkDescriptorSet sets[kMaxSlots] = {};
		uint64_t set_version[kMaxSlots] = {};  // the binding each set holds
		bool slot_srgb[kMaxSlots] = {};
		bool slot_bound[kMaxSlots] = {};
	};
	struct Slot {
		VkImageView view = VK_NULL_HANDLE;
		VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		bool srgb = false;
		uint64_t version = 1;
	};
	struct Retired {
		VkPipeline pipeline = VK_NULL_HANDLE;
		VkImage image = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		uint32_t prepares_left = 0;
	};

	bool make_buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage);
	void free_buffer(Buffer &b);
	uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags props) const;
	bool make_pipeline();
	bool fail_init();
	bool make_atlas(int size);
	void retire(const Retired &r);
	void collect();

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
	uint64_t atlas_version_ = 1;  // bumps when the atlas image is replaced
	bool atlas_ready_ = false;
	Slot slots_[kMaxSlots];
	std::vector<Frame> frames_;
	std::vector<Retired> retired_;
	VkPhysicalDeviceMemoryProperties mem_props_{};
};

}  // namespace camui
