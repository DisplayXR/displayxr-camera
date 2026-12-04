// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "gpu_pair_source.h"

#include "log.h"
#include "preview_renderer.h"
#include "stereo_rectify.h"

#include "fullscreen.vert.h"
#include "luma.frag.h"

#include <android/hardware_buffer.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace dxrcam {

namespace {

int64_t
now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

} // namespace

//! std140, shaders/luma.frag Params.
struct GpuPairSource::LumaParams
{
	float mapU[2][4];
	float mapV[2][4];
	float box[2][4];
	float weights[4];
	float scale[4];
	int32_t luma[4];
	int32_t patch0[4];
	int32_t patch1[4];
};
static_assert(sizeof(float) * 4 * 8 + sizeof(int32_t) * 4 * 3 == 176, "std140 packing of luma.frag Params");

bool
GpuPairSource::init(const VkCtx &ctx, CameraStream *camera, uint32_t slots)
{
	ctx_ = ctx;
	camera_ = camera;
	slots_ = std::min(slots, kMaxSlots);
	if (!ctx.ahb_import) {
		LOGW("gpu frames: not available (the device imports no hardware buffers)");
		return false;
	}
	if (!ahb_.init(ctx, &later_, slots_ + 1)) {
		return false;
	}
	ahb_.set_label("camera frames");
	ahb_.set_stated_colour(0, 0); // camera colour policy (ahb_import.h): stated, else suggested
	VkDevice d = ctx.device;
	if (ctx.sync_fd_import) {
		import_fd_ = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(d, "vkImportSemaphoreFdKHR");
	}
	if (ctx.sync_fd_export) {
		get_fd_ = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(d, "vkGetSemaphoreFdKHR");
		for (uint32_t s = 0; s < slots_ && get_fd_ != nullptr; s++) {
			VkExportSemaphoreCreateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
			ex.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
			VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
			si.pNext = &ex;
			if (vkCreateSemaphore(d, &si, nullptr, &release_sem_[s]) != VK_SUCCESS) {
				release_sem_[s] = VK_NULL_HANDLE;
			}
		}
	}

	// The luma pass: R8, every pixel written, ends ready for the copy.
	VkAttachmentDescription at = {};
	at.format = VK_FORMAT_R8_UNORM;
	at.samples = VK_SAMPLE_COUNT_1_BIT;
	at.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	at.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &ref;
	VkSubpassDependency dep[2] = {};
	// The previous pass's copy read the image (write-after-read).
	dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dep[0].dstSubpass = 0;
	dep[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[0].srcAccessMask = 0;
	dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	// The copy reads what the pass wrote.
	dep[1].srcSubpass = 0;
	dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	VkRenderPassCreateInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rp.attachmentCount = 1;
	rp.pAttachments = &at;
	rp.subpassCount = 1;
	rp.pSubpasses = &sub;
	rp.dependencyCount = 2;
	rp.pDependencies = dep;
	if (vkCreateRenderPass(d, &rp, nullptr, &luma_pass_) != VK_SUCCESS) {
		luma_pass_ = VK_NULL_HANDLE;
	}
	if (!vk_create_host_buffer(ctx_, sizeof(RectifyUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &luma_rect_ubo_) ||
	    !vk_create_host_buffer(ctx_, sizeof(LumaParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &luma_param_ubo_)) {
		luma_failed_ = true;
	}
	if (luma_pass_ == VK_NULL_HANDLE) {
		luma_failed_ = true;
	}
	// The keep copy: RGBA8 (the sampler's R'G'B' as they are, like the preview
	// reads them), every pixel written, ends ready for the preview to sample.
	at.format = VK_FORMAT_R8G8B8A8_UNORM;
	at.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	if (vkCreateRenderPass(d, &rp, nullptr, &keep_pass_) != VK_SUCCESS) {
		keep_pass_ = VK_NULL_HANDLE; // no copy: a switch shows black as before
	}
	if (!vk_create_host_buffer(ctx_, sizeof(RectifyUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &keep_rect_ubo_) ||
	    !vk_create_host_buffer(ctx_, sizeof(LumaParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &keep_param_ubo_)) {
		if (keep_pass_ != VK_NULL_HANDLE) {
			vkDestroyRenderPass(d, keep_pass_, nullptr);
			keep_pass_ = VK_NULL_HANDLE;
		}
	}
	ready_ = true;
	LOGW("gpu frames: ready (acquire fences waited on the %s, release fences %s)",
	     import_fd_ != nullptr ? "GPU" : "CPU (no sync_file import)",
	     release_sem_[0] != VK_NULL_HANDLE ? "exported from the GPU submission"
	                                       : "-1 after the GPU completed (no sync_file export)");
	return true;
}

void
GpuPairSource::destroy()
{
	if (!ready_) {
		return;
	}
	VkDevice d = ctx_.device;
	drop(VK_NULL_HANDLE); // the device is idle: no barrier needed, nothing reads it
	// Everything submitted completed (destroy's contract): the scheduler may release it all.
	camera_->gpu_completed(seq_);
	later_.flush();
	ahb_.destroy();
	destroy_luma_pipeline(true);
	if (luma_fb_ != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(d, luma_fb_, nullptr);
		luma_fb_ = VK_NULL_HANDLE;
	}
	vk_destroy_image(ctx_, &luma_img_);
	vk_destroy_buffer(ctx_, &luma_read_);
	vk_destroy_buffer(ctx_, &luma_rect_ubo_);
	vk_destroy_buffer(ctx_, &luma_param_ubo_);
	if (luma_pass_ != VK_NULL_HANDLE) {
		vkDestroyRenderPass(d, luma_pass_, nullptr);
		luma_pass_ = VK_NULL_HANDLE;
	}
	free_keep();
	later_.flush();
	vk_destroy_buffer(ctx_, &keep_rect_ubo_);
	vk_destroy_buffer(ctx_, &keep_param_ubo_);
	if (keep_pass_ != VK_NULL_HANDLE) {
		vkDestroyRenderPass(d, keep_pass_, nullptr);
		keep_pass_ = VK_NULL_HANDLE;
	}
	auto drop_sems = [&](std::vector<VkSemaphore> &v) {
		for (VkSemaphore s : v) {
			vkDestroySemaphore(d, s, nullptr);
		}
		v.clear();
	};
	drop_sems(free_sems_);
	drop_sems(waits_);
	for (uint32_t s = 0; s < kMaxSlots; s++) {
		drop_sems(slot_waits_[s]);
		if (release_sem_[s] != VK_NULL_HANDLE) {
			vkDestroySemaphore(d, release_sem_[s], nullptr);
			release_sem_[s] = VK_NULL_HANDLE;
		}
	}
	{
		std::lock_guard<std::mutex> lk(luma_mutex_);
		luma_state_ = LumaState::Idle;
		luma_.reset();
		focus_out_ = GpuFocusPatches();
		focus_fresh_ = false;
	}
	have_ = false;
	ready_ = false;
}

VkSemaphore
GpuPairSource::take_semaphore()
{
	if (!free_sems_.empty()) {
		VkSemaphore s = free_sems_.back();
		free_sems_.pop_back();
		return s;
	}
	VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	VkSemaphore s = VK_NULL_HANDLE;
	if (vkCreateSemaphore(ctx_.device, &si, nullptr, &s) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	return s;
}

void
GpuPairSource::frame_begun(uint32_t slot)
{
	if (!ready_ || slot >= slots_) {
		return;
	}
	later_.frame_begun();
	// This slot's previous submission completed: its acquire semaphores are free
	// again, the frames it read may be released, its luma read back.
	for (VkSemaphore s : slot_waits_[slot]) {
		free_sems_.push_back(s);
	}
	slot_waits_[slot].clear();
	if (slot_seq_[slot] > 0) {
		camera_->gpu_completed(slot_seq_[slot]);
	}
	if (keep_seq_ != 0 && !keep_done_ && slot_seq_[slot] >= keep_seq_) {
		// The keep copy completed (one queue: submissions complete in order).
		keep_done_ = true;
		camera_->gpu_kept(keep_serial_, true);
	}
	harvest(slot);
}

void
GpuPairSource::harvest(uint32_t slot)
{
	std::lock_guard<std::mutex> lk(luma_mutex_);
	if (luma_state_ == LumaState::InFlight && luma_slot_ == (int)slot) {
		luma_state_ = LumaState::Ready;
	}
}

bool
GpuPairSource::import_frame(const GpuStereoFrame &f, AhbImporter::Imported im[2], VkSampler *smp, uint64_t *gen)
{
	if (f.serial != set_serial_ || f.buffer_set != set_id_) {
		// A new stream or buffer set: the old images go once the frames in flight are done.
		if (set_serial_ != 0) {
			LOGW("gpu frames: new buffer set %llu (stream #%llu): re-imported", (unsigned long long)f.buffer_set,
			     (unsigned long long)f.serial);
		}
		ahb_.retire_all();
		set_serial_ = f.serial;
		set_id_ = f.buffer_set;
	}
	ahb_.set_stated_colour(f.xr_model, f.xr_range);
	uint64_t g[2] = {0, 0};
	VkSampler s[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
	for (int attempt = 0; attempt < 2; attempt++) {
		for (uint32_t e = 0; e < 2; e++) {
			if (!ahb_.import((AHardwareBuffer *)f.buffer[e], f.buffer_index[e], &im[e], &s[e], &g[e])) {
				return false;
			}
		}
		if (g[0] == g[1]) {
			*smp = s[0];
			*gen = g[0];
			return true;
		}
		// Eye 1 made a new conversion (its format differs from eye 0's): eye 0
		// again under it; a second difference = the eyes need two conversions.
	}
	LOGW("gpu frames: the two eyes' buffers need different Y'CbCr conversions");
	return false;
}

void
GpuPairSource::wait_acquire(const GpuStereoFrame &f)
{
	for (uint32_t e = 0; e < 2; e++) {
		const int fd = f.take_acquire_fd(e);
		if (fd < 0) {
			continue; // complete now
		}
		if (import_fd_ != nullptr) {
			VkSemaphore s = take_semaphore();
			if (s != VK_NULL_HANDLE) {
				VkImportSemaphoreFdInfoKHR ii = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
				ii.semaphore = s;
				ii.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
				ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
				ii.fd = fd;
				if (import_fd_(ctx_.device, &ii) == VK_SUCCESS) {
					waits_.push_back(s); // the fd belongs to the semaphore now
					continue;
				}
				free_sems_.push_back(s);
			}
		}
		// No GPU wait: on the CPU, bounded; the fd is still ours.
		if (!cpu_wait_logged_) {
			cpu_wait_logged_ = true;
			LOGW("gpu frames: acquire fences waited on the CPU (no sync_file import)");
		}
		struct pollfd p = {fd, POLLIN, 0};
		if (poll(&p, 1, 100) <= 0 && !wait_timeout_logged_) {
			wait_timeout_logged_ = true;
			LOGW("gpu frames: an acquire fence did not signal within 100 ms: shown anyway");
		}
		close(fd);
	}
}

void
GpuPairSource::barrier(VkCommandBuffer cmd, const AhbImporter::Imported im[2], bool acquire)
{
	std::vector<VkImage> v;
	for (uint32_t e = 0; e < 2; e++) {
		if (im[e].image != VK_NULL_HANDLE && !(e == 1 && im[1].image == im[0].image)) {
			v.push_back(im[e].image);
		}
	}
	barrier_images(cmd, v, acquire);
	auto &rec = acquire ? rec_acquire_ : rec_release_;
	rec.insert(rec.end(), v.begin(), v.end());
}

void
GpuPairSource::barrier_images(VkCommandBuffer cmd, const std::vector<VkImage> &images, bool acquire) const
{
	// The queue-family ownership transfer of the camera's buffers. Acquire: after
	// the semaphore wait (fragment stage) the image is ours, read-only; release:
	// back to the producer once the last read on this queue is done.
	if (images.empty()) {
		return;
	}
	std::vector<VkImageMemoryBarrier> b(images.size());
	uint32_t n = 0;
	for (VkImage img : images) {
		VkImageMemoryBarrier &x = b[n++];
		x = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		x.srcAccessMask = acquire ? 0 : VK_ACCESS_SHADER_READ_BIT;
		x.dstAccessMask = acquire ? VK_ACCESS_SHADER_READ_BIT : 0;
		x.oldLayout = acquire ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		x.newLayout = acquire ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
		x.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : ctx_.queue_family;
		x.dstQueueFamilyIndex = acquire ? ctx_.queue_family : VK_QUEUE_FAMILY_FOREIGN_EXT;
		x.image = img;
		x.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	}
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	                     acquire ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
	                     nullptr, 0, nullptr, n, b.data());
}

void
GpuPairSource::drop(VkCommandBuffer cmd)
{
	free_keep(); // the next stream delivers (or nothing is shown any more): the copy goes
	release_shown(cmd);
}

void
GpuPairSource::free_keep()
{
	if (keep_img_.image == VK_NULL_HANDLE && keep_serial_ == 0) {
		return;
	}
	const VkCtx c = ctx_;
	VkImageMem img = keep_img_;
	const VkFramebuffer fb = keep_fb_;
	auto f = [c, img, fb]() mutable {
		if (fb != VK_NULL_HANDLE) {
			vkDestroyFramebuffer(c.device, fb, nullptr);
		}
		vk_destroy_image(c, &img);
	};
	later_.retire(f, slots_ + 1); // the frames in flight may still sample it
	keep_img_ = VkImageMem();
	keep_fb_ = VK_NULL_HANDLE;
	keep_serial_ = 0;
	keep_recorded_ = false;
	keep_seq_ = 0;
	keep_done_ = false;
	keep_pair_ = RectifiedStereoPair();
}

void
GpuPairSource::release_shown(VkCommandBuffer cmd)
{
	if (!shown_) {
		have_ = false;
		return;
	}
	if (cmd != VK_NULL_HANDLE) {
		barrier(cmd, shown_im_, false);
		shown_->note_use(seq_ + 1); // the submission being recorded holds its release barrier
		stamped_ = true;
	}
	shown_.reset(); // the last reference hands it to the release scheduler
	shown_im_[0] = shown_im_[1] = AhbImporter::Imported();
	have_ = false;
	// No camera picture kept past its showing: the imported images (and this
	// app's references to the camera's buffers) go once the frames in flight
	// are done, not at the next stream's first frame.
	if (cmd != VK_NULL_HANDLE) {
		ahb_.retire_all();
	}
	set_serial_ = set_id_ = 0;
}

bool
GpuPairSource::prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out)
{
	if (!ready_ || slot >= slots_) {
		return false;
	}
	if (!redo_release_.empty() || !redo_acquire_.empty()) {
		// The last command buffer never reached the queue: its transfers again.
		barrier_images(cmd, redo_release_, false);
		barrier_images(cmd, redo_acquire_, true);
		rec_release_.insert(rec_release_.end(), redo_release_.begin(), redo_release_.end());
		rec_acquire_.insert(rec_acquire_.end(), redo_acquire_.begin(), redo_acquire_.end());
		redo_release_.clear();
		redo_acquire_.clear();
	}
	auto f = camera_->latest_gpu();
	if (!f) {
		// The stream closed for a reopen: the copy of its last frame stands in
		// for it while the camera holds that frame (CameraStream::held()).
		auto h = camera_->held();
		if (keep_done_ && h && h->gpu && h->id.generation == keep_pair_.id.generation) {
			release_shown(cmd);
			*out = keep_pair_;
			return true;
		}
	}
	if (!f || !f->meta || !f->meta->rect || f->serial == failed_serial_) {
		drop(cmd);
		return false;
	}
	if (f->serial != keep_serial_ && keep_serial_ != 0) {
		free_keep(); // a new GPU stream delivers
	}
	if (f != shown_) {
		const CpuStereoFrame &m = *f->meta;
		const Rectification &rect = *m.rect;
		const uint32_t eye_w = m.width / 2, eye_h = m.height;
		if (rect.width != eye_w || rect.height != eye_h) {
			LOGW("gpu frames: frame of mode %ux%u does not match its rectification (%ux%u): not shown", eye_w, eye_h,
			     rect.width, rect.height);
			failed_serial_ = f->serial;
			camera_->gpu_unusable(f->serial, "its rectification does not match the mode", false);
			drop(cmd);
			return false;
		}
		AhbImporter::Imported im[2];
		VkSampler smp = VK_NULL_HANDLE;
		uint64_t gen = 0;
		if (!import_frame(*f, im, &smp, &gen)) {
			failed_serial_ = f->serial;
			camera_->gpu_unusable(f->serial, "its buffers cannot be imported", true);
			drop(cmd);
			return false;
		}
		wait_acquire(*f);
		if (shown_) {
			barrier(cmd, shown_im_, false);
			shown_->note_use(seq_ + 1);
		}
		barrier(cmd, im, true);
		shown_ = f;
		shown_im_[0] = im[0];
		shown_im_[1] = im[1];

		pair_ = RectifiedStereoPair();
		pair_.kind = PixelKind::ExternalRaw;
		rectify_uniforms(rect, &pair_.rect);
		pair_.eye_w = eye_w;
		pair_.eye_h = eye_h;
		pair_.calib.valid = true;
		pair_.calib.eye_w = eye_w;
		pair_.calib.eye_h = eye_h;
		pair_.calib.fx = pair_.calib.fy = (float)rect.f;
		pair_.calib.cx_left = pair_.calib.cx_right = (float)rect.cx;
		pair_.calib.cy = (float)rect.cy;
		pair_.calib.baseline_mm = (float)rect.baseline_mm;
		pair_.calib.generation = rect.generation;
		pair_.time = m.time;
		pair_.id = m.id;
		pair_.ycbcr_sampler = smp;
		pair_.ycbcr_gen = gen;
		for (uint32_t e = 0; e < 2; e++) {
			SampledEye &se = pair_.eye[e];
			se.plane0 = se.plane1 = im[e].view;
			for (int i = 0; i < 6; i++) {
				se.buf_a[i] = f->map[e].a[i];
			}
			se.lo[0] = f->map[e].lo[0];
			se.lo[1] = f->map[e].lo[1];
			se.hi[0] = f->map[e].hi[0];
			se.hi[1] = f->map[e].hi[1];
		}
		have_ = true;
	}
	// Read by this submission (the preview, maybe the luma pass).
	shown_->note_use(seq_ + 1);
	stamped_ = true;
	record_luma(cmd, slot, *shown_, shown_im_);
	const uint64_t ask = camera_->gpu_keep_asked();
	if (ask != 0 && ask != keep_serial_) {
		// The worker closes this stream for a reopen once the frame on screen is ours.
		if (ask != shown_->serial || !record_keep(cmd, *shown_, shown_im_)) {
			keep_serial_ = ask;
			camera_->gpu_kept(ask, false);
		}
	}
	*out = pair_;
	return have_;
}

void
GpuPairSource::add_submit_sync(PreviewRenderer *r, uint32_t slot)
{
	if (!ready_ || slot >= slots_) {
		return;
	}
	for (VkSemaphore s : waits_) {
		r->add_wait(s, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	}
	signalled_[slot] = stamped_ && release_sem_[slot] != VK_NULL_HANDLE;
	if (signalled_[slot]) {
		r->add_signal(release_sem_[slot]);
	}
}

void
GpuPairSource::frame_submitted(uint32_t slot, bool submitted)
{
	if (!ready_ || slot >= slots_) {
		return;
	}
	if (keep_recorded_) {
		keep_recorded_ = false;
		if (submitted) {
			keep_seq_ = seq_ + 1; // numbered below
		} else {
			keep_serial_ = 0; // never ran: recorded again by the next prepare
		}
	}
	if (!submitted) {
		// Nothing reached the queue: the waits and the ownership transfers go
		// into the next submission; the stamps (seq_ + 1) name it too.
		signalled_[slot] = false;
		redo_acquire_.insert(redo_acquire_.end(), rec_acquire_.begin(), rec_acquire_.end());
		redo_release_.insert(redo_release_.end(), rec_release_.begin(), rec_release_.end());
		rec_acquire_.clear();
		rec_release_.clear();
		return;
	}
	rec_acquire_.clear();
	rec_release_.clear();
	seq_++;
	slot_seq_[slot] = seq_;
	slot_waits_[slot].insert(slot_waits_[slot].end(), waits_.begin(), waits_.end());
	waits_.clear();
	if (stamped_) {
		int fd = -1;
		if (signalled_[slot]) {
			VkSemaphoreGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
			gi.semaphore = release_sem_[slot];
			gi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
			if (get_fd_(ctx_.device, &gi, &fd) != VK_SUCCESS) {
				fd = -1;
				if (export_failed_++ == 0) {
					LOGW("gpu frames: release fence export failed: frames released after the GPU completed");
				}
			} else {
				exported_++;
			}
		}
		// -1 = none (or already signalled): the scheduler releases on completion.
		camera_->gpu_submitted(seq_, fd);
	}
	signalled_[slot] = false;
	stamped_ = false;
}

// ---------------------------------------------------------------------------
// The measurement luma (shaders/luma.frag)
// ---------------------------------------------------------------------------

void
GpuPairSource::destroy_luma_pipeline(bool now)
{
	VkDevice d = ctx_.device;
	const VkPipeline p = luma_pipe_;
	const VkPipeline kp = keep_pipe_;
	const VkDescriptorPool dp = luma_pool_;
	const VkPipelineLayout pl = luma_pl_;
	const VkDescriptorSetLayout dl = luma_layout_;
	auto f = [d, p, kp, dp, pl, dl] {
		if (p != VK_NULL_HANDLE) {
			vkDestroyPipeline(d, p, nullptr);
		}
		if (kp != VK_NULL_HANDLE) {
			vkDestroyPipeline(d, kp, nullptr);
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
	};
	if (now) {
		f();
	} else {
		later_.retire(f, slots_ + 1);
	}
	luma_pipe_ = VK_NULL_HANDLE;
	keep_pipe_ = VK_NULL_HANDLE;
	keep_set_ = VK_NULL_HANDLE;
	luma_pool_ = VK_NULL_HANDLE;
	luma_pl_ = VK_NULL_HANDLE;
	luma_layout_ = VK_NULL_HANDLE;
	luma_set_ = VK_NULL_HANDLE;
	luma_gen_ = 0;
}

bool
GpuPairSource::ensure_luma_pipeline(VkSampler ycbcr, uint64_t gen)
{
	if (luma_pipe_ != VK_NULL_HANDLE && gen == luma_gen_) {
		return true;
	}
	destroy_luma_pipeline(false); // the frames in flight may still use the old one
	VkDevice d = ctx_.device;
	VkSampler imm[1] = {ycbcr};
	VkDescriptorSetLayoutBinding b[4] = {};
	for (uint32_t i = 0; i < 4; i++) {
		b[i].binding = i;
		b[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		b[i].descriptorCount = 1;
		b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		b[i].pImmutableSamplers = i < 2 ? imm : nullptr;
	}
	VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 4;
	dl.pBindings = b;
	if (vkCreateDescriptorSetLayout(d, &dl, nullptr, &luma_layout_) != VK_SUCCESS) {
		luma_layout_ = VK_NULL_HANDLE;
		return false;
	}
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pli.setLayoutCount = 1;
	pli.pSetLayouts = &luma_layout_;
	if (vkCreatePipelineLayout(d, &pli, nullptr, &luma_pl_) != VK_SUCCESS) {
		luma_pl_ = VK_NULL_HANDLE;
		destroy_luma_pipeline(true);
		return false;
	}
	// A Y'CbCr sampler may take several descriptors (multi-planar): room for 3 each.
	// Two sets: the luma pass's and the keep copy's (each its own uniforms).
	VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * 2 * 3},
	                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * 2}};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpi.maxSets = 2;
	dpi.poolSizeCount = 2;
	dpi.pPoolSizes = ps;
	if (vkCreateDescriptorPool(d, &dpi, nullptr, &luma_pool_) != VK_SUCCESS) {
		luma_pool_ = VK_NULL_HANDLE;
		destroy_luma_pipeline(true);
		return false;
	}
	VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	ai.descriptorPool = luma_pool_;
	ai.descriptorSetCount = 1;
	ai.pSetLayouts = &luma_layout_;
	if (vkAllocateDescriptorSets(d, &ai, &luma_set_) != VK_SUCCESS) {
		destroy_luma_pipeline(true);
		return false;
	}
	if (vkAllocateDescriptorSets(d, &ai, &keep_set_) != VK_SUCCESS) {
		keep_set_ = VK_NULL_HANDLE; // no keep copy; the luma pass is unaffected
	}
	VkShaderModule vs = vk_shader(d, fullscreen_vert_data, sizeof(fullscreen_vert_data));
	VkShaderModule fs = vk_shader(d, luma_frag_data, sizeof(luma_frag_data));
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
	cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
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
	gp.layout = luma_pl_;
	gp.renderPass = luma_pass_;
	const VkResult r = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &luma_pipe_);
	if (r == VK_SUCCESS && keep_pass_ != VK_NULL_HANDLE && keep_set_ != VK_NULL_HANDLE) {
		// The keep copy: the same shader (luma.z = 1), RGBA, its own pass.
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
		                     VK_COLOR_COMPONENT_A_BIT;
		gp.renderPass = keep_pass_;
		if (vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &keep_pipe_) != VK_SUCCESS) {
			keep_pipe_ = VK_NULL_HANDLE;
		}
	}
	vkDestroyShaderModule(d, vs, nullptr);
	vkDestroyShaderModule(d, fs, nullptr);
	if (r != VK_SUCCESS) {
		luma_pipe_ = VK_NULL_HANDLE;
		destroy_luma_pipeline(true);
		return false;
	}
	luma_gen_ = gen;
	return true;
}

bool
GpuPairSource::ensure_luma_target(uint32_t w, uint32_t h)
{
	if (luma_img_.image != VK_NULL_HANDLE && luma_img_.w == w && luma_img_.h == h) {
		return true;
	}
	// Only called when no pass is in flight (state Idle): nothing uses the old ones.
	VkDevice d = ctx_.device;
	if (luma_fb_ != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(d, luma_fb_, nullptr);
		luma_fb_ = VK_NULL_HANDLE;
	}
	vk_destroy_image(ctx_, &luma_img_);
	vk_destroy_buffer(ctx_, &luma_read_);
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = VK_FORMAT_R8_UNORM;
	ii.extent = {w, h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(d, &ii, nullptr, &luma_img_.image) != VK_SUCCESS) {
		luma_img_.image = VK_NULL_HANDLE;
		return false;
	}
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(d, luma_img_.image, &mr);
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	mai.allocationSize = mr.size;
	mai.memoryTypeIndex = vk_find_memory_type(ctx_.phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(d, &mai, nullptr, &luma_img_.memory) != VK_SUCCESS ||
	    vkBindImageMemory(d, luma_img_.image, luma_img_.memory, 0) != VK_SUCCESS) {
		vk_destroy_image(ctx_, &luma_img_);
		return false;
	}
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = luma_img_.image;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = VK_FORMAT_R8_UNORM;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(d, &vi, nullptr, &luma_img_.view) != VK_SUCCESS) {
		vk_destroy_image(ctx_, &luma_img_);
		return false;
	}
	luma_img_.w = w;
	luma_img_.h = h;
	luma_img_.format = VK_FORMAT_R8_UNORM;
	VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	fi.renderPass = luma_pass_;
	fi.attachmentCount = 1;
	fi.pAttachments = &luma_img_.view;
	fi.width = w;
	fi.height = h;
	fi.layers = 1;
	if (vkCreateFramebuffer(d, &fi, nullptr, &luma_fb_) != VK_SUCCESS) {
		luma_fb_ = VK_NULL_HANDLE;
		vk_destroy_image(ctx_, &luma_img_);
		return false;
	}
	if (!vk_create_readback_buffer(ctx_, (VkDeviceSize)w * h, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &luma_read_)) {
		return false;
	}
	return true;
}

bool
GpuPairSource::ensure_keep_target(uint32_t w, uint32_t h)
{
	if (keep_img_.image != VK_NULL_HANDLE && keep_img_.w == w && keep_img_.h == h) {
		return true;
	}
	free_keep();
	VkDevice d = ctx_.device;
	VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = VK_FORMAT_R8G8B8A8_UNORM;
	ii.extent = {w, h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(d, &ii, nullptr, &keep_img_.image) != VK_SUCCESS) {
		keep_img_.image = VK_NULL_HANDLE;
		return false;
	}
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(d, keep_img_.image, &mr);
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	mai.allocationSize = mr.size;
	mai.memoryTypeIndex = vk_find_memory_type(ctx_.phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(d, &mai, nullptr, &keep_img_.memory) != VK_SUCCESS ||
	    vkBindImageMemory(d, keep_img_.image, keep_img_.memory, 0) != VK_SUCCESS) {
		vk_destroy_image(ctx_, &keep_img_);
		return false;
	}
	VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = keep_img_.image;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = VK_FORMAT_R8G8B8A8_UNORM;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vkCreateImageView(d, &vi, nullptr, &keep_img_.view) != VK_SUCCESS) {
		vk_destroy_image(ctx_, &keep_img_);
		return false;
	}
	keep_img_.w = w;
	keep_img_.h = h;
	keep_img_.format = VK_FORMAT_R8G8B8A8_UNORM;
	VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	fi.renderPass = keep_pass_;
	fi.attachmentCount = 1;
	fi.pAttachments = &keep_img_.view;
	fi.width = w;
	fi.height = h;
	fi.layers = 1;
	if (vkCreateFramebuffer(d, &fi, nullptr, &keep_fb_) != VK_SUCCESS) {
		keep_fb_ = VK_NULL_HANDLE;
		vk_destroy_image(ctx_, &keep_img_);
		return false;
	}
	return true;
}

bool
GpuPairSource::record_keep(VkCommandBuffer cmd, const GpuStereoFrame &f, const AhbImporter::Imported im[2])
{
	if (cmd == VK_NULL_HANDLE || keep_pass_ == VK_NULL_HANDLE || !f.meta || !f.meta->rect) {
		return false;
	}
	const Rectification &rect = *f.meta->rect;
	const uint32_t kw = std::min(kKeepMaxW, rect.width);
	const uint32_t kh = std::max(2u, (uint32_t)((uint64_t)rect.height * kw / rect.width));
	if (!ensure_luma_pipeline(pair_.ycbcr_sampler, pair_.ycbcr_gen) || keep_pipe_ == VK_NULL_HANDLE ||
	    !ensure_keep_target(kw, kh)) {
		return false;
	}
	rectify_uniforms(rect, (RectifyUniforms *)keep_rect_ubo_.mapped);
	LumaParams lp = {};
	for (uint32_t e = 0; e < 2; e++) {
		for (int i = 0; i < 3; i++) {
			lp.mapU[e][i] = f.map[e].a[i];
			lp.mapV[e][i] = f.map[e].a[3 + i];
		}
		lp.box[e][0] = f.map[e].lo[0];
		lp.box[e][1] = f.map[e].lo[1];
		lp.box[e][2] = f.map[e].hi[0];
		lp.box[e][3] = f.map[e].hi[1];
	}
	luma_weights(ahb_.model(), lp.weights);
	lp.scale[0] = (float)rect.width / (float)kw;
	lp.scale[1] = (float)rect.height / (float)kh;
	lp.scale[2] = (float)rect.width;
	lp.scale[3] = (float)rect.height;
	lp.luma[0] = (int32_t)kw;
	lp.luma[1] = (int32_t)kh;
	lp.luma[2] = 1; // the keep copy (shaders/luma.frag)
	std::memcpy(keep_param_ubo_.mapped, &lp, sizeof(lp));

	VkDescriptorImageInfo ii[2] = {{VK_NULL_HANDLE, im[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	                               {VK_NULL_HANDLE, im[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
	VkDescriptorBufferInfo bi[2] = {{keep_rect_ubo_.buffer, 0, sizeof(RectifyUniforms)},
	                                {keep_param_ubo_.buffer, 0, sizeof(LumaParams)}};
	VkWriteDescriptorSet w[4] = {};
	for (uint32_t i = 0; i < 4; i++) {
		w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		w[i].dstSet = keep_set_;
		w[i].dstBinding = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		if (i < 2) {
			w[i].pImageInfo = &ii[i];
		} else {
			w[i].pBufferInfo = &bi[i - 2];
		}
	}
	vkUpdateDescriptorSets(ctx_.device, 4, w, 0, nullptr);

	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = keep_pass_;
	rb.framebuffer = keep_fb_;
	rb.renderArea = {{0, 0}, {kw, kh}};
	vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
	VkViewport vp = {0, 0, (float)kw, (float)kh, 0, 1};
	VkRect2D sc = {{0, 0}, {kw, kh}};
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &sc);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, keep_pipe_);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, luma_pl_, 0, 1, &keep_set_, 0, nullptr);
	vkCmdDraw(cmd, 3, 1, 0, 0);
	vkCmdEndRenderPass(cmd);

	// What the preview is handed in place of the camera's frame: the same
	// stream identity and geometry, one already rectified RGBA eye (shown flat).
	keep_pair_ = RectifiedStereoPair();
	keep_pair_.kind = PixelKind::Rgba;
	keep_pair_.eye_w = pair_.eye_w;
	keep_pair_.eye_h = pair_.eye_h;
	keep_pair_.calib = pair_.calib;
	keep_pair_.time = pair_.time;
	keep_pair_.id = pair_.id;
	keep_pair_.held = true;
	for (uint32_t e = 0; e < 2; e++) {
		keep_pair_.eye[e].plane0 = keep_pair_.eye[e].plane1 = keep_img_.view;
	}
	keep_serial_ = f.serial;
	keep_recorded_ = true;
	keep_seq_ = 0;
	keep_done_ = false;
	LOGW("gpu frames: the frame on screen copied (%ux%u, eye 0 rectified) to stay on screen while stream #%llu is "
	     "replaced",
	     kw, kh, (unsigned long long)f.serial);
	return true;
}

uint64_t
GpuPairSource::request_focus(const FocusWindow &left, const FocusWindow &right, uint64_t stream_generation)
{
	std::lock_guard<std::mutex> lk(luma_mutex_);
	focus_req_[0] = left;
	focus_req_[1] = right;
	focus_req_gen_ = stream_generation;
	return ++focus_req_n_;
}

void
GpuPairSource::record_luma(VkCommandBuffer cmd,
                           uint32_t slot,
                           const GpuStereoFrame &f,
                           const AhbImporter::Imported im[2])
{
	if (cmd == VK_NULL_HANDLE) {
		return;
	}
	if (luma_failed_) {
		camera_->gpu_unusable(f.serial, "no GPU luma pass for convergence and focus", true); // once per stream
		return;
	}
	const CpuStereoFrame &m = *f.meta;
	FocusWindow fw[2];
	uint64_t req = 0;
	{
		std::lock_guard<std::mutex> lk(luma_mutex_);
		// One pass at a time, and only for a frame not measured yet: the worker
		// takes each result (latest_luma) before the next is recorded.
		if (luma_state_ != LumaState::Idle || (pending_index_ == m.time.frame_index && pending_gen_ == m.stream_generation)) {
			return;
		}
		if (focus_req_gen_ == m.stream_generation) {
			fw[0] = focus_req_[0];
			fw[1] = focus_req_[1];
			req = focus_req_n_;
		}
	}
	const Rectification &rect = *m.rect;
	const uint32_t lw = std::min(kLumaEyeW, rect.width);
	const uint32_t lh = std::max(2u, (uint32_t)((uint64_t)rect.height * lw / rect.width));
	uint32_t pw[2] = {0, 0}, ph = 0;
	for (uint32_t e = 0; e < 2; e++) {
		if (fw[e].valid) {
			pw[e] = (uint32_t)fw[e].w + 1;
			ph = std::max(ph, (uint32_t)fw[e].h + 1);
		}
	}
	if (pw[0] + pw[1] > 2 * lw) {
		// Windows wider than the luma pair (an eye over ~5000 px): no focus measure.
		if (!luma_logged_) {
			LOGW("gpu luma: focus windows %u + %u px wider than the luma image (%u): not measured", pw[0], pw[1], 2 * lw);
		}
		pw[0] = pw[1] = 0;
		ph = 0;
		req = 0;
	}
	if (!ensure_luma_target(2 * lw, lh + ph) || !ensure_luma_pipeline(pair_.ycbcr_sampler, pair_.ycbcr_gen)) {
		luma_failed_ = true;
		LOGW("gpu luma: NOT running (no pipeline or target): GPU frames would leave convergence and focus without a "
		     "measurement; back to shared memory");
		camera_->gpu_unusable(f.serial, "no GPU luma pass for convergence and focus", true);
		return;
	}
	// The uniforms (host-coherent; no pass in flight reads them).
	rectify_uniforms(rect, (RectifyUniforms *)luma_rect_ubo_.mapped);
	LumaParams lp = {};
	for (uint32_t e = 0; e < 2; e++) {
		for (int i = 0; i < 3; i++) {
			lp.mapU[e][i] = f.map[e].a[i];
			lp.mapV[e][i] = f.map[e].a[3 + i];
		}
		lp.box[e][0] = f.map[e].lo[0];
		lp.box[e][1] = f.map[e].lo[1];
		lp.box[e][2] = f.map[e].hi[0];
		lp.box[e][3] = f.map[e].hi[1];
	}
	luma_weights(ahb_.model(), lp.weights);
	lp.scale[0] = (float)rect.width / (float)lw;
	lp.scale[1] = (float)rect.height / (float)lh;
	lp.scale[2] = (float)rect.width;
	lp.scale[3] = (float)rect.height;
	lp.luma[0] = (int32_t)lw;
	lp.luma[1] = (int32_t)lh;
	lp.patch0[0] = fw[0].x0;
	lp.patch0[1] = fw[0].y0;
	lp.patch0[2] = (int32_t)pw[0];
	lp.patch0[3] = pw[0] ? fw[0].h + 1 : 0;
	lp.patch1[0] = fw[1].x0;
	lp.patch1[1] = fw[1].y0;
	lp.patch1[2] = (int32_t)pw[1];
	lp.patch1[3] = pw[1] ? fw[1].h + 1 : 0;
	std::memcpy(luma_param_ubo_.mapped, &lp, sizeof(lp));

	VkDescriptorImageInfo ii[2] = {{VK_NULL_HANDLE, im[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	                               {VK_NULL_HANDLE, im[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
	VkDescriptorBufferInfo bi[2] = {{luma_rect_ubo_.buffer, 0, sizeof(RectifyUniforms)},
	                                {luma_param_ubo_.buffer, 0, sizeof(LumaParams)}};
	VkWriteDescriptorSet w[4] = {};
	for (uint32_t i = 0; i < 4; i++) {
		w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		w[i].dstSet = luma_set_;
		w[i].dstBinding = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		if (i < 2) {
			w[i].pImageInfo = &ii[i];
		} else {
			w[i].pBufferInfo = &bi[i - 2];
		}
	}
	vkUpdateDescriptorSets(ctx_.device, 4, w, 0, nullptr);

	const uint32_t W = 2 * lw, H = lh + ph;
	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = luma_pass_;
	rb.framebuffer = luma_fb_;
	rb.renderArea = {{0, 0}, {W, H}};
	vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
	VkViewport vp = {0, 0, (float)W, (float)H, 0, 1};
	VkRect2D sc = {{0, 0}, {W, H}};
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &sc);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, luma_pipe_);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, luma_pl_, 0, 1, &luma_set_, 0, nullptr);
	vkCmdDraw(cmd, 3, 1, 0, 0);
	vkCmdEndRenderPass(cmd);
	VkBufferImageCopy r = {};
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent = {W, H, 1};
	vkCmdCopyImageToBuffer(cmd, luma_img_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, luma_read_.buffer, 1, &r);
	VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
	hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	hb.buffer = luma_read_.buffer;
	hb.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb, 0,
	                     nullptr);

	std::lock_guard<std::mutex> lk(luma_mutex_);
	luma_state_ = LumaState::InFlight;
	luma_slot_ = (int)slot;
	luma_w_ = lw;
	luma_h_ = lh;
	patch_h_ = ph;
	pending_index_ = m.time.frame_index;
	pending_gen_ = m.stream_generation;
	pending_patch_ = GpuFocusPatches();
	pending_patch_.win[0] = pw[0] ? fw[0] : FocusWindow();
	pending_patch_.win[1] = pw[1] ? fw[1] : FocusWindow();
	pending_patch_.frame_index = m.time.frame_index;
	pending_patch_.stream_generation = m.stream_generation;
	pending_patch_.time = m.time;
	pending_patch_.result = m.result;
	pending_patch_.request = req;
	luma_passes_++;
	if (!luma_logged_) {
		luma_logged_ = true;
		LOGW("gpu luma: running (convergence + focus measured from the GPU frames: %ux%u per eye rectified, focus "
		     "windows %s; read back by the convergence worker)",
		     lw, lh, req ? "yes" : "not asked for yet");
	}
}

LumaPair
GpuPairSource::latest_luma()
{
	// The worker: take a finished pass (if any) into its own copy, then re-arm.
	std::unique_lock<std::mutex> lk(luma_mutex_);
	if (luma_state_ == LumaState::Ready) {
		const uint32_t lw = luma_w_, lh = luma_h_, ph = patch_h_;
		GpuFocusPatches patch = pending_patch_;
		const uint64_t index = pending_index_, gen = pending_gen_;
		lk.unlock();
		// Nothing records into luma_read_ until the state is Idle again.
		const int64_t t0 = now_ns();
		vk_invalidate(ctx_, luma_read_);
		const uint8_t *src = (const uint8_t *)luma_read_.mapped;
		const uint32_t W = 2 * lw;
		auto luma = std::make_shared<std::vector<uint8_t>>(src, src + (size_t)W * lh);
		std::shared_ptr<std::vector<uint8_t>> pd;
		if (patch.win[0].valid || patch.win[1].valid) {
			pd = std::make_shared<std::vector<uint8_t>>();
			uint32_t x = 0;
			for (uint32_t e = 0; e < 2; e++) {
				if (!patch.win[e].valid) {
					continue;
				}
				const uint32_t pw = (uint32_t)patch.win[e].w + 1, phe = (uint32_t)patch.win[e].h + 1;
				for (uint32_t j = 0; j < phe && j < ph; j++) {
					const uint8_t *row = src + (size_t)(lh + j) * W + x;
					pd->insert(pd->end(), row, row + pw);
				}
				x += pw;
			}
			patch.data = pd;
		}
		luma_read_ns_ += (uint64_t)(now_ns() - t0);
		luma_reads_++;
		lk.lock();
		luma_ = luma;
		pub_w_ = lw;
		pub_h_ = lh;
		pub_index_ = index;
		pub_gen_ = gen;
		if (patch.data) {
			focus_out_ = patch;
			focus_fresh_ = true;
		}
		luma_state_ = LumaState::Idle;
	}
	LumaPair l;
	if (!luma_) {
		return l;
	}
	l.keepalive = luma_;
	l.left = luma_->data();
	l.right = luma_->data() + pub_w_;
	l.pitch = 2 * pub_w_;
	l.eye_w = pub_w_;
	l.eye_h = pub_h_;
	l.frame_index = pub_index_;
	l.stream_generation = pub_gen_;
	return l;
}

LumaPair
GpuPairSource::cached_luma()
{
	std::lock_guard<std::mutex> lk(luma_mutex_);
	LumaPair l;
	if (!luma_) {
		return l;
	}
	l.keepalive = luma_;
	l.left = luma_->data();
	l.right = luma_->data() + pub_w_;
	l.pitch = 2 * pub_w_;
	l.eye_w = pub_w_;
	l.eye_h = pub_h_;
	l.frame_index = pub_index_;
	l.stream_generation = pub_gen_;
	return l;
}

bool
GpuPairSource::take_focus(GpuFocusPatches *out)
{
	std::lock_guard<std::mutex> lk(luma_mutex_);
	if (!focus_fresh_) {
		return false;
	}
	focus_fresh_ = false;
	*out = focus_out_;
	return true;
}

} // namespace dxrcam
