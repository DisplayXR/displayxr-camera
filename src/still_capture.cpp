// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Stills, see still_capture.h.
 */

#include "still_capture.h"

#include "capture_geometry.h"
#include "capture_meta.h"
#include "file_util.h"
#include "jpeg_encode.h"
#include "log.h"
#include "mono_clock.h"
#include "pixel_aspect.h"
#include "thumbnail.h"

#include "dxrmedia/stills.h"

#include <openxr/openxr.h>
#include <openxr/XR_DXR_stereo_camera.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <new>

namespace dxrcam {

namespace {

// How long the full-resolution still is waited for, and what ends the wait early:
// still_logic.h kStillMaxWaitNs / still_wait_verdict. The shutter's sound and tap
// fire at the press; the "Saving full resolution…" notice covers the wait.

int64_t
now_ns()
{
	return mono_now_ns();
}

bool
create_target(const VkCtx &c, uint32_t w, uint32_t h, VkImage *img, VkDeviceMemory *mem, VkImageView *view)
{
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = VK_FORMAT_R8G8B8A8_UNORM;
	ii.extent = {w, h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(c.device, &ii, nullptr, img) != VK_SUCCESS) {
		return false;
	}
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(c.device, *img, &mr);
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = mr.size;
	ai.memoryTypeIndex = vk_find_memory_type(c.phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c.device, &ai, nullptr, mem) != VK_SUCCESS) {
		return false;
	}
	vkBindImageMemory(c.device, *img, *mem, 0);
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = *img;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = VK_FORMAT_R8G8B8A8_UNORM;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	return vkCreateImageView(c.device, &vi, nullptr, view) == VK_SUCCESS;
}

} // namespace

bool
StillCapture::init(const VkCtx &ctx, CameraFeed *camera, const CaptureHost *host, uint32_t slots)
{
	ctx_ = ctx;
	camera_ = camera;
	host_ = host;
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(ctx.phys, &props);
	max_dim_ = props.limits.maxImageDimension2D;
	(void)slots; // one job at a time: one command buffer, descriptor slot 0
	pass_ok_ = pass_.init(ctx, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1);
	VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pi.queueFamilyIndex = ctx.queue_family;
	VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	ai.commandBufferCount = 1;
	ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	pass_ok_ = pass_ok_ && vkCreateCommandPool(ctx.device, &pi, nullptr, &pool_) == VK_SUCCESS &&
	           ((ai.commandPool = pool_), vkAllocateCommandBuffers(ctx.device, &ai, &cmd_) == VK_SUCCESS) &&
	           vkCreateFence(ctx.device, &fi, nullptr, &fence_) == VK_SUCCESS;
	gpu_broken_ = false;
	if (!pass_ok_) {
		LOGW("still: the GPU pass could not be created: stills are rectified on the CPU");
	}
	quit_ = false;
	thread_ = std::thread(&StillCapture::run, this);
	return true;
}

void
StillCapture::destroy()
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		quit_ = true; // a still in progress finishes (a job no frame will record goes to the CPU)
	}
	cv_.notify_all();
	if (thread_.joinable()) {
		thread_.join();
	}
	free_gpu();
	if (pass_ok_) {
		pass_.destroy();
	}
	pass_ok_ = false;
	if (!gpu_broken_) { // (a submission that never completed keeps them: leaked, never freed under the GPU)
		if (fence_ != VK_NULL_HANDLE) {
			vkDestroyFence(ctx_.device, fence_, nullptr);
		}
		if (pool_ != VK_NULL_HANDLE) {
			vkDestroyCommandPool(ctx_.device, pool_, nullptr);
		}
	}
	fence_ = VK_NULL_HANDLE;
	pool_ = VK_NULL_HANDLE;
	cmd_ = VK_NULL_HANDLE;
	std::lock_guard<std::mutex> lk(mutex_);
	gate_.reset();
	queue_.clear();
	pending_ = full_pending_ = 0;
}

bool
StillCapture::shoot(const ShotContext &ctx)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (!still_queue_accepts(pending_)) {
		LOGW("still: the shutter was pressed with %d photos outstanding: refused", pending_);
		return false;
	}
	queue_.push_back(ctx);
	pending_++;
	if (ctx.full_resolution) {
		full_pending_++;
	}
	if (pending_ > 1) {
		LOGW("still: queued behind %d photo(s) being saved (%s)", pending_ - 1, ctx.full_resolution ? "Full" : "Fast");
	}
	cv_.notify_all();
	return true;
}

int
StillCapture::pending() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return pending_;
}

std::string
StillCapture::saving_notice(int64_t now_ns) const
{
	int full;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		full = full_pending_;
	}
	const int64_t t0 = wait_t0_ns_.load();
	return still_saving_notice(full, t0 != 0 ? now_ns - t0 : 0);
}

void
StillCapture::free_gpu()
{
	// Worker (or destroy): only when nothing is or will be submitted with them.
	if (target_view_ != VK_NULL_HANDLE) {
		pass_.forget(target_view_);
		vkDestroyImageView(ctx_.device, target_view_, nullptr);
	}
	if (target_ != VK_NULL_HANDLE) {
		vkDestroyImage(ctx_.device, target_, nullptr);
	}
	if (target_mem_ != VK_NULL_HANDLE) {
		vkFreeMemory(ctx_.device, target_mem_, nullptr);
	}
	target_view_ = VK_NULL_HANDLE;
	target_ = VK_NULL_HANDLE;
	target_mem_ = VK_NULL_HANDLE;
	vk_destroy_image(ctx_, &y_);
	vk_destroy_image(ctx_, &uv_);
	vk_destroy_buffer(ctx_, &staging_);
	vk_destroy_buffer(ctx_, &readback_);
}

void
StillCapture::submit()
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (!gate_.begin_record()) {
		return;
	}
	auto give_back = [&](const char *why) {
		// Nothing was submitted: nothing is pending on the job's memory (review 2 #2).
		vkResetCommandBuffer(cmd_, 0);
		gate_.submitted(false);
		gate_.cancel();
		LOGW("still: %s: the CPU rectifies it", why);
		cv_.notify_all();
	};
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (vkResetCommandBuffer(cmd_, 0) != VK_SUCCESS || vkBeginCommandBuffer(cmd_, &bi) != VK_SUCCESS) {
		give_back("its command buffer could not be begun");
		return;
	}
	vk_record_upload(cmd_, staging_.buffer, 0, y_row_, &y_);
	vk_record_upload(cmd_, staging_.buffer, uv_off_, uv_row_, &uv_);
	if (!pass_.record(cmd_, 0, draw_)) {
		vkEndCommandBuffer(cmd_);
		give_back("the GPU pass could not be recorded");
		return;
	}
	VkBufferImageCopy r = {};
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent = {draw_.target_w, draw_.target_h, 1};
	vkCmdCopyImageToBuffer(cmd_, target_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.buffer, 1, &r);
	VkBufferMemoryBarrier b = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
	b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.buffer = readback_.buffer;
	b.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &b, 0,
	                     nullptr);
	if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
		give_back("its command buffer could not be ended");
		return;
	}
	vkResetFences(ctx_.device, 1, &fence_);
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cmd_;
	if (vkQueueSubmit(ctx_.queue, 1, &si, fence_) != VK_SUCCESS) {
		give_back("its submission failed");
		return;
	}
	gate_.submitted(true);
	cv_.notify_all();
}

bool
StillCapture::prepare_gpu(const CpuStereoFrame &f, const Rectification &rect, const StoredWindow &win, bool turn180,
                          std::string *why)
{
	const uint32_t W = f.width / 2, H = f.height;
	const uint32_t OW = win.out_w, OH = win.out_h; // one stored eye
	if (!pass_ok_) {
		*why = "no GPU pass";
		return false;
	}
	if (f.gpu || f.data.size() == 0) {
		*why = "the frame's pixels are on the GPU only (hardware-buffer stream)";
		return false;
	}
	if (f.width > max_dim_ || f.height > max_dim_) {
		*why = "the frame is larger than the GPU's image limit";
		return false;
	}
	const size_t ysz = (size_t)f.y_pitch * H;
	const size_t uvsz = (size_t)f.uv_pitch * ((H + 1) / 2);
	const size_t uv_off = (ysz + 255) & ~(size_t)255;
	if (gpu_broken_) {
		*why = "an earlier GPU job never completed";
		return false;
	}
	free_gpu();
	if (!vk_create_host_buffer(ctx_, uv_off + uvsz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging_) ||
	    !vk_create_readback_buffer(ctx_, (VkDeviceSize)OW * 2 * OH * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback_) ||
	    !vk_create_sampled_image(ctx_, f.width, H, VK_FORMAT_R8_UNORM, &y_) ||
	    !vk_create_sampled_image(ctx_, W, (H + 1) / 2, VK_FORMAT_R8G8_UNORM, &uv_) ||
	    !create_target(ctx_, OW * 2, OH, &target_, &target_mem_, &target_view_)) {
		free_gpu();
		*why = "no GPU memory for it";
		return false;
	}
	std::memcpy(staging_.mapped, f.data.data(), ysz);
	std::memcpy((uint8_t *)staging_.mapped + uv_off, f.data.data() + f.uv_offset, uvsz);
	std::lock_guard<std::mutex> lk(mutex_);
	uv_off_ = uv_off;
	y_row_ = f.y_pitch;
	uv_row_ = f.uv_pitch / 2;
	draw_ = CapturePass::Draw();
	draw_.y = y_.view;
	draw_.uv = uv_.view;
	rectify_uniforms(rect, &draw_.rect);
	draw_.target_image = target_;
	draw_.target = target_view_;
	draw_.target_w = OW * 2;
	draw_.target_h = OH;
	draw_.eye_w = OW;
	draw_.eye_h = OH;
	for (uint32_t e = 0; e < 2; e++) {
		draw_.map[e] = stored_eye_map(e, win, turn180);
	}
	gate_.reset();
	gate_.post();
	return true;
}

bool
StillCapture::render(const CpuStereoFrame &f, const Rectification &rect, const StoredWindow &win, bool turn180,
                     Rendered *out, std::string *why)
{
	const uint32_t W = f.width / 2, H = f.height;
	const uint32_t OW = win.out_w, OH = win.out_h; // one stored eye (the whole rectified eye, or its cut)
	if (f.gpu || f.data.size() == 0) {
		*why = "the frame's pixels are on the GPU only (hardware-buffer stream)";
		return false;
	}
	std::string gwhy;
	const int64_t t0 = now_ns();
	if (!quit_ && prepare_gpu(f, rect, win, turn180, &gwhy)) {
		// Wait for a frame to take it (1.5 s), then for the GPU (5 s).
		bool done = false, cancelled = false;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
			while (gate_.state() == GpuJobGate::State::Ready && !quit_ &&
			       cv_.wait_until(lk, deadline) != std::cv_status::timeout) {
			}
			if (gate_.state() == GpuJobGate::State::Ready || gate_.state() == GpuJobGate::State::Cancelled) {
				cancelled = gate_.cancel() || gate_.state() == GpuJobGate::State::Cancelled;
				gwhy = quit_ ? "the app is closing" : "no frame took the GPU work within 1.5 s (the app left the foreground?)";
			}
		}
		if (!cancelled) {
			// Submitted (the render thread submits right after taking it): wait on
			// the job's own fence. The GPU runs it whether frames continue or not.
			{
				std::unique_lock<std::mutex> lk(mutex_);
				cv_.wait_for(lk, std::chrono::milliseconds(500), [this] {
					return gate_.state() == GpuJobGate::State::Submitted ||
					       gate_.state() == GpuJobGate::State::Cancelled;
				});
				if (gate_.state() != GpuJobGate::State::Submitted) {
					cancelled = gate_.state() == GpuJobGate::State::Cancelled || gate_.cancel();
					gwhy = "the GPU job was not submitted";
				}
			}
			if (!cancelled) {
				const VkResult w = vkWaitForFences(ctx_.device, 1, &fence_, VK_TRUE, 5000000000ULL);
				if (w == VK_SUCCESS) {
					std::lock_guard<std::mutex> lk(mutex_);
					done = gate_.gpu_done();
				} else {
					// Submitted but never finished (a GPU fault): its objects are still
					// pending; leak them, and never use this command buffer again.
					LOGW("still: the GPU work did not finish within 5 s (%d): its memory is not freed; the CPU "
					     "rectifies this and every later still", (int)w);
					gpu_broken_ = true;
					staging_ = VkBufferMem();
					readback_ = VkBufferMem();
					y_ = uv_ = VkImageMem();
					target_ = VK_NULL_HANDLE;
					target_mem_ = VK_NULL_HANDLE;
					target_view_ = VK_NULL_HANDLE;
					gwhy = "the GPU work did not finish";
				}
			}
		}
		if (done) {
			vk_invalidate(ctx_, readback_);
			out->px = (const uint8_t *)readback_.mapped;
			out->stride = OW * 2 * 4;
			out->gpu = true;
			LOGI("still: GPU rectification %ux%u x2 (of %ux%u) in %.0f ms (queue to event)", OW, OH, W, H,
			     (now_ns() - t0) / 1e6);
			return true;
		}
		free_gpu();
	}
	// The CPU path: the same map (thumbnail.h).
	LOGW("still: rectifying on the CPU (%s)", gwhy.c_str());
	const int64_t c0 = now_ns();
	try {
		out->cpu.assign((size_t)OW * 2 * 4 * OH, 0);
	} catch (const std::bad_alloc &) {
		*why = "no memory for the CPU rectification";
		return false;
	}
	Nv12Image img{f.data.data(), f.data.data() + f.uv_offset, f.y_pitch, f.uv_pitch, W, H};
	const uint32_t threads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
	if (!rectify_to_rgba(img, rect, win, turn180, out->cpu.data(), OW * 2 * 4, threads)) {
		*why = "the CPU rectification refused the frame";
		return false;
	}
	out->px = out->cpu.data();
	out->stride = OW * 2 * 4;
	out->gpu = false;
	LOGW("still: CPU rectification %ux%u x2 in %.0f ms (%u threads)", OW, OH, (now_ns() - c0) / 1e6, threads);
	return true;
}

void
StillCapture::run()
{
	for (;;) {
		ShotContext ctx;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			cv_.wait(lk, [this] { return quit_.load() || !queue_.empty(); });
			if (queue_.empty()) {
				return; // quit, nothing pending
			}
			ctx = queue_.front();
			queue_.pop_front();
		}
		// At the tear-down the photos still queued are saved too, each from its
		// stream frame at once (still_wait_verdict: TearingDown).
		take(ctx);
		std::lock_guard<std::mutex> lk(mutex_);
		pending_--;
		if (ctx.full_resolution) {
			full_pending_--;
		}
	}
}

void
StillCapture::take(const ShotContext &ctx)
{
	const int64_t t0 = now_ns();
	// Past the camera (settled_count()): once per still, whichever way it ends.
	struct Settle
	{
		std::atomic<uint32_t> &n;
		bool done = false;
		void
		now()
		{
			if (!done) {
				done = true;
				n++;
			}
		}
		~Settle()
		{
			now();
		}
	} settle{settled_};
	auto fail = [&](const std::string &why) {
		LOGW("still: NOT saved: %s", why.c_str());
		if (host_->feedback) {
			host_->feedback(CaptureFeedback::Failed);
		}
	};
	bool turn180 = false;
	if (!storable_rotation(ctx.rotation_cw, &turn180)) {
		fail("the pair is turned a quarter (no stereo pair to store upright)");
		return;
	}

	// 1. Full: the full-resolution still, for as long as the runtime is taking it
	//    (still_logic.h: a failure, a closed stream or the tear-down end it early).
	//    Fast (capture_settings.h): the stream frame on screen, at once.
	StillResult still;
	std::string why = "Fast photo size: the stream frame";
	const uint64_t ticket = ctx.full_resolution ? camera_->request_still(&why) : 0;
	bool got = false;
	if (ticket != 0) {
		const int64_t w0 = now_ns();
		wait_t0_ns_ = w0;
		StillWait verdict = StillWait::Wait;
		for (;;) {
			if (camera_->take_still(ticket, &still)) {
				got = true;
				break;
			}
			verdict = still_wait_verdict(now_ns() - w0, quit_.load());
			if (verdict != StillWait::Wait) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		wait_t0_ns_ = 0;
		if (!got) {
			camera_->cancel_still(ticket);
			why = still_wait_why(verdict);
		} else if (!still.ok) {
			why = still.error;
		}
	}
	const int64_t t_still = now_ns();
	settle.now();
	const bool still_ok = got && still.ok && still.frame != nullptr;
	const bool same_stream = still_ok && ctx.frame && still.stream_generation == ctx.frame->id.generation;

	// 2. Its rectification (the viewfinder's, carried to the still's size).
	Rectification still_rect;
	std::string how;
	bool still_usable = false;
	if (same_stream) {
		const uint32_t W = still.frame->width / 2, H = still.frame->height;
		if (!same_field_of_view(W, H, ctx.frame->width / 2, ctx.frame->height)) {
			// Never crop (camera_modes.h): a still of another field of view than the
			// stream's is not stored (it never should come: the request names one).
			char b[128];
			std::snprintf(b, sizeof(b), "the still (%ux%u per eye) is not the stream's field of view (%ux%u)", W, H,
			              ctx.frame->width / 2, ctx.frame->height);
			how = b;
		} else if (still.raw) {
			const Rectification view = ctx.frame->rect ? *ctx.frame->rect : Rectification();
			still_usable = still_rectification(view, still.raw_cal, W, H, &still_rect, &how);
			if (still.refinement.paused) {
				// Spec v9 §5.9: the runtime could not measure (GPU-only frames): say so, not "not valid".
				how += still.refinement.from_memory ? "; vertical refinement paused: the last fit read for this camera"
				                                    : "; vertical refinement paused (nothing fitted yet)";
			}
		} else {
			still_rect = identity_rectification(still.rect_cal, W, H);
			how = "the runtime's rectified still";
			still_usable = true;
		}
	}
	// A hardware-buffer stream frame has no CPU pixels: the still API is the only source then.
	StillChoice choice = choose_still_source(still_ok, same_stream, still_usable, ctx.frame != nullptr && !ctx.frame->gpu,
	                                         still_ok && same_stream && !still_usable ? how : why);

	// 3. Rectify (GPU, else CPU); a full-resolution still that cannot be rendered falls back too.
	Rendered px;
	std::shared_ptr<const CpuStereoFrame> frame;
	Rectification rect;
	bool app_rect = false;
	RectifiedCalibration runtime_cal;
	RawCalibration raw_store;
	CaptureResult result;
	if (choice.source == StillSource::FullResolution) {
		frame = still.frame;
		rect = still_rect;
		app_rect = still.raw;
		runtime_cal = still.rect_cal;
		raw_store = still.raw_cal;
		result = still.result;
		LOGW("still: full resolution %ux%u per eye in %.0f ms (%s); %s", frame->width / 2, frame->height,
		     still.latency_ms,
		     (still.source_flags & XR_STEREO_CAMERA_STILL_SOURCE_LOSSY_BIT_DXR) ? "LOSSY source" : "lossless source",
		     how.c_str());
		std::string rwhy;
		if (!render(*frame, rect, aspect_window(frame->width / 2, frame->height, ctx.crop_aspect), turn180, &px,
		            &rwhy)) {
			choice.source = ctx.frame ? StillSource::StreamFrame : StillSource::None;
			choice.why = "the full-resolution still could not be rendered: " + rwhy;
		}
	}
	if (choice.source == StillSource::StreamFrame) {
		if (ctx.full_resolution) {
			LOGW("still: storing the stream frame on screen instead of a full-resolution still: %s", choice.why.c_str());
		} else {
			LOGW("still: Fast: the stream frame on screen");
		}
		frame = ctx.frame;
		if (frame->pixel_aspect != 1.0f && frame->rect == nullptr) {
			// A half side-by-side camera: the file needs square pixels (pixel_aspect.h).
			if (auto sq = square_pixels(*frame)) {
				LOGW("still: half side by side: each eye stretched from %ux%u to %ux%u, every row kept",
				     frame->width / 2, frame->height, sq->width / 2, sq->height);
				frame = sq;
			} else {
				fail("the camera's pixels are not square and could not be made so");
				return;
			}
		}
		result = frame->result;
		runtime_cal = frame->calib;
		app_rect = frame->rect != nullptr;
		if (app_rect) {
			rect = *frame->rect;
			raw_store = ctx.cs_matches ? ctx.cs.raw_calib : RawCalibration(); // extrinsics only from its own stream
		} else {
			rect = identity_rectification(frame->calib, frame->width / 2, frame->height);
		}
		std::string rwhy;
		if (!render(*frame, rect, aspect_window(frame->width / 2, frame->height, ctx.crop_aspect), turn180, &px,
		            &rwhy)) {
			fail("the stream frame could not be rendered either: " + rwhy);
			free_gpu();
			return;
		}
	}
	if (choice.source == StillSource::None) {
		fail("no still (" + choice.why + ") and no stream frame either");
		return;
	}
	const bool full = choice.source == StillSource::FullResolution;
	// RW x RH: the rectified eye; W x H: the stored eye, the whole of it or the
	// part the filling viewfinder showed (the same window on both eyes).
	const uint32_t RW = frame->width / 2, RH = frame->height;
	const StoredWindow win = aspect_window(RW, RH, ctx.crop_aspect);
	const uint32_t W = win.out_w, H = win.out_h;
	const int64_t t_px = now_ns();

	// 4. Two JPEGs (in parallel), the thumbnail.
	std::vector<uint8_t> left_jpeg, right_jpeg;
	bool plat_l = false, plat_r = false;
	std::thread enc_r([&] { encode_jpeg(px.px + (size_t)W * 4, W, H, px.stride, 95, &right_jpeg, &plat_r); });
	encode_jpeg(px.px, W, H, px.stride, 95, &left_jpeg, &plat_l);
	enc_r.join();
	std::vector<uint8_t> thumb;
	uint32_t th = 0;
	downscale_rgba(px.px, W, H, px.stride, 256, &thumb, &th);
	free_gpu(); // the read-back (if any) is no longer needed
	px.cpu.clear();
	px.cpu.shrink_to_fit();
	const int64_t t_jpeg = now_ns();
	if (left_jpeg.empty() || right_jpeg.empty()) {
		fail("JPEG encoding failed");
		return;
	}

	// 5. Metadata, in the STORED orientation and geometry.
	const StoredGeometry geo =
	    stored_geometry(app_rect ? &rect : nullptr, runtime_cal, RW, RH, win, turn180);
	// The convergence was measured on the frame on screen: carry it to these pixels (review #9).
	const StoredGeometry shown = stored_geometry(ctx.frame->rect.get(), ctx.frame->calib, ctx.frame->width / 2,
	                                             ctx.frame->height, full_window(ctx.frame->width / 2, ctx.frame->height),
	                                             false);
	// The stream frame: the same pixels, so only its window counts (1 unless its sides were cut).
	const double k = full ? disparity_scale(shown.source, geo.stored) : window_disparity_scale(win, RW);
	const Rectification rect_file = turn180 ? rectification_turned_180(rect) : rect;
	RawCalibration raw_file;
	const bool have_raw = app_rect && raw_store.valid;
	if (have_raw) {
		raw_file = turn180 ? raw_calibration_turned_180(raw_store) : raw_store;
	}
	CaptureFacts f;
	f.make = host_->make;
	f.model = host_->model;
	f.software = host_->software;
	f.time = ctx.time;
	f.front = ctx.frame->id.facing == Facing::Front; // the frame on screen's own stream
	f.external = ctx.frame->external;
	f.rectified = !f.external || ctx.frame->rectified;
	f.camera_name = ctx.cs_matches ? ctx.cs.camera.name : std::string();
	f.eye_w = W;
	f.eye_h = H;
	f.stored = geo.stored; // invalid when unknown (no calibration): nothing invented (review #11)
	f.baseline_mm = geo.baseline_mm;
	f.turn180 = turn180;
	f.rect = have_raw ? &rect_file : nullptr; // the runtime's rectification has no rotations to report
	f.raw = have_raw ? &raw_file : nullptr;
	f.calibration_generation = ctx.frame->calib_generation;
	f.calibration_source = have_raw ? raw_file.source : ctx.frame->calib.source;
	f.conv = rescaled(ctx.conv, k);
	f.result = turn180 ? result_turned_180(result) : result;
	f.focus_calibration = ctx.cs_matches ? ctx.cs.caps.focus_calibration : 0; // unknown lens units: no distance
	f.pixel_source = full ? "still" : "stream";
	f.lossy = full ? ((still.source_flags & XR_STEREO_CAMERA_STILL_SOURCE_LOSSY_BIT_DXR) ? 1 : 0) : -1;
	const dxrmedia::StillMeta meta = still_meta_of(f);

	dxrmedia::StillInputs in;
	in.left = left_jpeg;
	in.right = right_jpeg;
	std::vector<uint8_t> file;
	std::string err;
	dxrmedia::StillWriteReport rep;
	if (!dxrmedia::write_still(in, meta, file, &err, &rep)) {
		fail("write_still: " + err);
		return;
	}
	for (const std::string &w : rep.warnings) {
		LOGW("still: dxrmedia: %s", w.c_str());
	}

	// 6. App-private file first; the gallery only gets a finished one.
	//    The file is created new or not at all: a name another capture took
	//    (another window of the app included) moves on to the next one.
	std::string name, path;
	bool written = false;
	for (uint32_t n = 0; n < 1000 && !written; n++) {
		name = capture_file_name(ctx.time, false, n);
		path = host_->dir + "/" + name;
		bool exists = false;
		written = write_new_file(path, file, &exists);
		if (!written && !exists) {
			break;
		}
	}
	if (!written) {
		fail("cannot write " + path);
		return;
	}
	const int64_t t_end = now_ns();
	if (W != RW || H != RH) {
		LOGW("still: cut to the screen's shape as framed: %ux%u of %ux%u per eye (the same window on both eyes)", W, H,
		     RW, RH);
	}
	LOGW("still: saved %s (%.2f MB, %ux%u per eye, %s, %s rectification, turned %d, disparity scale %.5f): shutter -> "
	     "pixels %.0f ms, rectify %.0f ms, JPEG x2 %.0f ms (%s), write %.0f ms, total %.0f ms",
	     name.c_str(), file.size() / 1048576.0, W, H, f.pixel_source.c_str(), px.gpu ? "GPU" : "CPU", (int)turn180, k,
	     (t_still - t0) / 1e6, (t_px - t_still) / 1e6, (t_jpeg - t_px) / 1e6,
	     plat_l && plat_r ? "platform encoder" : "stb fallback", (t_end - t_jpeg) / 1e6, (t_end - ctx.t_ns) / 1e6);
	if (host_->thumbnail) {
		host_->thumbnail(path, std::move(thumb), 256, th);
	}
	if (host_->publish) {
		PublishRequest pr;
		pr.path = path;
		pr.display_name = name;
		pr.mime = "image/jpeg";
		pr.video = false;
		pr.date_taken_ms = ctx.time.unix_s * 1000;
		host_->publish(pr);
	}
}

} // namespace dxrcam
