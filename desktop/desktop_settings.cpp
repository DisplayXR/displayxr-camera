// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The desktop app's settings file, see desktop_settings.h.
 */

#include "desktop_settings.h"

#include <cstdio>
#include <sstream>

namespace dxrcam {

namespace {
std::string
one_line(std::string s)
{
	for (char &c : s) {
		if (c == '\n' || c == '\r') {
			c = ' ';
		}
	}
	return s;
}
} // namespace

std::string
format_desktop_settings(const DesktopSettings &s)
{
	std::string t;
	if (!s.last_camera.empty()) {
		t += "last " + one_line(s.last_camera) + "\n";
	}
	for (const auto &c : s.cameras) {
		static const char *kLayout[] = {"auto", "half", "full"};
		t += std::string("camera ") + kLayout[(int)c.second.layout] + (c.second.swap_eyes ? " swap " : " normal ") +
		     one_line(c.first) + "\n";
	}
	if (s.mic.kind == MicChoice::Kind::Off) {
		t += "microphone off\n";
	} else if (s.mic.kind == MicChoice::Kind::Named) {
		t += "microphone name " + one_line(s.mic.name) + "\n";
	}
	return t;
}

DesktopSettings
parse_desktop_settings(const std::string &text)
{
	DesktopSettings s;
	std::istringstream in(text);
	for (std::string line; std::getline(in, line);) {
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line.compare(0, 5, "last ") == 0) {
			s.last_camera = line.substr(5);
			continue;
		}
		if (line == "microphone off") {
			s.mic.kind = MicChoice::Kind::Off;
			continue;
		}
		if (line.compare(0, 16, "microphone name ") == 0 && line.size() > 16) {
			s.mic.kind = MicChoice::Kind::Named;
			s.mic.name = line.substr(16);
			continue;
		}
		std::istringstream l(line);
		std::string key, layout, swap, name;
		l >> key >> layout >> swap;
		std::getline(l, name);
		if (key != "camera" || name.size() < 2 || (swap != "swap" && swap != "normal")) {
			continue;
		}
		CameraPrefs p;
		if (layout == "half") {
			p.layout = EyeLayout::Half;
		} else if (layout == "full") {
			p.layout = EyeLayout::Full;
		} else if (layout != "auto") {
			continue;
		}
		p.swap_eyes = swap == "swap";
		s.cameras[name.substr(1)] = p;
	}
	return s;
}

DesktopSettings
load_desktop_settings(const std::string &path)
{
	std::string text;
	if (FILE *f = std::fopen(path.c_str(), "rb")) {
		char b[4096];
		for (size_t n; (n = std::fread(b, 1, sizeof(b), f)) > 0 && text.size() < 1000000;) {
			text.append(b, n);
		}
		std::fclose(f);
	}
	return parse_desktop_settings(text);
}

bool
save_desktop_settings(const std::string &path, const DesktopSettings &s)
{
	FILE *f = std::fopen(path.c_str(), "wb");
	if (f == nullptr) {
		return false;
	}
	const std::string t = format_desktop_settings(s);
	const bool ok = std::fwrite(t.data(), 1, t.size(), f) == t.size();
	return std::fclose(f) == 0 && ok;
}

} // namespace dxrcam
