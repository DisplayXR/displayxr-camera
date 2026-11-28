// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Capture sizes, see capture_settings.h.
 */

#include "capture_settings.h"

#include <cstdio>
#include <sstream>

namespace dxrcam {

std::string
format_settings(const CaptureSettings &s)
{
	std::string t;
	t += std::string("photo=") + (s.photo == PhotoSize::Full ? "full" : "fast") + "\n";
	t += std::string("video=") + (s.video == StreamSize::Smooth ? "smooth" : "full") + "\n";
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
	return std::rename(tmp.c_str(), path.c_str()) == 0;
}

PhotoSize
effective_photo_size(const CaptureSettings &s, const SizeOffer &o)
{
	return s.photo == PhotoSize::Full && o.still.w > 0 ? PhotoSize::Full : PhotoSize::Fast;
}

void
next_capture_size(bool photo_mode, const CaptureSettings &s, const SizeOffer &o, uint32_t *w, uint32_t *h)
{
	const ModeDesc &m = photo_mode && effective_photo_size(s, o) == PhotoSize::Full ? o.still : o.stream;
	*w = m.w;
	*h = m.h;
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
