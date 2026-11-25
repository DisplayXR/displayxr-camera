// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Thumbnails, see thumbnail.h.
 */

#include "thumbnail.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace dxrcam {

namespace {

float
bilinear_y(const Nv12Image &m, uint32_t eye, double x, double y)
{
	const double xc = std::min(std::max(x, 0.0), m.eye_w - 1.0);
	const double yc = std::min(std::max(y, 0.0), m.eye_h - 1.0);
	const uint32_t x0 = (uint32_t)xc, y0 = (uint32_t)yc;
	const uint32_t x1 = std::min(x0 + 1, m.eye_w - 1), y1 = std::min(y0 + 1, m.eye_h - 1);
	const double fx = xc - x0, fy = yc - y0;
	const uint8_t *r0 = m.y + (size_t)y0 * m.y_pitch + (size_t)eye * m.eye_w;
	const uint8_t *r1 = m.y + (size_t)y1 * m.y_pitch + (size_t)eye * m.eye_w;
	const double a = r0[x0] + (r0[x1] - r0[x0]) * fx;
	const double b = r1[x0] + (r1[x1] - r1[x0]) * fx;
	return (float)(a + (b - a) * fy);
}

void
chroma(const Nv12Image &m, uint32_t eye, double x, double y, float *cb, float *cr)
{
	const uint32_t cw = m.eye_w / 2, ch = m.eye_h / 2;
	if (cw == 0 || ch == 0) {
		*cb = *cr = 128;
		return;
	}
	const uint32_t cx = (uint32_t)std::min(std::max(x * 0.5, 0.0), cw - 1.0);
	const uint32_t cy = (uint32_t)std::min(std::max(y * 0.5, 0.0), ch - 1.0);
	const uint8_t *p = m.uv + (size_t)cy * m.uv_pitch + 2 * ((size_t)eye * cw + cx);
	*cb = p[0];
	*cr = p[1];
}

uint8_t
clamp8(float v)
{
	return (uint8_t)std::min(255.0f, std::max(0.0f, v + 0.5f));
}

} // namespace

bool
make_thumbnail(const Nv12Image &img,
               const Rectification *rect,
               bool turn180,
               uint32_t out_w,
               std::vector<uint8_t> *rgba,
               uint32_t *out_h)
{
	if (img.y == nullptr || img.uv == nullptr || img.eye_w < 2 || img.eye_h < 2 || out_w == 0) {
		return false;
	}
	const uint32_t W = img.eye_w, H = img.eye_h;
	const uint32_t oh = std::max(1u, (uint32_t)std::lround((double)out_w * H / W));
	*out_h = oh;
	rgba->assign((size_t)out_w * oh * 4, 0);
	const uint32_t eye = turn180 ? 1 : 0;
	const bool use_rect = rect != nullptr && rect->valid && rect->width == W && rect->height == H;
	for (uint32_t j = 0; j < oh; j++) {
		for (uint32_t i = 0; i < out_w; i++) {
			float R = 0, G = 0, B = 0;
			int n = 0;
			for (int sj = 0; sj < 2; sj++) {
				for (int si = 0; si < 2; si++) {
					// Stored pixel centre -> rectified pixel of the source eye.
					double u = ((i + (si + 0.5) * 0.5) * W) / out_w - 0.5;
					double v = ((j + (sj + 0.5) * 0.5) * H) / oh - 0.5;
					if (turn180) {
						u = W - 1.0 - u;
						v = H - 1.0 - v;
					}
					double x = u, y = v;
					if (use_rect && !rect_to_raw(*rect, eye, u, v, &x, &y)) {
						continue;
					}
					const float Y = bilinear_y(img, eye, x, y);
					float cb, cr;
					chroma(img, eye, x, y, &cb, &cr);
					cb -= 128.0f;
					cr -= 128.0f;
					R += Y + 1.402f * cr;
					G += Y - 0.344136f * cb - 0.714136f * cr;
					B += Y + 1.772f * cb;
					n++;
				}
			}
			uint8_t *p = &(*rgba)[((size_t)j * out_w + i) * 4];
			if (n > 0) {
				p[0] = clamp8(R / n);
				p[1] = clamp8(G / n);
				p[2] = clamp8(B / n);
			}
			p[3] = 255;
		}
	}
	return true;
}

namespace {

float
bilinear_uv(const Nv12Image &m, uint32_t eye, double x, double y, int c)
{
	// CbCr samples sit at chroma pixel centres: chroma (i, j) covers luma 2i..2i+1.
	const uint32_t cw = m.eye_w / 2, ch = m.eye_h / 2;
	const double cx = std::min(std::max((x + 0.5) * 0.5 - 0.5, 0.0), cw - 1.0);
	const double cy = std::min(std::max((y + 0.5) * 0.5 - 0.5, 0.0), ch - 1.0);
	const uint32_t x0 = (uint32_t)cx, y0 = (uint32_t)cy;
	const uint32_t x1 = std::min(x0 + 1, cw - 1), y1 = std::min(y0 + 1, ch - 1);
	const double fx = cx - x0, fy = cy - y0;
	auto at = [&](uint32_t xi, uint32_t yi) {
		return (double)m.uv[(size_t)yi * m.uv_pitch + 2 * ((size_t)eye * cw + xi) + c];
	};
	const double a = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
	const double b = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
	return (float)(a + (b - a) * fy);
}

} // namespace

bool
rectify_to_rgba(const Nv12Image &img,
                const Rectification &rect,
                const StoredWindow &win,
                bool turn180,
                uint8_t *out,
                uint32_t stride,
                uint32_t threads)
{
	if (img.y == nullptr || img.uv == nullptr || img.eye_w < 2 || img.eye_h < 2 || out == nullptr ||
	    win.out_w == 0 || win.out_h == 0 || stride < 2 * win.out_w * 4 || !rect.valid ||
	    rect.width != img.eye_w || rect.height != img.eye_h) {
		return false;
	}
	const EyeMap maps[2] = {stored_eye_map(0, win, turn180), stored_eye_map(1, win, turn180)};
	auto rows = [&](uint32_t j0, uint32_t j1) {
		for (uint32_t j = j0; j < j1; j++) {
			uint8_t *row = out + (size_t)j * stride;
			for (uint32_t e = 0; e < 2; e++) {
				const EyeMap &m = maps[e];
				for (uint32_t i = 0; i < win.out_w; i++) {
					uint8_t *p = row + ((size_t)e * win.out_w + i) * 4;
					const double ru = m.ax * (double)i + m.bx, rv = m.ay * (double)j + m.by;
					double x, y;
					if (!rect_to_raw(rect, m.src_eye, ru, rv, &x, &y)) {
						p[0] = p[1] = p[2] = 0;
						p[3] = 255;
						continue;
					}
					const float Y = bilinear_y(img, m.src_eye, x, y);
					const float cb = bilinear_uv(img, m.src_eye, x, y, 0) - 128.0f;
					const float cr = bilinear_uv(img, m.src_eye, x, y, 1) - 128.0f;
					p[0] = clamp8(Y + 1.402f * cr);
					p[1] = clamp8(Y - 0.344136f * cb - 0.714136f * cr);
					p[2] = clamp8(Y + 1.772f * cb);
					p[3] = 255;
				}
			}
		}
	};
	const uint32_t n = std::max(1u, std::min(threads, 16u));
	if (n == 1) {
		rows(0, win.out_h);
		return true;
	}
	std::vector<std::thread> ts;
	for (uint32_t k = 0; k < n; k++) {
		const uint32_t a = win.out_h * k / n, b = win.out_h * (k + 1) / n;
		ts.emplace_back(rows, a, b);
	}
	for (std::thread &t : ts) {
		t.join();
	}
	return true;
}

void
downscale_rgba(const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch, uint32_t out_w,
               std::vector<uint8_t> *out, uint32_t *out_h)
{
	out_w = std::max(1u, std::min(out_w, w));
	const uint32_t oh = std::max(1u, (uint32_t)std::lround((double)out_w * h / w));
	*out_h = oh;
	out->assign((size_t)out_w * oh * 4, 0);
	for (uint32_t j = 0; j < oh; j++) {
		const uint32_t y0 = (uint32_t)((uint64_t)j * h / oh), y1 = std::max(y0 + 1, (uint32_t)((uint64_t)(j + 1) * h / oh));
		for (uint32_t i = 0; i < out_w; i++) {
			const uint32_t x0 = (uint32_t)((uint64_t)i * w / out_w),
			               x1 = std::max(x0 + 1, (uint32_t)((uint64_t)(i + 1) * w / out_w));
			uint32_t acc[4] = {0, 0, 0, 0}, n = 0;
			for (uint32_t y = y0; y < y1; y++) {
				const uint8_t *row = src + (size_t)y * pitch;
				for (uint32_t x = x0; x < x1; x++) {
					for (int c = 0; c < 4; c++) {
						acc[c] += row[x * 4 + c];
					}
					n++;
				}
			}
			uint8_t *p = &(*out)[((size_t)j * out_w + i) * 4];
			for (int c = 0; c < 4; c++) {
				p[c] = (uint8_t)((acc[c] + n / 2) / n);
			}
		}
	}
}

} // namespace dxrcam
