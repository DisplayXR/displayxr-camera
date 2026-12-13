// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  DXR Camera for the desktop: the command line and the last words.
 */

#include "app.h"

#include "log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

const char kUsage[] =
    "DXR Camera\n"
    "  --camera=<name or number>   open this camera (see --camera-list)\n"
    "  --camera=fake[:options]     a synthetic 3D camera: 30, 60, full, swap, unplug, none, opening,\n"
    "                              permission, denied, busy, stalled, failed; its microphone:\n"
    "                              nomic, micdenied, micask, micdrop (comma separated)\n"
    "  --camera=file:<path>        a side-by-side JPEG or PNG, or raw ..._<w>x<h>.nv12\n"
    "  --camera-list               print the cameras and their formats, and leave\n"
    "  --output=<folder>           save photos here instead of Pictures/DisplayXR\n"
    "  --fullscreen\n"
    "Keys: Space or Enter = the shutter, Ctrl+Shift+3 = 2D / 3D (Ctrl+Shift+2 = 2D, Ctrl+Shift+1 = 3D), F = full screen, Esc = back\n";

//! A windowed Windows program has no console: print into the one it was
//! started from, and keep the log in a file.
void
attach_output(bool print)
{
#if defined(_WIN32)
	// A redirected stdout (a pipe, a file) is already the right one.
	const HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	const bool redirected = h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
	if (print && !redirected && AttachConsole(ATTACH_PARENT_PROCESS)) {
		FILE *f = nullptr;
		freopen_s(&f, "CONOUT$", "w", stdout);
		freopen_s(&f, "CONOUT$", "w", stderr);
	} else if (!print) {
		const HANDLE e = GetStdHandle(STD_ERROR_HANDLE);
		if (e != nullptr && e != INVALID_HANDLE_VALUE && GetFileType(e) != FILE_TYPE_UNKNOWN) {
			return;
		}
		char *dir = SDL_GetPrefPath("DisplayXR", "DXR Camera");
		if (dir != nullptr) {
			const std::string path = std::string(dir) + "log.txt"; // UTF-8 is the process code page (utf8.manifest)
			FILE *f = nullptr;
			if (freopen_s(&f, path.c_str(), "w", stderr) == 0) {
				std::setvbuf(stderr, nullptr, _IONBF, 0);
			}
			SDL_free(dir);
		}
	}
#else
	(void)print;
#endif
}

bool
value_of(const char *arg, const char *key, std::string *out)
{
	const size_t n = std::strlen(key);
	if (std::strncmp(arg, key, n) != 0) {
		return false;
	}
	*out = arg + n;
	return true;
}

} // namespace

int
main(int argc, char **argv)
{
	dxrcam::AppOptions opt;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (std::strcmp(a, "--camera-list") == 0) {
			attach_output(true);
			dxrcam::UsbCamera::print_list(stdout);
			SDL_Quit();
			return 0;
		}
		if (std::strcmp(a, "--fullscreen") == 0) {
			opt.fullscreen = true;
		} else if (!value_of(a, "--camera=", &opt.camera) && !value_of(a, "--output=", &opt.pictures_dir) &&
		           !value_of(a, "--commands=", &opt.commands)) {
			attach_output(true);
			const bool help = std::strcmp(a, "--help") == 0 || std::strcmp(a, "-h") == 0;
			std::fprintf(help ? stdout : stderr, "%s%s%s%s", help ? "" : "Unknown option: ", help ? "" : a,
			             help ? "" : "\n\n", kUsage);
			return help ? 0 : 2;
		}
	}
	attach_output(false);
	SDL_SetAppMetadata("DXR Camera", nullptr, "com.displayxr.camera");
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		LOGE("SDL: %s", SDL_GetError());
		return 1;
	}
	int rc = 0;
	{
		dxrcam::App app;
		if (app.init(opt)) {
			app.run();
		}
		if (!app.error().empty()) {
			rc = 1;
			LOGE("%s", app.error().c_str());
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "DXR Camera", app.error().c_str(), nullptr);
		}
	}
	SDL_Quit();
	return rc;
}
