// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Stills, see still_capture.h.
 */

#include "still_capture.h"

#include "capture_geometry.h"
#include "capture_meta.h"
#include "jpeg_encode.h"
#include "log.h"
#include "thumbnail.h"

#include "dxrmedia/stills.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <cstring>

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

bool
write_file(const std::string &path, const std::vector<uint8_t> &bytes)
{
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) {
		return false;
	}
	size_t done = 0;
	while (done < bytes.size()) {
		const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
		if (n <= 0) {
			close(fd);
			unlink(path.c_str());
			return false;
		}
		done += (size_t)n;
	}
	const bool ok = fsync(fd) == 0;
	close(fd);
	if (!ok) {
		unlink(path.c_str());
	}
	return ok;
}

} // namespace

bool
StillCapture::init(const VkCtx &ctx, CameraStream *camera, const CaptureHost *host, uint32_t slots)
{
	ctx_ = ctx;
	camera_ = camera;
	host_ = host;
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(ctx.phys, &props);
	max_dim_ = props.limits.maxImageDimension2D;
	pass_ok_ = pass_.init(ctx, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slots);
	if (!pass_ok_) {
		LOGW("still: the GPU pass could not be created: stills are not available");
	}
	quit_ = false;
	thread_ = std::thread(&StillCapture::run, this);
	return pass_ok_;
}

void
StillCapture::destroy()
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		quit_ = true;
		if (gpu_ == Gpu::InFlight || gpu_ == Gpu::Ready) {
			gpu_ = Gpu::Done; // the device is idle (tear-down): nothing more will run
		}
	}
	cv_.notify_all();
	if (thread_.joinable()) {
		thread_.join();
	}
	std::lock_guard<std::mutex> lk(mutex_);
	free_gpu_locked();
	vk_destroy_buffer(ctx_, &readback_);
	if (pass_ok_) {
		pass_.destroy();
	}
	pass_ok_ = false;
	gpu_ = Gpu::Idle;
	busy_ = false;
	have_shot_ = false;
}

void
StillCapture::shoot(const ShotContext &ctx)
{
	if (busy_.exchange(true)) {
		LOGW("still: the shutter was pressed while a still is being taken: ignored");
		return;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	shot_ = ctx;
	have_shot_ = true;
	cv_.notify_all();
}

void
StillCapture::free_gpu_locked()
{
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
}

void
StillCapture::record(VkCommandBuffer cmd, uint32_t slot)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (gpu_ == Gpu::Free) {
		free_gpu_locked(); // here: the pass' framebuffer cache is render-thread state
		gpu_ = Gpu::Idle;
		return;
	}
	if (gpu_ != Gpu::Ready) {
		return;
	}
	vk_record_upload(cmd, staging_.buffer, 0, y_row_, &y_);
	vk_record_upload(cmd, staging_.buffer, uv_off_, uv_row_, &uv_);
	if (!pass_.record(cmd, slot, draw_)) {
		LOGW("still: the GPU pass could not be recorded");
		gpu_ = Gpu::Done;
		draw_.target = VK_NULL_HANDLE; // tells the worker it failed
		cv_.notify_all();
		return;
	}
	VkBufferImageCopy r = {};
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent = {draw_.target_w, draw_.target_h, 1};
	vkCmdCopyImageToBuffer(cmd, target_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.buffer, 1, &r);
	VkBufferMemoryBarrier b = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
	b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.buffer = readback_.buffer;
	b.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &b, 0,
	                     nullptr);
	gpu_slot_ = slot;
	gpu_t0_ = now_ns();
	gpu_ = Gpu::InFlight;
}

void
StillCapture::slot_done(uint32_t slot)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (gpu_ == Gpu::InFlight && slot == gpu_slot_) {
		gpu_ms_ = (now_ns() - gpu_t0_) / 1000000;
		gpu_ = Gpu::Done;
		cv_.notify_all();
	}
}

bool
StillCapture::prepare_gpu(const CpuStereoFrame &f, const Rectification &rect, bool turn180, std::string *why)
{
	const uint32_t W = f.width / 2, H = f.height;
	if (!pass_ok_) {
		*why = "no GPU pass";
		return false;
	}
	if (f.width > max_dim_ || f.height > max_dim_) {
		*why = "the frame is larger than the GPU's image limit";
		return false;
	}
	// Staging: Y rows then CbCr rows, as the frame has them (pitches kept).
	const size_t ysz = (size_t)f.y_pitch * H;
	const size_t uvsz = (size_t)f.uv_pitch * ((H + 1) / 2);
	const size_t uv_off = (ysz + 255) & ~(size_t)255;
	std::lock_guard<std::mutex> lk(mutex_);
	free_gpu_locked();
	const VkDeviceSize rb_size = (VkDeviceSize)f.width * H * 4;
	if (readback_.buffer != VK_NULL_HANDLE && readback_.size < rb_size) {
		vk_destroy_buffer(ctx_, &readback_);
	}
	if (!vk_create_host_buffer(ctx_, uv_off + uvsz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging_) ||
	    (readback_.buffer == VK_NULL_HANDLE &&
	     !vk_create_readback_buffer(ctx_, rb_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback_)) ||
	    !vk_create_sampled_image(ctx_, f.width, H, VK_FORMAT_R8_UNORM, &y_) ||
	    !vk_create_sampled_image(ctx_, W, (H + 1) / 2, VK_FORMAT_R8G8_UNORM, &uv_) ||
	    !create_target(ctx_, f.width, H, &target_, &target_mem_, &target_view_)) {
		free_gpu_locked();
		*why = "out of GPU memory for the still";
		return false;
	}
	std::memcpy(staging_.mapped, f.data.data(), ysz);
	std::memcpy((uint8_t *)staging_.mapped + uv_off, f.data.data() + f.uv_offset, uvsz);
	uv_off_ = uv_off;
	y_row_ = f.y_pitch;
	uv_row_ = f.uv_pitch / 2;
	draw_ = CapturePass::Draw();
	draw_.y = y_.view;
	draw_.uv = uv_.view;
	rectify_uniforms(rect, &draw_.rect);
	draw_.target_image = target_;
	draw_.target = target_view_;
	draw_.target_w = f.width;
	draw_.target_h = H;
	draw_.eye_w = W;
	draw_.eye_h = H;
	for (uint32_t e = 0; e < 2; e++) {
		draw_.map[e] = stored_eye_map(e, W, H, rect.width, rect.height, turn180);
	}
	gpu_ = Gpu::Ready;
	return true;
}

void
StillCapture::run()
{
	for (;;) {
		ShotContext ctx;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			cv_.wait(lk, [this] { return quit_.load() || have_shot_; });
			if (quit_) {
				return;
			}
			ctx = shot_;
			shot_ = ShotContext();
			have_shot_ = false;
		}
		take(ctx);
		busy_ = false;
	}
}

void
StillCapture::take(const ShotContext &ctx)
{
	const int64_t t0 = now_ns();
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

	// 1. The full-resolution still, or the stream frame on screen.
	StillResult still;
	std::string why;
	const uint64_t ticket = camera_->request_still(&why);
	if (ticket != 0) {
		const int64_t deadline = now_ns() + 2500000000LL;
		bool got = false;
		while (!quit_ && now_ns() < deadline) {
			if (camera_->take_still(ticket, &still)) {
				got = true;
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		if (!got) {
			camera_->cancel_still(ticket);
			why = quit_ ? "shutting down" : "no still within 2.5 s";
		} else if (!still.ok) {
			why = still.error;
		}
	}
	if (quit_) {
		return;
	}
	if (ticket != 0 && still.ok && ctx.frame && still.stream_generation != ctx.frame->id.generation) {
		still.ok = false; // the camera changed between the shutter and the still
		why = "the still came from another stream than the frame on screen";
	}
	const bool use_still = ticket != 0 && still.ok && still.frame != nullptr;
	const int64_t t_still = now_ns();
	if (host_->feedback) {
		host_->feedback(CaptureFeedback::StillTaken); // the moment is captured: sound + tap now
	}

	std::shared_ptr<const CpuStereoFrame> frame;
	Rectification rect;
	const RawCalibration *raw = nullptr;
	RawCalibration raw_store;
	std::string how;
	CaptureResult result;
	uint32_t generation = 0;
	double baseline = 0;
	if (use_still) {
		frame = still.frame;
		result = still.result;
		generation = ctx.frame ? ctx.frame->calib_generation : 0;
		const uint32_t W = still.frame->width / 2, H = still.frame->height;
		if (still.raw) {
			const Rectification view = ctx.frame && ctx.frame->rect ? *ctx.frame->rect : Rectification();
			if (!still_rectification(view, still.raw_cal, W, H, &rect, &how)) {
				fail("the still cannot be rectified: " + how);
				return;
			}
			raw_store = still.raw_cal;
			raw = &raw_store;
		} else {
			rect = identity_rectification(still.rect_cal, W, H);
			how = "the runtime's rectified still";
		}
		baseline = still.raw ? rect.baseline_mm : still.rect_cal.baseline_mm;
		LOGW("still: full resolution %ux%u per eye in %.0f ms (%s); %s", W, H, still.latency_ms,
		     (still.source_flags & XR_STEREO_CAMERA_STILL_SOURCE_LOSSY_BIT_DXR) ? "LOSSY source" : "lossless source",
		     how.c_str());
	} else {
		if (ctx.frame == nullptr) {
			fail("no still (" + why + ") and no stream frame either");
			return;
		}
		LOGW("still: no full-resolution still (%s): storing the stream frame on screen", why.c_str());
		frame = ctx.frame;
		result = frame->result;
		generation = frame->calib_generation;
		const uint32_t W = frame->width / 2, H = frame->height;
		if (frame->rect) {
			rect = *frame->rect;
			raw_store = ctx.cs_matches ? ctx.cs.raw_calib : RawCalibration();
			raw = raw_store.valid ? &raw_store : nullptr; // extrinsics only from the frame's own stream
			how = "the viewfinder's rectification";
		} else {
			rect = identity_rectification(frame->calib, W, H);
			how = "the runtime's rectified frame";
		}
		baseline = frame->rect ? rect.baseline_mm : frame->calib.baseline_mm;
	}
	const uint32_t W = frame->width / 2, H = frame->height;

	// 2. Rectify both eyes on the GPU (the render thread records it).
	if (!prepare_gpu(*frame, rect, turn180, &why)) {
		fail(why);
		return;
	}
	{
		std::unique_lock<std::mutex> lk(mutex_);
		cv_.wait_for(lk, std::chrono::seconds(5), [this] { return gpu_ == Gpu::Done || quit_.load(); });
		if (gpu_ != Gpu::Done || draw_.target == VK_NULL_HANDLE) {
			const bool timed_out = gpu_ != Gpu::Done;
			gpu_ = timed_out ? gpu_ : Gpu::Free;
			lk.unlock();
			if (!quit_) {
				fail(timed_out ? "the GPU work did not finish within 5 s" : "the GPU pass failed");
			}
			return;
		}
	}
	const int64_t t_gpu = now_ns();
	vk_invalidate(ctx_, readback_);
	const uint8_t *px = (const uint8_t *)readback_.mapped;
	const uint32_t stride = W * 2 * 4;

	// 3. Two JPEGs (in parallel), the thumbnail.
	std::vector<uint8_t> left_jpeg, right_jpeg;
	bool plat_l = false, plat_r = false;
	std::thread enc_r([&] { encode_jpeg(px + (size_t)W * 4, W, H, stride, 95, &right_jpeg, &plat_r); });
	encode_jpeg(px, W, H, stride, 95, &left_jpeg, &plat_l);
	enc_r.join();
	std::vector<uint8_t> thumb;
	uint32_t th = 0;
	downscale_rgba(px, W, H, stride, 256, &thumb, &th);
	{
		std::lock_guard<std::mutex> lk(mutex_);
		gpu_ = Gpu::Free; // the render thread frees the GPU objects
		vk_destroy_buffer(ctx_, &readback_); // ~100 MB: not kept between stills
	}
	const int64_t t_jpeg = now_ns();
	if (left_jpeg.empty() || right_jpeg.empty()) {
		fail("JPEG encoding failed");
		return;
	}

	// 4. Metadata, in the STORED orientation.
	const Rectification rect_file = turn180 ? rectification_turned_180(rect) : rect;
	RawCalibration raw_file;
	if (raw != nullptr) {
		raw_file = turn180 ? raw_calibration_turned_180(*raw) : *raw;
	}
	CaptureFacts f;
	f.make = host_->make;
	f.model = host_->model;
	f.software = host_->software;
	f.time = ctx.time;
	f.front = ctx.frame && ctx.frame->id.facing == Facing::Front; // the frame on screen's own stream
	f.camera_name = ctx.cs_matches ? ctx.cs.camera.name : std::string();
	f.eye_w = W;
	f.eye_h = H;
	f.stored = stored_pinhole(rect, W, H, turn180);
	f.baseline_mm = baseline;
	f.turn180 = turn180;
	const bool app_rectified = raw != nullptr;
	f.rect = app_rectified ? &rect_file : nullptr; // the runtime's rectification has no rotations to report
	f.raw = app_rectified ? &raw_file : nullptr;
	f.calibration_generation = generation;
	f.conv = ctx.conv;
	f.result = turn180 ? result_turned_180(result) : result;
	f.focus_calibration = ctx.cs_matches ? ctx.cs.caps.focus_calibration : 0; // unknown lens units: no distance
	f.pixel_source = use_still ? "still" : "stream";
	f.lossy = use_still ? ((still.source_flags & XR_STEREO_CAMERA_STILL_SOURCE_LOSSY_BIT_DXR) ? 1 : 0) : -1;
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

	// 5. App-private file first; the gallery only gets a finished one.
	std::string name, path;
	for (uint32_t n = 0; n < 100; n++) {
		name = capture_file_name(ctx.time, false, n);
		path = host_->dir + "/" + name;
		if (access(path.c_str(), F_OK) != 0) {
			break;
		}
	}
	if (!write_file(path, file)) {
		fail("cannot write " + path);
		return;
	}
	const int64_t t_end = now_ns();
	LOGW("still: saved %s (%.2f MB, %ux%u per eye, %s, turned %d): shutter -> pixels %.0f ms, GPU round trip %lld ms "
	     "(record -> slot done), JPEG x2 %.0f ms (%s), write %.0f ms, total %.0f ms",
	     name.c_str(), file.size() / 1048576.0, W, H, f.pixel_source.c_str(), (int)turn180, (t_still - t0) / 1e6,
	     (long long)gpu_ms_, (t_jpeg - t_gpu) / 1e6, plat_l && plat_r ? "platform encoder" : "stb fallback",
	     (t_end - t_jpeg) / 1e6, (t_end - ctx.t_ns) / 1e6);
	if (host_->thumbnail) {
		host_->thumbnail(std::move(thumb), 256, th);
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
