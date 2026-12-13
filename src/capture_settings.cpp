// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Capture sizes, see capture_settings.h.
 */

#include "capture_settings.h"

#include "capture_geometry.h"

#include <cmath>
#include <cstdio>
#include <sstream>

namespace dxrcam {

std::string
format_settings(const CaptureSettings &s)
{
	std::string t;
	t += std::string("photo=") + (s.photo == PhotoSize::Full ? "full" : "fast") + "\n";
	t += std::string("video=") + (s.video == StreamSize::Smooth ? "smooth" : "full") + "\n";
	t += std::string("shape=") + (s.shape == PictureShape::Fill ? "fill" : "whole") + "\n";
	return t;
}

CaptureSettings
parse_settings(const std::string &text)
{
	CaptureSettings s;
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line == "photo=full") {
			s.photo = PhotoSize::Full;
		} else if (line == "photo=fast") {
			s.photo = PhotoSize::Fast;
		} else if (line == "video=full") {
			s.video = StreamSize::Full;
		} else if (line == "video=smooth") {
			s.video = StreamSize::Smooth;
		} else if (line == "shape=whole") {
			s.shape = PictureShape::Whole;
		} else if (line == "shape=fill") {
			s.shape = PictureShape::Fill;
		}
	}
	return s;
}

CaptureSettings
load_settings(const std::string &path)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (f == nullptr) {
		return CaptureSettings();
	}
	std::string text;
	char b[256];
	size_t n;
	while ((n = std::fread(b, 1, sizeof(b), f)) > 0 && text.size() < 4096) {
		text.append(b, n);
	}
	std::fclose(f);
	return parse_settings(text);
}

bool
save_settings(const std::string &path, const CaptureSettings &s)
{
	// Write a sibling, then rename: a crash mid-write never leaves half a file.
	const std::string tmp = path + ".tmp";
	FILE *f = std::fopen(tmp.c_str(), "wb");
	if (f == nullptr) {
		return false;
	}
	const std::string t = format_settings(s);
	const bool ok = std::fwrite(t.data(), 1, t.size(), f) == t.size();
	if (std::fclose(f) != 0 || !ok) {
		std::remove(tmp.c_str());
		return false;
	}
#ifdef _WIN32
	std::remove(path.c_str()); // rename() does not replace a file there
#endif
	return std::rename(tmp.c_str(), path.c_str()) == 0;
}

PhotoSize
effective_photo_size(const CaptureSettings &s, const SizeOffer &o)
{
	return s.photo == PhotoSize::Full && o.still.w > 0 ? PhotoSize::Full : PhotoSize::Fast;
}

bool
viewfinder_fills(const CaptureSettings &s, bool photo_mode)
{
	return !photo_mode || s.shape == PictureShape::Fill;
}

double
capture_crop_aspect(const CaptureSettings &s, bool photo_mode, float canvas_aspect)
{
	return viewfinder_fills(s, photo_mode) && canvas_aspect > 0.0f ? (double)canvas_aspect : 0.0;
}

void
next_capture_size(bool photo_mode, const CaptureSettings &s, const SizeOffer &o, uint32_t *w, uint32_t *h,
                  double crop_aspect)
{
	const ModeDesc &m = photo_mode && effective_photo_size(s, o) == PhotoSize::Full ? o.still : o.stream;
	const StoredWindow win = aspect_window(m.w, m.h, crop_aspect);
	*w = win.out_w;
	*h = win.out_h;
}

std::string
shape_label(double w, double h)
{
	if (!(w > 0) || !(h > 0)) {
		return std::string();
	}
	static const int kCommon[][2] = {{1, 1}, {5, 4}, {4, 3}, {3, 2}, {16, 10}, {5, 3}, {16, 9},
	                                 {2, 1}, {19, 9}, {20, 9}, {21, 9}};
	const bool tall = h > w;
	const double r = tall ? h / w : w / h;
	char b[32];
	for (const auto &c : kCommon) {
		const double q = (double)c[0] / c[1];
		if (std::fabs(r - q) <= 0.01 * q) {
			std::snprintf(b, sizeof(b), "%d:%d", tall ? c[1] : c[0], tall ? c[0] : c[1]);
			return b;
		}
	}
	std::snprintf(b, sizeof(b), tall ? "1:%.2f" : "%.2f:1", r);
	return b;
}

CanvasRect
whole_picture_frame(const CanvasRect &pic, uint32_t canvas_w, uint32_t canvas_h, float content_aspect, bool rail_below)
{
	if (canvas_w == 0 || canvas_h == 0 || !(content_aspect > 0.0f) || !(pic.w > 0.0f) || !(pic.h > 0.0f)) {
		return pic;
	}
	// In pixels.
	const double px = (double)pic.x * canvas_w, py = (double)pic.y * canvas_h;
	const double pw = (double)pic.w * canvas_w, ph = (double)pic.h * canvas_h;
	double fw = pw, fh = ph;
	if ((double)content_aspect * ph < pw) {
		fw = (double)content_aspect * ph; // bars left / right
	} else {
		fh = pw / (double)content_aspect; // bars above / below
	}
	// Against the rail; centred the other way.
	double x0 = rail_below ? px + (pw - fw) * 0.5 : px + pw - fw;
	double y0 = rail_below ? py + ph - fh : py + (ph - fh) * 0.5;
	double x1 = x0 + fw, y1 = y0 + fh;
	// Whole pixels, never smaller than the picture's shape needs.
	x0 = std::floor(x0 + 1e-4);
	y0 = std::floor(y0 + 1e-4);
	x1 = std::ceil(x1 - 1e-4);
	y1 = std::ceil(y1 - 1e-4);
	CanvasRect f;
	f.x = (float)(x0 / canvas_w);
	f.y = (float)(y0 / canvas_h);
	f.w = (float)((x1 - x0) / canvas_w);
	f.h = (float)((y1 - y0) / canvas_h);
	return f;
}

std::string
format_per_eye(uint32_t w, uint32_t h)
{
	if (w == 0 || h == 0) {
		return std::string();
	}
	char b[64];
	std::snprintf(b, sizeof(b), "%u \xC3\x97 %u per eye", w, h);
	return b;
}

} // namespace dxrcam
