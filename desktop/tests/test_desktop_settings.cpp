// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// What the app remembers of each camera (desktop_settings.h).
#include "../../tests/check.h"
#include "desktop_settings.h"

#include <filesystem>

using namespace dxrcam;

int
main()
{
	DesktopSettings s;
	s.last_camera = "Caméra 3D";
	s.cameras["SpatialLabs Eyes"] = {EyeLayout::Half, true};
	s.cameras["Caméra 3D"] = {EyeLayout::Full, false};
	s.cameras["two\nlines"] = {EyeLayout::Auto, true};
	const DesktopSettings r = parse_desktop_settings(format_desktop_settings(s));
	CHECK(r.last_camera == s.last_camera && r.cameras.size() == 3);
	CHECK(r.cameras.at("SpatialLabs Eyes").layout == EyeLayout::Half && r.cameras.at("SpatialLabs Eyes").swap_eyes);
	CHECK(r.cameras.at("Caméra 3D").layout == EyeLayout::Full && !r.cameras.at("Caméra 3D").swap_eyes);
	const DesktopSettings bad = parse_desktop_settings("camera\ncamera odd swap X\nnonsense\r\ncamera half swap A b\r\n");
	CHECK(bad.cameras.size() == 1 && bad.cameras.count("A b") == 1);

	CHECK(r.mic.kind == MicChoice::Kind::Auto);
	s.mic.kind = MicChoice::Kind::Off;
	CHECK(parse_desktop_settings(format_desktop_settings(s)).mic.kind == MicChoice::Kind::Off);
	s.mic = {MicChoice::Kind::Named, "Microphone (Foo 3D)"};
	const MicChoice m = parse_desktop_settings(format_desktop_settings(s)).mic;
	CHECK(m.kind == MicChoice::Kind::Named && m.name == s.mic.name);

	const std::string p = (std::filesystem::temp_directory_path() / "dxrcam_test_settings.txt").u8string();
	CHECK(save_desktop_settings(p, s) && save_desktop_settings(p, s));
	CHECK(load_desktop_settings(p).cameras.size() == 3);
	std::filesystem::remove(std::filesystem::u8path(p));
	CHECK(load_desktop_settings(p).cameras.empty());
	return CHECK_DONE();
}
