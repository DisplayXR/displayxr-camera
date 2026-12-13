// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the desktop app remembers between runs: the last camera the user
 *         chose, for each camera how its eyes lie in the frame, and the
 *         microphone. One small text file beside the capture settings; tests/test_desktop_settings.cpp.
 */

#pragma once

#include "microphone.h"
#include "sbs_frame.h"

#include <map>
#include <string>

namespace dxrcam {

struct CameraPrefs
{
	EyeLayout layout = EyeLayout::Auto;
	bool swap_eyes = false;
};

struct DesktopSettings
{
	std::string last_camera;
	std::map<std::string, CameraPrefs> cameras; //!< by name
	MicChoice mic;
};

//! "camera <layout> <swap> <name>", "last <name>" and "microphone off" or
//! "microphone name <name>" (none: automatic), one a line; a line it does not
//! understand is skipped.
std::string
format_desktop_settings(const DesktopSettings &s);
DesktopSettings
parse_desktop_settings(const std::string &text);

DesktopSettings
load_desktop_settings(const std::string &path);
bool
save_desktop_settings(const std::string &path, const DesktopSettings &s);

} // namespace dxrcam
