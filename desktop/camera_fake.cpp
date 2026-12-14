// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The synthetic camera, see camera_fake.h.
 */

#include "camera_fake.h"

#include "log.h"
#include "mono_clock.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dxrcam {

namespace {

struct Rgb
{
	float r, g, b; //!< 0..255
};

void
to_yuv(Rgb c, uint8_t *y, uint8_t *cb, uint8_t *cr)
{
	const auto q = [](float v) { return (uint8_t)std::min(255.0f, std::max(0.0f, v + 0.5f)); };
	*y = q(0.299f * c.r + 0.587f * c.g + 0.114f * c.b);
	*cb = q(128 - 0.168736f * c.r - 0.331264f * c.g + 0.5f * c.b);
	*cr = q(128 + 0.5f * c.r - 0.418688f * c.g - 0.081312f * c.b);
}

uint32_t
hash2(int x, int y)
{
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

//! 0..1, constant in a cell.
float
cell(float x, float y, float per_unit)
{
	return (float)(hash2((int)std::floor(x * per_unit), (int)std::floor(y * per_unit)) & 1023) / 1023.0f;
}

constexpr float kAspect = 16.0f / 9.0f;

//! A picture point in units of the picture's height: x 0 .. 16/9, y 0 .. 1.
Rgb
wall(float x, float y)
{
	const float t = 0.45f * cell(x, y, 9) + 0.35f * cell(x + 7, y + 3, 23) + 0.20f * cell(x + 1, y + 9, 61);
	return {50 + 120 * t, 60 + 90 * t + 40 * y, 90 + 60 * t + 50 * (1 - y)};
}

Rgb
disc(float dx, float dy, float r)
{
	const float a = std::atan2(dy, dx);
	const bool ring = std::fabs(std::fmod(r, 0.07f) - 0.035f) < 0.008f;
	const bool spoke = std::fmod(std::fabs(a) + 0.0001f, 0.5236f) < 0.02f / std::max(r, 0.05f) * 0.3f;
	const float t = cell(dx + 3, dy + 3, 40);
	if (ring || spoke) {
		return {30, 30, 30};
	}
	return {200 + 40 * t, 150 + 60 * t, 70 + 40 * t};
}

//! One eye's window into the side-by-side image.
struct Eye
{
	uint8_t *nv12;
	uint32_t w, h, half_w, e;
	float
	shift(float d) const //!< picture units: where content at disparity d moves in this eye
	{
		return (e == 0 ? 0.5f : -0.5f) * d * kAspect;
	}
	float
	px(float x) const
	{
		return x / kAspect * (float)half_w;
	}
	void
	set(uint32_t x, uint32_t y, uint8_t Y) const
	{
		nv12[(size_t)y * w + e * half_w + x] = Y;
	}
	void
	set_uv(uint32_t x, uint32_t y, uint8_t cb, uint8_t cr) const
	{
		uint8_t *p = nv12 + (size_t)w * h + (size_t)(y / 2) * w + (e * half_w + (x & ~1u));
		p[0] = cb;
		p[1] = cr;
	}
	//! The pixels of the picture rect x0 y0 .. x1 y1 at disparity @p d.
	struct Box
	{
		int ax, ay, bx, by;
	};
	Box
	box(float x0, float y0, float x1, float y1, float d) const
	{
		const float s = shift(d);
		return {std::max(0, (int)std::floor(px(x0 + s))), std::max(0, (int)std::floor(y0 * (float)h)),
		        std::min((int)half_w, (int)std::ceil(px(x1 + s))), std::min((int)h, (int)std::ceil(y1 * (float)h))};
	}
	//! Paint the picture rect x0 y0 .. x1 y1 with @p f(x, y, &rgb) -> covered.
	template <typename F>
	void
	paint(float x0, float y0, float x1, float y1, float d, F f) const
	{
		const float s = shift(d);
		const Box b = box(x0, y0, x1, y1, d);
		for (int y = b.ay; y < b.by; y++) {
			const float py = ((float)y + 0.5f) / (float)h;
			for (int x = b.ax; x < b.bx; x++) {
				Rgb c;
				if (!f(((float)x + 0.5f) / (float)half_w * kAspect - s, py, &c)) {
					continue;
				}
				uint8_t Y, cb, cr;
				to_yuv(c, &Y, &cb, &cr);
				set((uint32_t)x, (uint32_t)y, Y);
				if ((y & 1) == 0 && (x & 1) == 0) {
					set_uv((uint32_t)x, (uint32_t)y, cb, cr);
				}
			}
		}
	}
};

//! The ball: where it is at a time, in picture units.
constexpr float kBallR = 0.075f;
void
ball_at(double t_s, float *x, float *y)
{
	*x = kAspect * (0.5f + 0.36f * (float)std::sin(t_s * 1.1));
	*y = 0.72f + 0.06f * (float)std::sin(t_s * 2.3);
}

// Seven segments, bits a..g (top, top right, bottom right, bottom, bottom left, top left, middle).
const uint8_t kDigits[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

bool
read_all(const std::string &path, std::vector<uint8_t> *out)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (f == nullptr) {
		return false;
	}
	out->clear();
	uint8_t buf[65536];
	for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) {
		out->insert(out->end(), buf, buf + n);
	}
	const bool ok = std::ferror(f) == 0;
	std::fclose(f);
	return ok && !out->empty();
}

//! ".../name_3840x2160.nv12" -> 3840, 2160.
bool
size_in_name(const std::string &path, uint32_t *w, uint32_t *h)
{
	const size_t dot = path.rfind(".nv12"), us = path.rfind('_');
	unsigned a = 0, b = 0;
	if (dot == std::string::npos || us == std::string::npos || us > dot ||
	    std::sscanf(path.c_str() + us, "_%ux%u.nv12", &a, &b) != 2 || a < 4 || b < 2 || a > 16384 || b > 16384) {
		return false;
	}
	*w = a;
	*h = b;
	return true;
}

bool
load_file(const std::string &path, uint32_t *w, uint32_t *h, std::vector<uint8_t> *nv12, std::string *why)
{
	std::vector<uint8_t> bytes;
	if (!read_all(path, &bytes)) {
		*why = "cannot read " + path;
		return false;
	}
	if (path.size() > 5 && path.compare(path.size() - 5, 5, ".nv12") == 0) {
		if (!size_in_name(path, w, h) || bytes.size() < (size_t)*w * *h * 3 / 2) {
			*why = "raw NV12 must be named ..._<width>x<height>.nv12 and hold one whole frame";
			return false;
		}
		*nv12 = std::move(bytes);
		return true;
	}
	int iw = 0, ih = 0, n = 0;
	stbi_uc *px = stbi_load_from_memory(bytes.data(), (int)bytes.size(), &iw, &ih, &n, 3);
	if (px == nullptr || iw < 4 || ih < 2) {
		*why = "not a JPEG or PNG picture: " + path;
		stbi_image_free(px);
		return false;
	}
	*w = (uint32_t)iw & ~3u;
	*h = (uint32_t)ih & ~1u;
	nv12->resize((size_t)*w * *h * 3 / 2);
	for (uint32_t y = 0; y < *h; y++) {
		for (uint32_t x = 0; x < *w; x++) {
			const stbi_uc *p = px + ((size_t)y * (size_t)iw + x) * 3;
			uint8_t cb, cr;
			to_yuv({(float)p[0], (float)p[1], (float)p[2]}, &(*nv12)[(size_t)y * *w + x], &cb, &cr);
			if ((x & 1) == 0 && (y & 1) == 0) {
				uint8_t *c = &(*nv12)[(size_t)*w * *h + (size_t)(y / 2) * *w + x];
				c[0] = cb;
				c[1] = cr;
			}
		}
	}
	stbi_image_free(px);
	return true;
}

} // namespace

bool
parse_fake_selector(const std::string &sel, FakeOptions *out, std::string *why)
{
	*out = FakeOptions();
	why->clear();
	if (sel.compare(0, 5, "file:") == 0) {
		out->file = sel.substr(5);
		out->fps = 30;
		return true;
	}
	if (sel != "fake" && sel.compare(0, 5, "fake:") != 0) {
		return false;
	}
	std::string rest = sel.size() > 5 ? sel.substr(5) : std::string();
	while (!rest.empty()) {
		const size_t comma = rest.find(',');
		const std::string o = rest.substr(0, comma);
		rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
		const auto stay = [&](DesktopCameraState s) {
			out->hold = true;
			out->state = s;
		};
		const int fps = std::atoi(o.c_str());
		if (fps > 0 && fps <= 240) {
			out->fps = (float)fps;
		} else if (o == "full") {
			out->h = 1080;
		} else if (o == "swap") {
			out->swapped = true;
		} else if (o == "unplug") {
			out->unplug = true;
		} else if (o == "nomic") {
			out->mic = FakeMicrophone::Mode::None;
		} else if (o == "micdenied") {
			out->mic = FakeMicrophone::Mode::Denied;
		} else if (o == "micask") {
			out->mic = FakeMicrophone::Mode::Ask;
		} else if (o == "micdrop") {
			out->mic = FakeMicrophone::Mode::Drop;
		} else if (o == "none") {
			stay(DesktopCameraState::NoCamera);
		} else if (o == "opening") {
			stay(DesktopCameraState::Opening);
		} else if (o == "permission") {
			stay(DesktopCameraState::WaitingPermission);
		} else if (o == "denied") {
			stay(DesktopCameraState::Denied);
		} else if (o == "busy") {
			stay(DesktopCameraState::InUse);
		} else if (o == "stalled") {
			stay(DesktopCameraState::Stalled);
		} else if (o == "failed") {
			stay(DesktopCameraState::Failed);
		} else {
			*why = "unknown option of the fake camera: " + o;
			return false;
		}
	}
	return true;
}

void
draw_fake_scene(uint32_t w, uint32_t h, bool half, std::vector<uint8_t> *nv12)
{
	(void)half; // the eye's own shape says it: the scene is drawn in picture units
	nv12->assign((size_t)w * h * 3 / 2, 128);
	for (uint32_t e = 0; e < 2; e++) {
		const Eye eye{nv12->data(), w, h, w / 2, e};
		eye.paint(-1, 0, 4, 1, kFakeFar, [](float x, float y, Rgb *c) {
			*c = wall(x, y);
			return true;
		});
		const float cx = kAspect / 2, cy = 0.46f, R = 0.30f;
		eye.paint(cx - R, cy - R, cx + R, cy + R, kFakeMid, [&](float x, float y, Rgb *c) {
			const float dx = x - cx, dy = y - cy, r = std::sqrt(dx * dx + dy * dy);
			*c = disc(dx, dy, r);
			return r <= R;
		});
		const Rgb mark = e == 0 ? Rgb{220, 30, 30} : Rgb{30, 60, 230};
		eye.paint(0.03f, 0.03f, 0.09f, 0.09f, 0.0f, [&](float, float, Rgb *c) {
			*c = mark;
			return true;
		});
	}
}

void
draw_fake_motion(uint32_t w, uint32_t h, bool half, uint64_t index, double t_s, bool flash, uint8_t *nv12)
{
	(void)half;
	const float br = kBallR;
	float bx, by;
	ball_at(t_s, &bx, &by);
	for (uint32_t e = 0; e < 2; e++) {
		const Eye eye{nv12, w, h, w / 2, e};
		eye.paint(kFakeFlashX, kFakeFlashY, kFakeFlashX + kFakeFlashSize, kFakeFlashY + kFakeFlashSize, 0.0f,
		          [&](float, float, Rgb *c) {
			          *c = flash ? Rgb{255, 255, 255} : Rgb{15, 15, 15};
			          return true;
		          });
		// The frame counter: six digits under the disc.
		uint64_t v = index % 1000000;
		const float dh = 0.07f, dw = 0.04f, th = 0.011f, gap = 0.018f;
		float x = kAspect / 2 + 3 * (dw + gap) - gap;
		for (int i = 0; i < 6; i++, v /= 10, x -= dw + gap) {
			const uint8_t bits = kDigits[v % 10];
			const float l = x - dw, top = 0.87f;
			eye.paint(l - 0.008f, top - 0.012f, x + 0.010f, top + dh + 0.012f, kFakeMid, [&](float px, float py, Rgb *c) {
				const float u = px - l, q = py - top;
				const bool in = u >= 0 && u <= dw && q >= 0 && q <= dh;
				const bool upper = q < dh * 0.5f;
				const bool on = in && (((bits & 1) && q < th) || ((bits & 8) && q > dh - th) ||
				                       ((bits & 64) && std::fabs(q - dh * 0.5f) < th * 0.5f) ||
				                       (u > dw - th && (bits & (upper ? 2 : 4))) || (u < th && (bits & (upper ? 32 : 16))));
				*c = on ? Rgb{255, 255, 255} : Rgb{15, 15, 15};
				return true;
			});
		}
		eye.paint(bx - br, by - br, bx + br, by + br, kFakeNear, [&](float px, float py, Rgb *c) {
			const float dx = px - bx, dy = py - by, r = std::sqrt(dx * dx + dy * dy);
			const float t = cell(dx + 5, dy + 5, 55);
			*c = {40 + 60 * t, 190 + 50 * t, 90 + 60 * t};
			return r <= br;
		});
	}
}

void
clear_fake_motion(uint32_t w, uint32_t h, double t_s, const uint8_t *scene, uint8_t *nv12)
{
	float x, y;
	ball_at(t_s, &x, &y);
	for (uint32_t e = 0; e < 2; e++) {
		const Eye eye{nv12, w, h, w / 2, e};
		const Eye::Box b = eye.box(x - kBallR, y - kBallR, x + kBallR, y + kBallR, kFakeNear);
		if (b.ax >= b.bx) {
			continue;
		}
		const size_t from = e * (size_t)(w / 2) + (size_t)(b.ax & ~1), n = (size_t)((b.bx + 1) & ~1) - (size_t)(b.ax & ~1);
		for (int r = b.ay; r < b.by; r++) {
			const size_t luma = (size_t)r * w + from, chroma = (size_t)w * h + (size_t)(r / 2) * w + from;
			std::memcpy(nv12 + luma, scene + luma, n);
			if ((r & 1) == 0) {
				std::memcpy(nv12 + chroma, scene + chroma, n);
			}
		}
	}
}

FakeCamera::~FakeCamera()
{
	stop();
}

bool
FakeCamera::start(const FakeOptions &o)
{
	stop();
	opt_ = o;
	if (!o.file.empty()) {
		std::string why;
		if (!load_file(o.file, &opt_.w, &opt_.h, &base_, &why)) {
			begin_stream("Picture file", 0, 0, 0);
			set_state(DesktopCameraState::Failed, why);
			return false;
		}
		begin_stream("Picture file", opt_.w, opt_.h, o.fps);
	} else {
		begin_stream("Synthetic 3D camera", o.w, o.h, o.fps);
		if (!o.hold) {
			draw_fake_scene(o.w, o.h, o.h == 2160, &base_);
		}
	}
	if (o.hold) {
		set_state(o.state);
		return true;
	}
	quit_ = false;
	thread_ = std::thread(&FakeCamera::run, this);
	return true;
}

void
FakeCamera::stop()
{
	quit_ = true;
	if (thread_.joinable()) {
		thread_.join();
	}
}

void
FakeCamera::run()
{
	// The scene once; then only what moves, so that a test on a slow computer
	// measures the app and not this picture.
	std::vector<uint8_t> buf(base_);
	CpuStereoFrame swapped;
	double drawn = -1; //!< the time of the ball in buf
	const int64_t start = mono_now_ns();
	const int64_t t0 = start / kFakeFlashPeriodNs * kFakeFlashPeriodNs; // a frame on every flash
	const double period = 1e9 / (double)std::max(1.0f, opt_.fps);
	const uint64_t first = (uint64_t)((double)(start - t0) / period);
	bool gone = false;
	for (uint64_t at = first + 1; !quit_; at++) {
		const int64_t now = mono_now_ns();
		at = std::max(at, (uint64_t)((double)(now - t0) / period)); // too slow for the rate: leave some out
		const int64_t due = t0 + (int64_t)std::llround((double)at * period);
		if (due > now) {
			std::this_thread::sleep_for(std::chrono::nanoseconds(due - now));
		}
		const uint64_t n = at - first;
		const double t = (double)(due - start) / 1e9;
		if (opt_.unplug && (std::fmod(t, 12.0) >= 8.0) != gone) {
			gone = !gone;
			set_state(gone ? DesktopCameraState::Lost : DesktopCameraState::Opening);
		}
		if (gone) {
			continue;
		}
		Nv12View v;
		v.w = opt_.w;
		v.h = opt_.h;
		v.y_pitch = v.uv_pitch = opt_.w;
		v.y = base_.data();
		if (opt_.file.empty()) {
			if (drawn >= 0) {
				clear_fake_motion(opt_.w, opt_.h, drawn, base_.data(), buf.data());
			}
			drawn = t;
			draw_fake_motion(opt_.w, opt_.h, opt_.h == 2160, n, t, due % kFakeFlashPeriodNs < kFakeFlashNs, buf.data());
			v.y = buf.data();
		}
		if (opt_.swapped) {
			// The camera that has its eyes the wrong way round.
			v.uv = v.y + (size_t)opt_.w * opt_.h;
			fill_sbs_frame(v, EyeLayout::Full, true, &swapped);
			v.y = swapped.data.data();
		}
		v.uv = v.y + (size_t)opt_.w * opt_.h;
		publish(v, due);
	}
}

} // namespace dxrcam
