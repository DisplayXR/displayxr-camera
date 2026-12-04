// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  StereoPairSource over RAW frames delivered as hardware buffers
 *         (XR_DXR_stereo_camera spec v9, §5.10): no CPU copy anywhere.
 *
 * Per new frame (render thread, into the frame's own command buffer):
 *
 *  - both eyes' buffers imported (AhbImporter, cached by their index in the
 *    stream's buffer set; a new set or a new stream retires the cache), with
 *    the colour the runtime states for the frame (else the driver's suggestion);
 *  - the acquire fences waited ON THE GPU (each sync_file imported into a
 *    semaphore the frame's submission waits on), or, without that, on the CPU
 *    (at most 100 ms, then shown anyway and said once). Every fd closed once:
 *    an imported one belongs to Vulkan, the rest are closed here;
 *  - the queue-family acquire barrier (foreign -> ours) on first use, the
 *    release barrier (ours -> foreign) when the frame stops being shown, in the
 *    submission whose completion releases it.
 *
 * The pair goes out as PixelKind::ExternalRaw: the preview rectifies as it
 * samples (the same map as the shared-memory RAW path) and turns the published
 * eye into the buffer through eyeRect + eyeRotation (SampledEye::buf_a).
 *
 * Release (spec §5.10.3): every submission is numbered (frame_submitted). A
 * frame is stamped with the number of the submission that last reads it; its
 * last reference (here or in CameraStream) hands it to the release scheduler,
 * which releases it with a dup of a release fence exported from a submission
 * at least that late (a semaphore signal covers every earlier submission on
 * the queue), or with -1 once that submission completed when the device cannot
 * export one. Never on the next acquire, never before the GPU is done.
 *
 * Measurement luma (shaders/luma.frag): the convergence pair (640 per eye,
 * rectified, the CPU path's LumaRemap) and the focus windows (RAW pixels around
 * the subject) rendered into one R8 image and copied to HOST_CACHED memory, at
 * most one pass in flight, recorded only once the previous result was taken.
 * The worker (latest_luma / take_focus) reads it, never the render thread.
 */

#pragma once

#include "ahb_import.h"
#include "camera_stream.h"
#include "deferred_release.h"
#include "gpu_frames.h"
#include "stereo_source.h"
#include "vk_util.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace dxrcam {

class PreviewRenderer;

//! The focus windows the luma pass reads (RAW eye pixels of the frame's mode).
struct GpuFocusPatches
{
	std::shared_ptr<const std::vector<uint8_t>> data; //!< eye 0's patch, then eye 1's, each row-major
	FocusWindow win[2];                                //!< the windows they are (+1 pixel right and down)
	uint64_t frame_index = 0, stream_generation = 0;
	StereoTimestamps time;
	CaptureResult result; //!< the sampled frame's own lens report
	uint64_t request = 0; //!< the request_focus() it answers
};

class GpuPairSource : public StereoPairSource
{
public:
	bool
	init(const VkCtx &ctx, CameraStream *camera, uint32_t slots);
	//! The device is idle. Lets go of every frame (their releases go to the
	//! scheduler as completed) and every Vulkan object.
	void
	destroy();

	//! The importer and the luma pipeline can run (the device has the extensions).
	bool
	ready() const
	{
		return ready_;
	}
	//! ... and the measurement luma pass can be built (GPU frames are asked for only then).
	bool
	luma_ok() const
	{
		return ready_ && !luma_failed_;
	}

	//! Right after PreviewRenderer::begin_frame(@p slot): that slot's previous
	//! submission completed (its frames may be released, its luma read back).
	void
	frame_begun(uint32_t slot);
	//! Before render_and_submit: the waits (acquire fences) and the signal
	//! (release fence) of the submission that reads this frame's buffers.
	void
	add_submit_sync(PreviewRenderer *r, uint32_t slot);
	//! After render_and_submit: @p submitted = it reached the queue.
	void
	frame_submitted(uint32_t slot, bool submitted);
	//! Not showing GPU frames (the stream is on shared memory, Review is open):
	//! the shown frame stops being shown (release barrier into @p cmd).
	void
	drop(VkCommandBuffer cmd);

	bool
	prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out) override;
	//! The newest measured luma (the worker): consumes the pass's result.
	LumaPair
	latest_luma() override;
	LumaPair
	cached_luma() override;

	//! Worker: the focus windows the next luma pass should also read. Returns the request number.
	uint64_t
	request_focus(const FocusWindow &left, const FocusWindow &right, uint64_t stream_generation);
	//! Worker: the newest focus windows read (after latest_luma took a result), if any not taken yet.
	bool
	take_focus(GpuFocusPatches *out);

private:
	static constexpr uint32_t kMaxSlots = 4;
	static constexpr uint32_t kLumaEyeW = 640; //!< as the CPU path (raw_pair_source.h)

	struct LumaParams; // std140 block of shaders/luma.frag

	bool
	import_frame(const GpuStereoFrame &f, AhbImporter::Imported im[2], VkSampler *smp, uint64_t *gen);
	void
	wait_acquire(const GpuStereoFrame &f);
	void
	barrier(VkCommandBuffer cmd, const AhbImporter::Imported im[2], bool acquire);
	void
	barrier_images(VkCommandBuffer cmd, const std::vector<VkImage> &images, bool acquire) const;
	bool
	ensure_luma_pipeline(VkSampler ycbcr, uint64_t gen);
	void
	destroy_luma_pipeline(bool now);
	bool
	ensure_luma_target(uint32_t w, uint32_t h);
	void
	record_luma(VkCommandBuffer cmd, uint32_t slot, const GpuStereoFrame &f, const AhbImporter::Imported im[2]);
	//! The keep copy (KeepBeforeClose, gpu_frames.h): eye 0 of the frame on
	//! screen, rectified, into keep_img_ (this app's own texture), once, when the
	//! camera asks before closing the GPU stream for a reopen. Shown (held: dimmed,
	//! flat) while the next stream opens; freed when it delivers.
	bool
	record_keep(VkCommandBuffer cmd, const GpuStereoFrame &f, const AhbImporter::Imported im[2]);
	bool
	ensure_keep_target(uint32_t w, uint32_t h);
	//! The keep copy goes (after the frames in flight).
	void
	free_keep();
	//! The camera's frame on screen goes back (release barrier into @p cmd).
	void
	release_shown(VkCommandBuffer cmd);
	void
	harvest(uint32_t slot);
	VkSemaphore
	take_semaphore();

	VkCtx ctx_;
	CameraStream *camera_ = nullptr;
	uint32_t slots_ = 0;
	bool ready_ = false;
	DeferredRelease later_;
	AhbImporter ahb_;
	PFN_vkImportSemaphoreFdKHR import_fd_ = nullptr;
	PFN_vkGetSemaphoreFdKHR get_fd_ = nullptr;

	// The frame on screen (render thread).
	std::shared_ptr<const GpuStereoFrame> shown_;
	AhbImporter::Imported shown_im_[2];
	uint64_t set_serial_ = 0, set_id_ = 0; //!< the import cache's stream + buffer set
	RectifiedStereoPair pair_;
	bool have_ = false;
	std::shared_ptr<const Rectification> pair_rect_;
	uint64_t failed_serial_ = 0;
	bool cpu_wait_logged_ = false, wait_timeout_logged_ = false;

	// Submissions: numbered; semaphores for this submission.
	uint64_t seq_ = 0;                 //!< the last submission that reached the queue
	uint64_t slot_seq_[kMaxSlots] = {}; //!< ... made with each slot
	bool stamped_ = false;             //!< a GPU frame is read by the submission being recorded
	//! Ownership transfers recorded into the command buffer being built; if it
	//! never reaches the queue they are recorded again into the next one.
	std::vector<VkImage> rec_acquire_, rec_release_, redo_acquire_, redo_release_;
	std::vector<VkSemaphore> free_sems_;
	std::vector<VkSemaphore> waits_;                  //!< acquire fences for the next submission
	std::vector<VkSemaphore> slot_waits_[kMaxSlots];  //!< ... made with each slot (free at its fence)
	VkSemaphore release_sem_[kMaxSlots] = {};         //!< exportable: the release fence of a slot's submission
	bool signalled_[kMaxSlots] = {};
	uint64_t exported_ = 0, export_failed_ = 0;

	// The keep copy (render thread).
	static constexpr uint32_t kKeepMaxW = 1280; //!< shown dimmed and flat: no need for more
	VkRenderPass keep_pass_ = VK_NULL_HANDLE;
	VkPipeline keep_pipe_ = VK_NULL_HANDLE;
	VkDescriptorSet keep_set_ = VK_NULL_HANDLE;
	VkImageMem keep_img_;
	VkFramebuffer keep_fb_ = VK_NULL_HANDLE;
	VkBufferMem keep_rect_ubo_, keep_param_ubo_;
	uint64_t keep_serial_ = 0;   //!< the stream whose frame the copy is of (recorded)
	bool keep_recorded_ = false; //!< ... into the command buffer being built
	uint64_t keep_seq_ = 0;      //!< ... by this submission (0 = not submitted yet)
	bool keep_done_ = false;     //!< ... completed on the GPU: showable
	RectifiedStereoPair keep_pair_;

	// The luma pass (render thread records; worker reads).
	VkRenderPass luma_pass_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout luma_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout luma_pl_ = VK_NULL_HANDLE;
	VkPipeline luma_pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool luma_pool_ = VK_NULL_HANDLE;
	VkDescriptorSet luma_set_ = VK_NULL_HANDLE;
	uint64_t luma_gen_ = 0;
	VkImageMem luma_img_;
	VkFramebuffer luma_fb_ = VK_NULL_HANDLE;
	VkBufferMem luma_rect_ubo_, luma_param_ubo_, luma_read_;
	bool luma_failed_ = false, luma_logged_ = false;
	enum class LumaState
	{
		Idle,     //!< the next pass may be recorded
		InFlight, //!< recorded into luma_slot_'s submission
		Ready,    //!< complete: the worker may read luma_read_
	};
	std::mutex luma_mutex_; //!< luma_state_ + the result description + the published copies
	LumaState luma_state_ = LumaState::Idle;
	int luma_slot_ = -1;
	uint32_t luma_w_ = 0, luma_h_ = 0, patch_h_ = 0; //!< the recorded pass's layout
	GpuFocusPatches pending_patch_;                  //!< the recorded pass's focus windows (data unset)
	uint64_t pending_index_ = 0, pending_gen_ = 0;
	// Worker side (published under luma_mutex_).
	std::shared_ptr<const std::vector<uint8_t>> luma_;
	uint32_t pub_w_ = 0, pub_h_ = 0;
	uint64_t pub_index_ = 0, pub_gen_ = 0;
	GpuFocusPatches focus_out_;
	bool focus_fresh_ = false;
	// Focus requests (worker -> render thread).
	FocusWindow focus_req_[2];
	uint64_t focus_req_n_ = 0, focus_req_gen_ = 0;
	std::atomic<uint64_t> luma_passes_{0}, luma_read_ns_{0}, luma_reads_{0};
};

} // namespace dxrcam
