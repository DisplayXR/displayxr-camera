// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Video recording, see video_recorder.h.
 */

#define VK_USE_PLATFORM_ANDROID_KHR
#include "video_recorder.h"

#include "capture_geometry.h"
#include "capture_meta.h"
#include "log.h"
#include "thumbnail.h"

#include "dxrmedia/video.h"

#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <vulkan/vulkan_android.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace dxrcam {

namespace {

constexpr int32_t kAudioRate = 48000;
constexpr int32_t kColorFormatSurface = 0x7F000789; // MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface

int64_t
now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

} // namespace

bool
VideoRecorder::init(const VkCtx &ctx, const VideoVulkanCaps &caps, const CaptureHost *host, uint32_t slots)
{
	ctx_ = ctx;
	caps_ = caps;
	host_ = host;
	slots_ = std::min(slots, 4u);
	ok_ = caps.surface && caps.swapchain && caps.instance != VK_NULL_HANDLE;
	for (uint32_t i = 0; i < slots_ && ok_; i++) {
		VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
		ok_ = vkCreateSemaphore(ctx.device, &si, nullptr, &acquire_sems_[i]) == VK_SUCCESS;
	}
	LOGW("video: %s (Vulkan surface %d, swapchain %d, display timing %d: %s)",
	     ok_ ? "recording available" : "recording NOT available", (int)caps.surface, (int)caps.swapchain,
	     (int)caps.display_timing,
	     caps.display_timing ? "frames stamped with their capture time, pause offered"
	                         : "frames stamped when queued, no pause");
	return ok_;
}

void
VideoRecorder::destroy()
{
	if (state_ == State::Recording || state_ == State::Paused) {
		stop();
	}
	// The finish thread needs the swapchain gone; the device is idle here.
	destroy_swapchain();
	{
		std::lock_guard<std::mutex> lk(mutex_);
		swapchain_gone_ = true;
	}
	cv_.notify_all();
	if (finish_thread_.joinable()) {
		finish_thread_.join();
	}
	if (pass_ok_) {
		pass_.destroy();
		pass_ok_ = false;
	}
	for (VkSemaphore &s : acquire_sems_) {
		if (s != VK_NULL_HANDLE) {
			vkDestroySemaphore(ctx_.device, s, nullptr);
			s = VK_NULL_HANDLE;
		}
	}
	ok_ = false;
}

double
VideoRecorder::elapsed_s(int64_t t) const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return timeline_.elapsed_s(t);
}

void
VideoRecorder::reset_session()
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (vfmt_ != nullptr) {
		AMediaFormat_delete(vfmt_);
	}
	if (afmt_ != nullptr) {
		AMediaFormat_delete(afmt_);
	}
	vfmt_ = afmt_ = nullptr;
	want_audio_ = audio_failed_ = mux_started_ = false;
	vtrack_ = atrack_ = mtrack_ = -1;
	vfmt_t_ = 0;
	pending_.clear();
	video_eos_ = audio_eos_ = stop_requested_ = false;
	frames_in_ = frames_out_ = frames_dropped_busy_ = meta_unmatched_ = audio_frames_ = 0;
	encode_cpu_ns_ = 0;
	encode_cpu_n_ = 0;
	meta_ = FrameMetaQueue();
	conv_values_.clear();
	timeline_ = RecordingTimeline();
}

bool
VideoRecorder::create_swapchain(ANativeWindow *win, uint32_t w, uint32_t h, std::string *why)
{
	VkAndroidSurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
	si.window = win;
	if (vkCreateAndroidSurfaceKHR(caps_.instance, &si, nullptr, &surface_) != VK_SUCCESS) {
		*why = "vkCreateAndroidSurfaceKHR failed on the encoder's surface";
		return false;
	}
	VkBool32 supported = VK_FALSE;
	vkGetPhysicalDeviceSurfaceSupportKHR(ctx_.phys, ctx_.queue_family, surface_, &supported);
	if (!supported) {
		*why = "the queue cannot present to the encoder's surface";
		return false;
	}
	VkSurfaceCapabilitiesKHR sc;
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.phys, surface_, &sc);
	uint32_t n = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, surface_, &n, nullptr);
	std::vector<VkSurfaceFormatKHR> fmts(n);
	vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, surface_, &n, fmts.data());
	VkSurfaceFormatKHR fmt = {VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
	for (const VkSurfaceFormatKHR &f : fmts) {
		// UNORM: the shader's values are already the encoded RGB the encoder converts to YUV.
		if (f.format == VK_FORMAT_R8G8B8A8_UNORM) {
			fmt = f;
		}
	}
	if (fmt.format == VK_FORMAT_UNDEFINED) {
		*why = "the encoder's surface offers no R8G8B8A8_UNORM";
		return false;
	}
	VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
	ci.surface = surface_;
	ci.minImageCount = std::max(sc.minImageCount, 5u); // the encoder holds ~1.5 frames (STAGE0: 41-52 ms)
	if (sc.maxImageCount > 0) {
		ci.minImageCount = std::min(ci.minImageCount, sc.maxImageCount);
	}
	ci.imageFormat = fmt.format;
	ci.imageColorSpace = fmt.colorSpace;
	ci.imageExtent = {w, h};
	ci.imageArrayLayers = 1;
	ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	ci.compositeAlpha = (sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
	                        ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
	                        : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
	ci.presentMode = VK_PRESENT_MODE_FIFO_KHR; // every frame reaches the encoder, none replaced
	ci.clipped = VK_FALSE;
	const VkResult r = vkCreateSwapchainKHR(ctx_.device, &ci, nullptr, &swapchain_);
	if (r != VK_SUCCESS) {
		*why = "vkCreateSwapchainKHR on the encoder's surface -> " + std::to_string((int)r);
		return false;
	}
	vkGetSwapchainImagesKHR(ctx_.device, swapchain_, &n, nullptr);
	images_.resize(n);
	vkGetSwapchainImagesKHR(ctx_.device, swapchain_, &n, images_.data());
	views_.assign(n, VK_NULL_HANDLE);
	done_sems_.assign(n, VK_NULL_HANDLE);
	for (uint32_t i = 0; i < n; i++) {
		VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		vi.image = images_[i];
		vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vi.format = fmt.format;
		vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
		if (vkCreateImageView(ctx_.device, &vi, nullptr, &views_[i]) != VK_SUCCESS ||
		    vkCreateSemaphore(ctx_.device, &sci, nullptr, &done_sems_[i]) != VK_SUCCESS) {
			*why = "encoder image views";
			return false;
		}
	}
	if (!pass_ok_) {
		pass_ok_ = pass_.init(ctx_, fmt.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, slots_);
		if (!pass_ok_) {
			*why = "the capture pass for the encoder could not be created";
			return false;
		}
	}
	LOGW("video: encoder surface swapchain %ux%u, %u images, FIFO", w, h, n);
	return true;
}

void
VideoRecorder::destroy_swapchain()
{
	VkDevice d = ctx_.device;
	for (size_t i = 0; i < views_.size(); i++) {
		if (views_[i] != VK_NULL_HANDLE) {
			if (pass_ok_) {
				pass_.forget(views_[i]);
			}
			vkDestroyImageView(d, views_[i], nullptr);
		}
		if (done_sems_[i] != VK_NULL_HANDLE) {
			vkDestroySemaphore(d, done_sems_[i], nullptr);
		}
	}
	views_.clear();
	done_sems_.clear();
	images_.clear();
	if (swapchain_ != VK_NULL_HANDLE) {
		vkDestroySwapchainKHR(d, swapchain_, nullptr);
		swapchain_ = VK_NULL_HANDLE;
	}
	if (surface_ != VK_NULL_HANDLE) {
		vkDestroySurfaceKHR(caps_.instance, surface_, nullptr);
		surface_ = VK_NULL_HANDLE;
	}
	if (window_ != nullptr) {
		ANativeWindow_release(window_);
		window_ = nullptr;
	}
	pending_present_ = false;
}

bool
VideoRecorder::start(const ShotContext &ctx, uint32_t eye_w, uint32_t eye_h, bool with_audio, std::string *why)
{
	if (!ok_) {
		*why = "recording is not available on this device (no Vulkan surface support)";
		return false;
	}
	if (state_ != State::Idle) {
		*why = state_ == State::Finishing ? "the previous clip is still being saved" : "already recording";
		return false;
	}
	if (finish_thread_.joinable()) {
		finish_thread_.join();
	}
	if (!storable_rotation(ctx.rotation_cw, &turn180_)) {
		*why = "the pair is turned a quarter (no stereo pair to store upright)";
		return false;
	}
	if (ctx.frame == nullptr || eye_w == 0) {
		*why = "no camera picture yet";
		return false;
	}
	reset_session();
	ctx0_ = ctx;
	generation_ = ctx.frame->id.generation;
	rect0_app_ = ctx.frame->rect != nullptr;
	rect0_ = rect0_app_ ? *ctx.frame->rect : identity_rectification(ctx.frame->calib, eye_w, eye_h);
	VideoLimits lim;
	lim.align = 16; // macroblock-friendly; 1440 and 1080 rows keep their height to within 15 px
	layout_ = choose_sbs_layout(eye_w, eye_h, lim);
	if (!layout_.valid) {
		*why = "no video size for this eye size";
		return false;
	}

	// The file, in app-private storage.
	for (uint32_t n = 0; n < 100; n++) {
		name_ = capture_file_name(ctx.time, true, n);
		path_ = host_->dir + "/" + name_;
		if (access(path_.c_str(), F_OK) != 0) {
			break;
		}
	}
	fd_ = open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL, 0644);
	if (fd_ < 0) {
		*why = "cannot create " + path_;
		return false;
	}
	auto fail = [&](const std::string &w) {
		*why = w;
		if (venc_ != nullptr) {
			AMediaCodec_delete(venc_);
			venc_ = nullptr;
		}
		if (mux_ != nullptr) {
			AMediaMuxer_delete(mux_);
			mux_ = nullptr;
		}
		destroy_swapchain();
		close(fd_);
		fd_ = -1;
		unlink(path_.c_str());
		return false;
	};

	// HEVC from a Surface.
	venc_ = AMediaCodec_createEncoderByType("video/hevc");
	if (venc_ == nullptr) {
		return fail("no HEVC encoder");
	}
	const int64_t px = (int64_t)layout_.width * layout_.height;
	const int32_t bitrate = (int32_t)std::min<int64_t>(80000000, std::max<int64_t>(8000000, px * 30 * 3 / 10));
	AMediaFormat *vf = AMediaFormat_new();
	AMediaFormat_setString(vf, AMEDIAFORMAT_KEY_MIME, "video/hevc");
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_WIDTH, (int32_t)layout_.width);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_HEIGHT, (int32_t)layout_.height);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatSurface);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_BIT_RATE, bitrate);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_FRAME_RATE, 30);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_PROFILE, 1);        // HEVCProfileMain
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_STANDARD, 1); // BT.709 (FORMAT.md 3.1)
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_RANGE, 2);    // limited
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_TRANSFER, 3); // SDR video
	media_status_t ms = AMediaCodec_configure(venc_, vf, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
	AMediaFormat_delete(vf);
	if (ms != AMEDIA_OK) {
		return fail("HEVC encoder refused " + std::to_string(layout_.width) + "x" + std::to_string(layout_.height) +
		            " (" + std::to_string((int)ms) + ")");
	}
	if (AMediaCodec_createInputSurface(venc_, &window_) != AMEDIA_OK || window_ == nullptr) {
		return fail("the HEVC encoder gave no input surface");
	}
	if (!create_swapchain(window_, layout_.width, layout_.height, why)) {
		return fail(*why);
	}
	if (AMediaCodec_start(venc_) != AMEDIA_OK) {
		return fail("the HEVC encoder did not start");
	}
	mux_ = AMediaMuxer_new(fd_, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
	if (mux_ == nullptr) {
		return fail("AMediaMuxer_new failed");
	}

	// Audio: AAC-LC 48 kHz stereo from the microphone (mono duplicated).
	bool audio = false;
	if (with_audio) {
		AAudioStreamBuilder *b = nullptr;
		if (AAudio_createStreamBuilder(&b) == AAUDIO_OK) {
			AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
			AAudioStreamBuilder_setSampleRate(b, kAudioRate);
			AAudioStreamBuilder_setChannelCount(b, 1);
			AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
			AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_CAMCORDER);
			AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
			AAudioStream *s = nullptr;
			if (AAudioStreamBuilder_openStream(b, &s) == AAUDIO_OK) {
				if (AAudioStream_getSampleRate(s) == kAudioRate && AAudioStream_getChannelCount(s) == 1 &&
				    AAudioStream_requestStart(s) == AAUDIO_OK) {
					astream_ = s;
				} else {
					LOGW("video: the microphone offers %d Hz x %d: recording without sound",
					     AAudioStream_getSampleRate(s), AAudioStream_getChannelCount(s));
					AAudioStream_close(s);
				}
			} else {
				LOGW("video: the microphone could not be opened: recording without sound");
			}
			AAudioStreamBuilder_delete(b);
		}
		if (astream_ != nullptr) {
			aenc_ = AMediaCodec_createEncoderByType("audio/mp4a-latm");
			AMediaFormat *af = AMediaFormat_new();
			AMediaFormat_setString(af, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_SAMPLE_RATE, kAudioRate);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_BIT_RATE, 192000);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_AAC_PROFILE, 2); // AAC-LC
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 16384);
			if (aenc_ == nullptr ||
			    AMediaCodec_configure(aenc_, af, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) != AMEDIA_OK ||
			    AMediaCodec_start(aenc_) != AMEDIA_OK) {
				LOGW("video: no AAC encoder: recording without sound");
				if (aenc_ != nullptr) {
					AMediaCodec_delete(aenc_);
					aenc_ = nullptr;
				}
				AAudioStream_close(astream_);
				astream_ = nullptr;
			} else {
				audio = true;
			}
			AMediaFormat_delete(af);
		}
	} else {
		LOGW("video: RECORD_AUDIO not granted: recording without sound");
	}

	{
		std::lock_guard<std::mutex> lk(mutex_);
		want_audio_ = audio;
		swapchain_gone_ = false;
		timeline_.start(now_ns());
	}
	last_frame_index_ = 0;
	frames_since_stop_ = 0;
	quit_ = false;
	state_ = State::Recording;
	drain_thread_ = std::thread(&VideoRecorder::drain_video, this);
	if (audio) {
		audio_thread_ = std::thread(&VideoRecorder::audio_loop, this);
	}
	LOGW("video: recording %s: %ux%u side by side (eye %ux%u%s, turned %d), HEVC %d Mbps, %s, stream %llu, %s",
	     name_.c_str(), layout_.width, layout_.height, layout_.eye_w, layout_.eye_h, layout_.scaled ? " SCALED" : "",
	     (int)turn180_, bitrate / 1000000, audio ? "AAC 48 kHz stereo" : "no sound", (unsigned long long)generation_,
	     rect0_app_ ? "RAW pair rectified by the app" : "the runtime's rectified pair");
	if (host_->feedback) {
		host_->feedback(CaptureFeedback::RecordingStarted);
	}
	return true;
}

void
VideoRecorder::pause_resume(int64_t t)
{
	if (!caps_.display_timing) {
		LOGW("video: pause needs VK_GOOGLE_display_timing (frame timestamps): not offered on this device");
		return;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	if (state_ == State::Recording) {
		timeline_.pause(t);
		state_ = State::Paused;
		LOGW("video: paused at %.2f s", timeline_.elapsed_s(t));
	} else if (state_ == State::Paused) {
		timeline_.resume(t);
		state_ = State::Recording;
		LOGW("video: resumed");
	}
}

void
VideoRecorder::stop()
{
	if (state_ != State::Recording && state_ != State::Paused) {
		return;
	}
	state_ = State::Finishing;
	frames_since_stop_ = 0;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		stop_requested_ = true;
	}
	cv_.notify_all();
	if (host_->feedback) {
		host_->feedback(CaptureFeedback::RecordingStopped);
	}
	// The presents already went out (present() runs right after each submission).
	finish_thread_ = std::thread(&VideoRecorder::finish, this);
}

void
VideoRecorder::frame(VkCommandBuffer cmd,
                     uint32_t slot,
                     const RectifiedStereoPair *pair,
                     const Rectification *rect,
                     const ConvergenceSnapshot &conv,
                     const CaptureResult &result,
                     VkSemaphore *wait,
                     VkSemaphore *signal)
{
	*wait = *signal = VK_NULL_HANDLE;
	if ((state_ != State::Recording) || swapchain_ == VK_NULL_HANDLE || pair == nullptr || slot >= slots_) {
		return;
	}
	if (!pair->id.valid || pair->id.generation != generation_) {
		return; // another stream (a flip mid-clip): its frames are not this clip's
	}
	if (pair->time.frame_index == last_frame_index_) {
		return; // one encoder frame per camera frame
	}
	if (pair->kind != PixelKind::Nv12 && pair->kind != PixelKind::Nv12Raw) {
		return;
	}
	const int64_t t0 = now_ns();
	const int64_t cap = pair->time.left_ns > 0 ? pair->time.left_ns : t0;
	int64_t media = 0;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (!timeline_.media_ns(cap, &media)) {
			last_frame_index_ = pair->time.frame_index;
			return; // captured before the start or during a pause
		}
		// Never more frames in the encoder than it has images minus one: the
		// acquire below must not block the render thread.
		if (frames_in_ - frames_out_ + 1 >= images_.size()) {
			frames_dropped_busy_++;
			last_frame_index_ = pair->time.frame_index;
			return;
		}
	}
	uint32_t idx = 0;
	VkSemaphore acq = acquire_sems_[slot];
	const VkResult ar = vkAcquireNextImageKHR(ctx_.device, swapchain_, 0, acq, VK_NULL_HANDLE, &idx);
	if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
		std::lock_guard<std::mutex> lk(mutex_);
		frames_dropped_busy_++;
		last_frame_index_ = pair->time.frame_index;
		return;
	}
	CapturePass::Draw d;
	d.y = pair->eye[0].plane0;
	d.uv = pair->eye[0].plane1;
	if (pair->kind == PixelKind::Nv12Raw && rect != nullptr) {
		rectify_uniforms(*rect, &d.rect);
	} else {
		rectify_uniforms(identity_rectification(pair->calib, pair->eye_w, pair->eye_h), &d.rect);
	}
	d.target_image = images_[idx];
	d.target = views_[idx];
	d.target_w = layout_.width;
	d.target_h = layout_.height;
	d.eye_w = layout_.eye_w;
	d.eye_h = layout_.eye_h;
	for (uint32_t e = 0; e < 2; e++) {
		d.map[e] = stored_eye_map(e, layout_.eye_w, layout_.eye_h, pair->eye_w, pair->eye_h, turn180_);
	}
	if (!pass_.record(cmd, slot, d)) {
		// The image is acquired: it must still be presented (content undefined).
		LOGW("video: capture pass not recorded");
	}
	last_frame_index_ = pair->time.frame_index;
	const Pinhole stored = rect != nullptr ? stored_pinhole(*rect, layout_.eye_w, layout_.eye_h, turn180_)
	                                       : stored_pinhole(identity_rectification(pair->calib, pair->eye_w, pair->eye_h),
	                                                        layout_.eye_w, layout_.eye_h, turn180_);
	const CaptureResult res = turn180_ ? result_turned_180(result) : result;
	const dxrmedia::FrameMeta fm =
	    frame_meta_of(conv, res, ctx0_.cs_matches ? ctx0_.cs.caps.focus_calibration : 0, stored, pair->calib.baseline_mm);
	const int64_t pts_ns = caps_.display_timing ? media : 0; // 0: stamped when queued (present())
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (caps_.display_timing) {
			meta_.push(media / 1000, fm);
		}
		if (conv.valid) {
			conv_values_.push_back(conv.c);
		}
		frames_in_++;
	}
	pending_present_ = true;
	pending_index_ = idx;
	pending_acquire_ = acq;
	pending_pts_ns_ = pts_ns;
	*wait = acq;
	*signal = done_sems_[idx];
	// Without timestamps, the sample is queued at present time (present()).
	if (!caps_.display_timing) {
		pending_meta_ = fm;
	}
	encode_cpu_ns_ += now_ns() - t0;
	encode_cpu_n_++;
}

void
VideoRecorder::present(bool submitted)
{
	if (!pending_present_) {
		return;
	}
	pending_present_ = false;
	VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
	// Not submitted: present on the acquire semaphore itself, so the image goes
	// back (its content is undefined; the encoder gets one odd frame).
	VkSemaphore w = submitted ? done_sems_[pending_index_] : pending_acquire_;
	pi.waitSemaphoreCount = 1;
	pi.pWaitSemaphores = &w;
	pi.swapchainCount = 1;
	pi.pSwapchains = &swapchain_;
	pi.pImageIndices = &pending_index_;
	VkPresentTimeGOOGLE pt = {};
	VkPresentTimesInfoGOOGLE pti = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
	if (caps_.display_timing && pending_pts_ns_ > 0) {
		// Android hands desiredPresentTime to the BufferQueue as the buffer's
		// timestamp: the encoder's input time (CLOCK_MONOTONIC ns).
		pt.presentID = (uint32_t)frames_in_;
		pt.desiredPresentTime = (uint64_t)pending_pts_ns_;
		pti.swapchainCount = 1;
		pti.pTimes = &pt;
		pi.pNext = &pti;
	} else {
		std::lock_guard<std::mutex> lk(mutex_);
		meta_.push(now_ns() / 1000, pending_meta_);
	}
	const VkResult r = vkQueuePresentKHR(ctx_.queue, &pi);
	if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
		LOGW("video: present to the encoder -> %d", (int)r);
	}
}

void
VideoRecorder::slot_done(uint32_t)
{
	if (state_ != State::Finishing || swapchain_ == VK_NULL_HANDLE) {
		return;
	}
	bool eos;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		eos = video_eos_;
	}
	// Every frame slot has completed since the last present (its semaphores and
	// the pass are done), and the encoder has taken the end of stream.
	if (++frames_since_stop_ >= 4 && (eos || frames_since_stop_ > 300)) {
		destroy_swapchain();
		{
			std::lock_guard<std::mutex> lk(mutex_);
			swapchain_gone_ = true;
		}
		cv_.notify_all();
	}
}

bool
VideoRecorder::maybe_start_muxer_locked()
{
	if (mux_started_ || vfmt_ == nullptr) {
		return mux_started_;
	}
	if (want_audio_ && !audio_failed_ && afmt_ == nullptr) {
		if (now_ns() - vfmt_t_ < 2000000000LL) {
			return false;
		}
		LOGW("video: no audio format 2 s after the video's: the clip goes on without sound");
		audio_failed_ = true;
	}
	vtrack_ = (int)AMediaMuxer_addTrack(mux_, vfmt_);
	if (want_audio_ && !audio_failed_) {
		atrack_ = (int)AMediaMuxer_addTrack(mux_, afmt_);
	}
	AMediaFormat *mf = AMediaFormat_new();
	AMediaFormat_setString(mf, AMEDIAFORMAT_KEY_MIME, dxrmedia::kMetadataMime);
	mtrack_ = (int)AMediaMuxer_addTrack(mux_, mf);
	AMediaFormat_delete(mf);
	if (mtrack_ < 0) {
		LOGW("video: MediaMuxer refused the timed metadata track (%s): per-frame metadata is NOT in this clip",
		     dxrmedia::kMetadataMime);
	}
	if (vtrack_ < 0 || AMediaMuxer_start(mux_) != AMEDIA_OK) {
		LOGE("video: the muxer did not start (video track %d)", vtrack_);
		return false;
	}
	mux_started_ = true;
	LOGW("video: muxer started (tracks: video %d, audio %d, metadata %d)", vtrack_, atrack_, mtrack_);
	for (Pending &p : pending_) {
		const int t = p.track == 0 ? vtrack_ : (p.track == 1 ? atrack_ : mtrack_);
		if (t >= 0) {
			AMediaCodecBufferInfo info = {0, (int32_t)p.data.size(), p.pts_us, p.flags};
			AMediaMuxer_writeSampleData(mux_, (size_t)t, p.data.data(), &info);
		}
	}
	pending_.clear();
	return true;
}

void
VideoRecorder::write_sample(int track, const uint8_t *data, size_t size, int64_t pts_us, uint32_t flags)
{
	// mutex_ held by the caller.
	if (!mux_started_) {
		if (pending_.size() < 600) {
			pending_.push_back({track, std::vector<uint8_t>(data, data + size), pts_us, flags});
		}
		return;
	}
	const int t = track == 0 ? vtrack_ : (track == 1 ? atrack_ : mtrack_);
	if (t < 0) {
		return;
	}
	AMediaCodecBufferInfo info = {0, (int32_t)size, pts_us, flags};
	AMediaMuxer_writeSampleData(mux_, (size_t)t, data, &info);
}

void
VideoRecorder::drain_video()
{
	for (;;) {
		AMediaCodecBufferInfo info;
		const ssize_t idx = AMediaCodec_dequeueOutputBuffer(venc_, &info, 10000);
		if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
			std::lock_guard<std::mutex> lk(mutex_);
			if (vfmt_ != nullptr) {
				AMediaFormat_delete(vfmt_);
			}
			vfmt_ = AMediaCodec_getOutputFormat(venc_);
			vfmt_t_ = now_ns();
			LOGW("video: encoder output format %s", AMediaFormat_toString(vfmt_));
			maybe_start_muxer_locked();
			continue;
		}
		if (idx < 0) {
			std::lock_guard<std::mutex> lk(mutex_);
			if (!mux_started_ && vfmt_ != nullptr) {
				maybe_start_muxer_locked(); // the audio-format wait times out here
			}
			if (stop_requested_ && video_eos_) {
				break;
			}
			if (quit_) {
				break;
			}
			continue;
		}
		size_t cap = 0;
		uint8_t *buf = AMediaCodec_getOutputBuffer(venc_, (size_t)idx, &cap);
		{
			std::lock_guard<std::mutex> lk(mutex_);
			if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0 && info.size > 0 && buf != nullptr) {
				write_sample(0, buf + info.offset, (size_t)info.size, info.presentationTimeUs, info.flags);
				// The frame's metadata: one sample, same timestamp (FORMAT.md 3.3).
				bool matched = false;
				const dxrmedia::FrameMeta m = meta_.take(info.presentationTimeUs, &matched);
				if (!matched) {
					meta_unmatched_++;
				}
				const auto bytes = dxrmedia::encode_frame_meta(m);
				write_sample(2, bytes.data(), bytes.size(), info.presentationTimeUs, 0);
				frames_out_++;
			}
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
				video_eos_ = true;
			}
		}
		AMediaCodec_releaseOutputBuffer(venc_, (size_t)idx, false);
		cv_.notify_all();
		if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
			break;
		}
	}
}

void
VideoRecorder::audio_loop()
{
	std::vector<int16_t> buf(2 * 960); // 20 ms mono, room for the stereo copy
	int64_t frames_read = 0;
	bool eos_sent = false;
	for (;;) {
		bool stop;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			stop = stop_requested_ || quit_ || audio_failed_;
		}
		if (!eos_sent) {
			int32_t n = 0;
			if (!stop) {
				n = AAudioStream_read(astream_, buf.data(), 960, 100000000LL);
			}
			if (n > 0 || stop) {
				int64_t pos = 0, t = 0;
				int64_t pts_ns = now_ns();
				if (AAudioStream_getTimestamp(astream_, CLOCK_MONOTONIC, &pos, &t) == AAUDIO_OK) {
					pts_ns = audio_frame_time_ns(pos, t, frames_read, kAudioRate);
				}
				frames_read += n > 0 ? n : 0;
				int64_t media = 0;
				bool keep;
				{
					std::lock_guard<std::mutex> lk(mutex_);
					keep = n > 0 && timeline_.media_ns(pts_ns, &media);
				}
				if (keep || stop) {
					const ssize_t in = AMediaCodec_dequeueInputBuffer(aenc_, 20000);
					if (in >= 0) {
						size_t cap = 0;
						uint8_t *dst = AMediaCodec_getInputBuffer(aenc_, (size_t)in, &cap);
						size_t bytes = 0;
						if (keep && dst != nullptr) {
							const size_t frames = std::min((size_t)n, cap / 4);
							mono_to_stereo(buf.data(), frames, buf.data());
							std::memcpy(dst, buf.data(), frames * 4);
							bytes = frames * 4;
						}
						AMediaCodec_queueInputBuffer(aenc_, (size_t)in, 0, bytes, keep ? media / 1000 : 0,
						                             stop ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
						if (stop) {
							eos_sent = true;
						}
						if (keep) {
							std::lock_guard<std::mutex> lk(mutex_);
							audio_frames_ += (uint64_t)n;
						}
					}
				}
			}
		}
		// Drain what the AAC encoder has.
		for (;;) {
			AMediaCodecBufferInfo info;
			const ssize_t idx = AMediaCodec_dequeueOutputBuffer(aenc_, &info, eos_sent ? 10000 : 0);
			if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
				std::lock_guard<std::mutex> lk(mutex_);
				if (afmt_ != nullptr) {
					AMediaFormat_delete(afmt_);
				}
				afmt_ = AMediaCodec_getOutputFormat(aenc_);
				maybe_start_muxer_locked();
				continue;
			}
			if (idx < 0) {
				break;
			}
			size_t cap = 0;
			uint8_t *ob = AMediaCodec_getOutputBuffer(aenc_, (size_t)idx, &cap);
			{
				std::lock_guard<std::mutex> lk(mutex_);
				if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0 && info.size > 0 && ob != nullptr &&
				    !audio_failed_) {
					write_sample(1, ob + info.offset, (size_t)info.size, info.presentationTimeUs, info.flags);
				}
				if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
					audio_eos_ = true;
				}
			}
			AMediaCodec_releaseOutputBuffer(aenc_, (size_t)idx, false);
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
				cv_.notify_all();
				return;
			}
		}
		if (eos_sent) {
			std::lock_guard<std::mutex> lk(mutex_);
			if (audio_failed_ || quit_) {
				audio_eos_ = true;
				cv_.notify_all();
				return;
			}
		}
	}
}

void
VideoRecorder::finish()
{
	const int64_t t0 = now_ns();
	// 1. End of the video stream: the frames already queued are encoded first.
	AMediaCodec_signalEndOfInputStream(venc_);
	{
		std::unique_lock<std::mutex> lk(mutex_);
		cv_.wait_for(lk, std::chrono::seconds(5), [this] { return video_eos_ && (!want_audio_ || audio_eos_ || audio_failed_); });
		if (!video_eos_ || (want_audio_ && !audio_eos_)) {
			LOGW("video: end of stream not reached within 5 s (video %d, audio %d): closing anyway", (int)video_eos_,
			     (int)audio_eos_);
		}
		quit_ = true;
	}
	if (drain_thread_.joinable()) {
		drain_thread_.join();
	}
	if (audio_thread_.joinable()) {
		audio_thread_.join();
	}
	if (astream_ != nullptr) {
		AAudioStream_requestStop(astream_);
		AAudioStream_close(astream_);
		astream_ = nullptr;
	}
	// 2. The muxer closes the MP4.
	bool started;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		started = mux_started_;
	}
	media_status_t ms = AMEDIA_OK;
	if (started) {
		ms = AMediaMuxer_stop(mux_);
	}
	AMediaMuxer_delete(mux_);
	mux_ = nullptr;
	// The swapchain (render thread) lets go of the encoder's surface first.
	{
		std::unique_lock<std::mutex> lk(mutex_);
		cv_.wait_for(lk, std::chrono::seconds(3), [this] { return swapchain_gone_; });
	}
	AMediaCodec_stop(venc_);
	AMediaCodec_delete(venc_);
	venc_ = nullptr;
	if (aenc_ != nullptr) {
		AMediaCodec_stop(aenc_);
		AMediaCodec_delete(aenc_);
		aenc_ = nullptr;
	}
	const double secs = timeline_.elapsed_s(t0);
	if (!started || ms != AMEDIA_OK || frames_out_ == 0) {
		LOGW("video: NOT saved: the muxer %s (%llu frames encoded)", started ? "failed to stop" : "never started",
		     (unsigned long long)frames_out_);
		close(fd_);
		fd_ = -1;
		unlink(path_.c_str());
		if (host_->feedback) {
			host_->feedback(CaptureFeedback::Failed);
		}
		reset_session();
		state_ = State::Idle;
		return;
	}
	const int64_t t_mux = now_ns();

	// 3. Finalise in place (st3d + XMP), on the descriptor we own, before publishing.
	CaptureFacts f;
	f.make = host_->make;
	f.model = host_->model;
	f.software = host_->software;
	f.time = ctx0_.time;
	f.front = ctx0_.frame && ctx0_.frame->id.facing == Facing::Front;
	f.camera_name = ctx0_.cs_matches ? ctx0_.cs.camera.name : std::string();
	f.eye_w = layout_.eye_w;
	f.eye_h = layout_.eye_h;
	f.stored = stored_pinhole(rect0_, layout_.eye_w, layout_.eye_h, turn180_);
	f.baseline_mm = rect0_app_ ? rect0_.baseline_mm : (ctx0_.frame ? ctx0_.frame->calib.baseline_mm : 0);
	f.turn180 = turn180_;
	const Rectification rect_file = turn180_ ? rectification_turned_180(rect0_) : rect0_;
	RawCalibration raw_file;
	if (rect0_app_ && ctx0_.cs_matches && ctx0_.cs.raw_calib.valid) {
		raw_file = turn180_ ? raw_calibration_turned_180(ctx0_.cs.raw_calib) : ctx0_.cs.raw_calib;
		f.raw = &raw_file;
		f.rect = &rect_file;
	}
	f.calibration_generation = ctx0_.frame ? ctx0_.frame->calib_generation : 0;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		float med = 0;
		if (clip_median(conv_values_, &med)) {
			f.conv.valid = true;
			f.conv.c = med; // FORMAT.md 3.2: the median of the clip
			f.conv.source = ctx0_.conv.source;
		}
	}
	f.pixel_source = "stream";
	const dxrmedia::StereoMeta xmp = stereo_meta_of(f);
	dxrmedia::Mp4FinalizeOptions opt;
	opt.addSt3d = true;
	opt.xmp = &xmp;
	dxrmedia::Mp4FinalizeResult res;
	std::string err;
	const bool fin = dxrmedia::mp4_finalize_fd(fd_, opt, &res, &err);
	dxrmedia::Mp4Info info;
	std::string perr;
	const bool probed = dxrmedia::mp4_probe_fd(fd_, info, &perr);
	struct stat st = {};
	fstat(fd_, &st);
	fsync(fd_);
	close(fd_);
	fd_ = -1;
	const int64_t t_fin = now_ns();
	std::string boxes, tracks;
	for (const std::string &b : info.topLevel) {
		boxes += b + " ";
	}
	for (const dxrmedia::Mp4Track &t : info.tracks) {
		tracks += t.handler + "/" + t.sampleEntry + (t.mime.empty() ? "" : "(" + t.mime + ")") +
		          (t.hasSt3d ? "+st3d" : "") + " x" + std::to_string(t.sampleCount) + " ";
	}
	LOGW("video: finalize %s: st3d added %d, XMP %d, moov %s%s; boxes [%s]; tracks [%s]; metadata track %s",
	     fin ? "OK" : ("FAILED: " + err).c_str(), res.st3dAdded, (int)res.xmpWritten,
	     res.moovAtFront ? "before mdat (fast start)" : "AT THE END (not fast start)",
	     res.moovMovedToEnd ? " (moved)" : "", probed ? boxes.c_str() : perr.c_str(), tracks.c_str(),
	     info.metadataTrack >= 0 ? "present" : "ABSENT");
	LOGW("video: saved %s: %.2f MB, %.2f s, %llu frames in / %llu out (%llu dropped: encoder busy, %llu metadata "
	     "samples without a match), %llu audio frames; capture pass CPU %.2f ms per frame; end of stream + mux %.0f ms, "
	     "finalize %.0f ms",
	     name_.c_str(), st.st_size / 1048576.0, secs, (unsigned long long)frames_in_, (unsigned long long)frames_out_,
	     (unsigned long long)frames_dropped_busy_, (unsigned long long)meta_unmatched_,
	     (unsigned long long)audio_frames_, encode_cpu_n_ ? encode_cpu_ns_ / 1e6 / encode_cpu_n_ : 0.0,
	     (t_mux - t0) / 1e6, (t_fin - t_mux) / 1e6);

	// 4. Thumbnail (the clip's first stored eye, from the frame at the start) and publish.
	if (host_->thumbnail && ctx0_.frame) {
		const CpuStereoFrame &fr = *ctx0_.frame;
		Nv12Image img{fr.data.data(), fr.data.data() + fr.uv_offset, fr.y_pitch, fr.uv_pitch, fr.width / 2, fr.height};
		std::vector<uint8_t> px;
		uint32_t th = 0;
		const Rectification *r = fr.rect.get();
		if (make_thumbnail(img, r, turn180_, 256, &px, &th)) {
			host_->thumbnail(std::move(px), 256, th);
		}
	}
	if (fin && host_->publish) {
		PublishRequest pr;
		pr.path = path_;
		pr.display_name = name_;
		pr.mime = "video/mp4";
		pr.video = true;
		pr.date_taken_ms = ctx0_.time.unix_s * 1000;
		host_->publish(pr);
	} else if (!fin) {
		LOGW("video: %s stays in app-private storage (not published): finalisation failed", path_.c_str());
	}
	reset_session();
	state_ = State::Idle;
}

} // namespace dxrcam
