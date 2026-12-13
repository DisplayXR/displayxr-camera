// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  NV12 shared-memory pair source, see nv12_pair_source.h.
 */

#include "nv12_pair_source.h"

#include "log.h"

#include <cstring>

namespace dxrcam {

bool
Nv12PairSource::init(const VkCtx &ctx, CameraFeed *camera, uint32_t slots)
{
	ctx_ = ctx;
	camera_ = camera;
	slots_ = slots > kMaxSlots ? kMaxSlots : slots;
	return true;
}

void
Nv12PairSource::destroy()
{
	for (auto &s : staging_) {
		vk_destroy_buffer(ctx_, &s);
	}
	vk_destroy_image(ctx_, &y_);
	vk_destroy_image(ctx_, &uv_);
	have_ = false;
}

bool
Nv12PairSource::prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out)
{
	auto f = camera_->latest();
	const bool held = !f;
	if (held) {
		f = camera_->held(); // switching cameras: the closed stream's last frame, not black
	}
	if (!f) {
		// Not streaming and nothing held (paused, refused, unavailable): no
		// picture rather than a frozen one; the UI shows the camera card.
		have_ = false;
		uploaded_index_ = 0;
		return false;
	}
	pair_.held = held;
	if ((f->time.frame_index != uploaded_index_ || f->stream_generation != uploaded_gen_) && f->width >= 2 &&
	    f->height >= 2 && slot < slots_) {
		const uint32_t w = f->width, h = f->height;
		if (y_.w != w || y_.h != h) {
			// A new stream size: the GPU must be done with the old images.
			vkDeviceWaitIdle(ctx_.device);
			vk_destroy_image(ctx_, &y_);
			vk_destroy_image(ctx_, &uv_);
			if (!vk_create_sampled_image(ctx_, w, h, VK_FORMAT_R8_UNORM, &y_) ||
			    !vk_create_sampled_image(ctx_, w / 2, h / 2, VK_FORMAT_R8G8_UNORM, &uv_)) {
				LOGE("source: cannot create %ux%u NV12 textures", w, h);
				return false;
			}
			LOGW("source: NV12 textures %ux%u (+ CbCr %ux%u)", w, h, w / 2, h / 2);
		}
		VkBufferMem &st = staging_[slot];
		if (st.size < f->data.size()) {
			vk_destroy_buffer(ctx_, &st);
			if (!vk_create_host_buffer(ctx_, f->data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st)) {
				LOGE("source: cannot create a staging buffer");
				return false;
			}
		}
		std::memcpy(st.mapped, f->data.data(), f->data.size());
		vk_record_upload(cmd, st.buffer, 0, f->y_pitch, &y_);
		vk_record_upload(cmd, st.buffer, f->uv_offset, f->uv_pitch / 2, &uv_);
		uploaded_index_ = f->time.frame_index;
		uploaded_gen_ = f->stream_generation;

		pair_.kind = PixelKind::Nv12;
		// A half side-by-side camera's eye is shown twice as wide as it is stored
		// (the picture's SHAPE is all eye_w x eye_h says downstream).
		pair_.eye_w = (uint32_t)((float)(w / 2) * f->pixel_aspect + 0.5f);
		pair_.eye_h = h;
		pair_.calib = f->calib; // this frame's stream, not the camera's current one
		pair_.calib.generation = f->calib_generation;
		pair_.id = f->id;
		pair_.time = f->time;
		for (uint32_t e = 0; e < 2; e++) {
			pair_.eye[e].plane0 = y_.view;
			pair_.eye[e].plane1 = uv_.view;
			pair_.eye[e].uv_offset[0] = 0.5f * (float)e;
			pair_.eye[e].uv_offset[1] = 0.0f;
			pair_.eye[e].uv_scale[0] = 0.5f;
			pair_.eye[e].uv_scale[1] = 1.0f;
		}
		have_ = true;
	}
	if (have_) {
		*out = pair_;
	}
	return have_;
}

LumaPair
Nv12PairSource::latest_luma()
{
	LumaPair l;
	auto f = camera_->latest();
	if (!f || f->width < 2) {
		return l;
	}
	l.keepalive = f;
	l.left = f->data.data();
	l.right = f->data.data() + f->width / 2;
	l.pitch = f->y_pitch;
	l.eye_w = f->width / 2;
	l.eye_h = f->height;
	l.frame_index = f->time.frame_index;
	l.stream_generation = f->stream_generation;
	return l;
}

} // namespace dxrcam
