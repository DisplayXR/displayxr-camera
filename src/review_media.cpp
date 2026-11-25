// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "review_media.h"
#include "thumbnail.h"

#include "dxrmedia/stills.h"
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <thread>
#include <unistd.h>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"

namespace dxrcam {

namespace {

constexpr uint32_t kThumbW = 256; // the rail's thumbnail width (still_capture.cpp)

struct Decoded
{
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	bool ok = false;
};

void
decode_span(const std::vector<uint8_t> &file, const dxrmedia::ImageSpan *span, uint32_t max_w, Decoded *out)
{
	if (span == nullptr || span->offset + span->size > file.size() || span->size > (uint64_t)INT32_MAX) {
		return;
	}
	int w = 0, h = 0, n = 0;
	stbi_uc *px = stbi_load_from_memory(file.data() + span->offset, (int)span->size, &w, &h, &n, 4);
	if (px == nullptr || w <= 0 || h <= 0) {
		if (px != nullptr) {
			stbi_image_free(px);
		}
		return;
	}
	if ((uint32_t)w > max_w) {
		downscale_rgba(px, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4, max_w, &out->rgba, &out->h);
		out->w = max_w;
	} else {
		out->rgba.assign(px, px + (size_t)w * h * 4);
		out->w = (uint32_t)w;
		out->h = (uint32_t)h;
	}
	stbi_image_free(px);
	out->ok = true;
}

} // namespace

ReviewMedia
review_media_from_meta(const dxrmedia::StereoMeta &m, uint32_t eye_w, uint32_t eye_h, bool video)
{
	ReviewMedia r;
	r.video = video;
	r.eye_w = m.eyeWidth ? (uint32_t)*m.eyeWidth : eye_w;
	r.eye_h = m.eyeHeight ? (uint32_t)*m.eyeHeight : eye_h;
	if (m.convergence && std::isfinite(*m.convergence)) {
		r.has_convergence = true;
		r.as_shot = (float)*m.convergence;
	}
	if (m.focalFrac && m.baselineMm && *m.focalFrac > 0 && *m.baselineMm > 0) {
		r.has_scale = true;
		r.focal_frac = (float)*m.focalFrac;
		r.baseline_mm = (float)*m.baselineMm;
	}
	if (!m.cameraName.empty()) {
		r.camera_label = m.cameraName;
	} else if (m.facing == "front") {
		r.camera_label = "Front camera";
	} else if (m.facing == "rear") {
		r.camera_label = "Rear camera";
	}
	return r;
}

bool
read_fd_fully(int fd, std::vector<uint8_t> *out, size_t max_bytes)
{
	out->clear();
	uint8_t buf[1 << 16];
	for (;;) {
		const ssize_t n = read(fd, buf, sizeof buf);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return false;
		}
		if (n == 0) {
			return true;
		}
		if (out->size() + (size_t)n > max_bytes) {
			return false;
		}
		out->insert(out->end(), buf, buf + n);
	}
}

bool
load_review_still(const std::vector<uint8_t> &file, uint32_t max_w, ReviewStill *out, std::string *error)
{
	*out = ReviewStill();
	const dxrmedia::StillFile f = dxrmedia::read_still(file);
	if (f.status == dxrmedia::ReadStatus::Invalid || f.left() == nullptr) {
		if (error) {
			*error = "not a readable photo (" + f.error + ")";
		}
		return false;
	}
	if (max_w == 0) {
		max_w = 1;
	}
	Decoded l, r;
	const dxrmedia::ImageSpan *rs = f.right();
	std::thread tr;
	if (rs != nullptr) {
		tr = std::thread([&] { decode_span(file, rs, max_w, &r); });
	}
	decode_span(file, f.left(), max_w, &l);
	if (tr.joinable()) {
		tr.join();
	}
	if (!l.ok) {
		if (error) {
			*error = "the photo's left view does not decode";
		}
		return false;
	}
	out->w = l.w;
	out->h = l.h;
	out->left = std::move(l.rgba);
	const bool stereo = r.ok && r.w == out->w && r.h == out->h;
	if (stereo) {
		out->right = std::move(r.rgba);
	}
	const bool ours = f.status == dxrmedia::ReadStatus::Ours;
	out->media = ours ? review_media_from_meta(f.meta.stereo, out->w, out->h, false) : ReviewMedia();
	if (!ours) {
		out->media.eye_w = out->w;
		out->media.eye_h = out->h;
	}
	out->media.stereo = stereo;
	downscale_rgba(out->left.data(), out->w, out->h, out->w * 4, std::min(kThumbW, out->w), &out->thumb,
	               &out->thumb_h);
	out->thumb_w = std::min(kThumbW, out->w);
	return true;
}

bool
load_review_clip_meta(int fd, ReviewMedia *out, std::string *error)
{
	dxrmedia::Mp4Info info;
	std::string err;
	if (!dxrmedia::mp4_probe_fd(fd, info, &err)) {
		if (error) {
			*error = "not a readable clip (" + err + ")";
		}
		return false;
	}
	dxrmedia::StereoMeta m;
	if (info.hasXmp && dxrmedia::xmp_parse(info.xmpPacket, m)) {
		*out = review_media_from_meta(m, 0, 0, true);
	} else {
		*out = ReviewMedia();
		out->video = true;
	}
	return true;
}

} // namespace dxrcam
