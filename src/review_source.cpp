// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "review_source.h"
#include "log.h"

#include <cstring>

namespace dxrcam {

bool
ReviewSource::init(const VkCtx &ctx, uint32_t slots)
{
	ctx_ = ctx;
	slots_ = slots > kMaxSlots ? kMaxSlots : slots;
#ifdef __ANDROID__
	ahb_.init(ctx, &later_, slots_ + 1);
#endif
	return true;
}

bool
ReviewSource::hardware_frames() const
{
#ifdef __ANDROID__
	return ahb_.ready();
#else
	return false;
#endif
}

void
ReviewSource::frame_begun()
{
	later_.frame_begun();
}

void
ReviewSource::release_imports()
{
	// The frames in flight may still sample the clip's buffers: its images (and
	// the decoder's buffers they hold) go once those frames completed. No device
	// wait: the runtime shares the device and queue (src/deferred_release.h).
	std::vector<std::shared_ptr<const ClipFrame>> keep;
	for (auto &h : held_) {
		if (h) {
			keep.push_back(std::move(h));
		}
		h.reset();
	}
	if (hw_frame_) {
		keep.push_back(std::move(hw_frame_));
	}
	hw_frame_.reset();
	if (!keep.empty()) {
		auto k = std::make_shared<std::vector<std::shared_ptr<const ClipFrame>>>(std::move(keep));
		later_.retire([k] { k->clear(); }, slots_ + 1);
	}
	ext_view_ = VK_NULL_HANDLE;
	ext_image_ = VK_NULL_HANDLE;
	if (shown_ == Shown::External) {
		shown_ = Shown::None;
	}
#ifdef __ANDROID__
	ahb_.retire_all();
#endif
}

void
ReviewSource::destroy()
{
	for (auto &s : staging_) {
		vk_destroy_buffer(ctx_, &s);
	}
	vk_destroy_image(ctx_, &rgba_);
	vk_destroy_image(ctx_, &y_);
	vk_destroy_image(ctx_, &uv_);
	later_.flush(); // the device is idle (destroy's contract)
	for (auto &h : held_) {
		h.reset();
	}
	hw_frame_.reset();
#ifdef __ANDROID__
	ahb_.destroy();
#endif
	shown_ = Shown::None;
	std::lock_guard<std::mutex> lk(mutex_);
	still_.reset();
	frame_.reset();
}

void
ReviewSource::set_still(std::shared_ptr<const StillPixels> s)
{
	std::lock_guard<std::mutex> lk(mutex_);
	still_ = std::move(s);
	frame_.reset();
	gen_++;
}

void
ReviewSource::set_frame(std::shared_ptr<const ClipFrame> f)
{
	std::lock_guard<std::mutex> lk(mutex_);
	frame_ = std::move(f);
	still_.reset();
	// Same generation while the frames of one clip keep coming: the serial
	// decides the upload; a fresh clip is set after clear().
}

void
ReviewSource::clear()
{
	std::lock_guard<std::mutex> lk(mutex_);
	still_.reset();
	frame_.reset();
	gen_++;
}

bool
ReviewSource::ensure(VkImageMem *img, uint32_t w, uint32_t h, VkFormat f)
{
	if (img->image != VK_NULL_HANDLE && img->w == w && img->h == h) {
		return true;
	}
	if (img->image != VK_NULL_HANDLE) {
		// Another capture's size: frames in flight may still sample the old image;
		// it goes once they completed (no device wait, src/deferred_release.h).
		const VkCtx c = ctx_;
		VkImageMem old = *img;
		later_.retire([c, old]() mutable { vk_destroy_image(c, &old); }, slots_ + 1);
		*img = VkImageMem();
	}
	if (!vk_create_sampled_image(ctx_, w, h, f, img)) {
		LOGE("review: cannot create a %ux%u texture", w, h);
		return false;
	}
	return true;
}

bool
ReviewSource::ensure_staging(uint32_t slot, size_t bytes)
{
	VkBufferMem &st = staging_[slot];
	if (st.size >= bytes) {
		return true;
	}
	vk_destroy_buffer(ctx_, &st);
	if (!vk_create_host_buffer(ctx_, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st)) {
		LOGE("review: cannot create a %zu-byte staging buffer", bytes);
		return false;
	}
	return true;
}

bool
ReviewSource::prepare(VkCommandBuffer cmd, uint32_t slot, bool two_d, RectifiedStereoPair *out)
{
	std::shared_ptr<const StillPixels> still;
	std::shared_ptr<const ClipFrame> frame;
	uint64_t gen;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		still = still_;
		frame = frame_;
		gen = gen_;
	}
	if (slot >= slots_) {
		return false;
	}
	if (gen != uploaded_gen_) {
		uploaded_gen_ = gen;
		uploaded_serial_ = 0;
		shown_ = Shown::None;
		if (still && still->w > 0 && still->h > 0 && still->left.size() >= (size_t)still->w * still->h * 4) {
			// One side-by-side RGBA image, the left view in the left half.
			const uint32_t w = still->w, h = still->h;
			const bool mono = still->right.size() < (size_t)w * h * 4;
			const size_t row = (size_t)w * 4, bytes = row * 2 * h;
			if (!ensure(&rgba_, 2 * w, h, VK_FORMAT_R8G8B8A8_UNORM) || !ensure_staging(slot, bytes)) {
				return false;
			}
			uint8_t *dst = (uint8_t *)staging_[slot].mapped;
			for (uint32_t y = 0; y < h; y++) {
				std::memcpy(dst + (size_t)y * row * 2, still->left.data() + (size_t)y * row, row);
				std::memcpy(dst + (size_t)y * row * 2 + row,
				            (mono ? still->left : still->right).data() + (size_t)y * row, row);
			}
			vk_record_upload(cmd, staging_[slot].buffer, 0, 2 * w, &rgba_);
			shown_ = Shown::Still;
			mono_ = mono;
			eye_w_ = w;
			eye_h_ = h;
		}
	}
	if (frame && frame->buffer != nullptr && frame->w >= 2 && frame->h >= 2 && frame->serial != uploaded_serial_) {
#ifdef __ANDROID__
		AhbImporter::Imported im;
		VkSampler smp = VK_NULL_HANDLE;
		uint64_t gen = 0;
		if (!ahb_.import(frame->buffer, &im, &smp, &gen)) {
			if (!hw_failed_) {
				LOGW("review: a decoded frame cannot be imported: back to the CPU path");
			}
			hw_failed_ = true;
			return false;
		}
		// The frame shown until now goes back to the decoder's side (its image is
		// read by the frames before this one only; queue order covers them).
		if (ext_image_ != VK_NULL_HANDLE) {
			ahb_.release(cmd, ext_image_);
		}
		ahb_.acquire(cmd, im.image);
		ext_image_ = im.image;
		ext_view_ = im.view;
		ext_sampler_ = smp;
		ext_gen_ = gen;
		ext_sx_ = (float)frame->w / (float)im.w;
		ext_sy_ = (float)frame->h / (float)im.h;
		hw_frame_ = frame;
		uploaded_serial_ = frame->serial;
		shown_ = Shown::External;
		mono_ = false;
		eye_w_ = frame->w / 2;
		eye_h_ = frame->h;
#endif
	} else if (frame && frame->w >= 2 && frame->h >= 2 && frame->serial != uploaded_serial_ &&
	           frame->nv12.size() >= (size_t)frame->w * frame->h * 3 / 2) {
		const uint32_t w = frame->w & ~1u, h = frame->h & ~1u;
		if (!ensure(&y_, w, h, VK_FORMAT_R8_UNORM) || !ensure(&uv_, w / 2, h / 2, VK_FORMAT_R8G8_UNORM) ||
		    !ensure_staging(slot, frame->nv12.size())) {
			return false;
		}
		std::memcpy(staging_[slot].mapped, frame->nv12.data(), frame->nv12.size());
		vk_record_upload(cmd, staging_[slot].buffer, 0, frame->w, &y_);
		vk_record_upload(cmd, staging_[slot].buffer, (VkDeviceSize)frame->w * frame->h, frame->w / 2, &uv_);
		uploaded_serial_ = frame->serial;
		shown_ = Shown::Clip;
		mono_ = false;
		eye_w_ = w / 2;
		eye_h_ = h;
	}
	if (shown_ == Shown::None) {
		return false;
	}
	// This slot's GPU work reads the shown hardware frame: its buffer stays out
	// of the decoder's hands until the slot comes round again (its fence passed).
	if (slot < kMaxSlots) {
		held_[slot] = shown_ == Shown::External ? hw_frame_ : nullptr;
	}
	RectifiedStereoPair p;
	p.eye_w = eye_w_;
	p.eye_h = eye_h_;
	p.id.valid = true;
	p.id.facing = Facing::Rear;   // file pixels: never mirrored (FORMAT.md §0)
	p.id.orientation_deg = 0;     // and already upright
	for (uint32_t e = 0; e < 2; e++) {
		// 2D (or a mono file): both displayed eyes sample the left half.
		const uint32_t half = (two_d || mono_) ? 0 : e;
		SampledEye &s = p.eye[e];
		if (shown_ == Shown::External) {
			p.kind = PixelKind::External;
			s.plane0 = ext_view_;
			s.plane1 = ext_view_; // bound, unused
			p.ycbcr_sampler = ext_sampler_;
			p.ycbcr_gen = ext_gen_;
		} else if (shown_ == Shown::Still) {
			p.kind = PixelKind::Rgba;
			s.plane0 = rgba_.view;
			s.plane1 = rgba_.view; // bound, unused
		} else {
			p.kind = PixelKind::Nv12Video;
			s.plane0 = y_.view;
			s.plane1 = uv_.view;
		}
		s.uv_offset[0] = 0.5f * (float)half;
		s.uv_offset[1] = 0.0f;
		s.uv_scale[0] = 0.5f;
		s.uv_scale[1] = 1.0f;
		if (shown_ == Shown::External) {
			// The decoder's buffer may be padded past the picture (crop at the origin).
			s.uv_offset[0] *= ext_sx_;
			s.uv_scale[0] *= ext_sx_;
			s.uv_scale[1] = ext_sy_;
		}
	}
	*out = p;
	return true;
}

} // namespace dxrcam
