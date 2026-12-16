// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  USB cameras, see camera_usb.h.
 */

#include "camera_usb.h"

#include "log.h"
#include "mono_clock.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace dxrcam {

namespace {

std::atomic<int> g_open{0}; //!< a rescan must never take the device from a running worker

constexpr double kStallS = 2.0;       //!< no picture for this long: say so
constexpr double kFirstFrameS = 5.0;  //!< ... after opening

//! The rate to ask for, if not the camera's highest: DXRCAM_CAMERA_FPS.
int
want_fps_env()
{
	const char *e = std::getenv("DXRCAM_CAMERA_FPS");
	return e != nullptr ? std::atoi(e) : 0;
}

std::string
deny_env()
{
	const char *e = std::getenv("DXRCAM_CAMERA_DENY");
	return e != nullptr ? e : "";
}

//! What SDL gives us as NV12: its own, or an 8-bit format it converts itself.
bool
usable(SDL_PixelFormat f)
{
	return f != SDL_PIXELFORMAT_UNKNOWN && f != SDL_PIXELFORMAT_P010 && !SDL_ISPIXELFORMAT_10BIT(f);
}

double
now_s()
{
	return (double)mono_now_ns() / 1e9;
}

} // namespace

UsbCamera::~UsbCamera()
{
	close();
}

std::vector<CameraDevice>
UsbCamera::list(bool rescan)
{
	std::vector<CameraDevice> out;
	if (rescan && SDL_WasInit(SDL_INIT_CAMERA) != 0 && g_open.load() == 0) {
		SDL_QuitSubSystem(SDL_INIT_CAMERA);
	}
	if (SDL_WasInit(SDL_INIT_CAMERA) == 0 && !SDL_InitSubSystem(SDL_INIT_CAMERA)) {
		static bool logged = false;
		if (!logged) {
			logged = true;
			LOGW("camera: SDL has no camera support here: %s", SDL_GetError());
		}
		return out;
	}
	int n = 0;
	SDL_CameraID *ids = SDL_GetCameras(&n);
	for (int i = 0; ids != nullptr && i < n; i++) {
		CameraDevice d;
		d.id = ids[i];
		const char *name = SDL_GetCameraName(ids[i]);
		d.name = name != nullptr ? name : "Camera";
		d.denied = is_denied_camera_name(d.name, deny_env());
		int fc = 0;
		SDL_CameraSpec **specs = SDL_GetCameraSupportedFormats(ids[i], &fc);
		for (int f = 0; specs != nullptr && f < fc; f++) {
			if (!usable(specs[f]->format)) {
				continue;
			}
			CameraFormat cf;
			cf.sdl_format = (uint32_t)specs[f]->format;
			cf.w = specs[f]->width;
			cf.h = specs[f]->height;
			cf.fps_num = specs[f]->framerate_numerator;
			cf.fps_den = specs[f]->framerate_denominator > 0 ? specs[f]->framerate_denominator : 1;
			cf.mjpg = specs[f]->format == SDL_PIXELFORMAT_MJPG;
			cf.nv12 = specs[f]->format == SDL_PIXELFORMAT_NV12;
			d.formats.push_back(cf);
		}
		SDL_free(specs);
		out.push_back(std::move(d));
	}
	SDL_free(ids);
	return out;
}

void
UsbCamera::print_list(FILE *out)
{
	const std::vector<CameraDevice> devs = list(false);
	const char *drv = SDL_GetCurrentCameraDriver();
	std::fprintf(out, "cameras (SDL driver: %s)\n", drv != nullptr ? drv : "none");
	if (devs.empty()) {
		std::fprintf(out, "  (none)\n");
	}
	const int def = default_camera(devs, "");
	int index = 0;
	for (size_t i = 0; i < devs.size(); i++) {
		const CameraDevice &d = devs[i];
		if (d.denied) {
			std::fprintf(out, "  [-] %s   [blocked] a tracking, infrared or depth camera: never opened\n", d.name.c_str());
			continue;
		}
		std::fprintf(out, "  [%d] %s%s\n", index++, d.name.c_str(), (int)i == def ? "   (opened by default)" : "");
		std::vector<std::string> seen;
		for (const CameraFormat &f : d.formats) {
			const char *fn = SDL_GetPixelFormatName((SDL_PixelFormat)f.sdl_format);
			if (fn != nullptr && std::strncmp(fn, "SDL_PIXELFORMAT_", 16) == 0) {
				fn += 16;
			}
			char b[96];
			std::snprintf(b, sizeof(b), "%-6s %dx%d @ %d%s", fn != nullptr ? fn : "?", f.w, f.h, format_fps(f),
			              f.mjpg ? "   (compressed: not used)" : "");
			if (std::find(seen.begin(), seen.end(), b) == seen.end()) {
				seen.push_back(b);
				std::fprintf(out, "        %s\n", b);
			}
		}
		CameraFormat pick;
		if (choose_format(d, want_fps_env(), &pick)) {
			const bool half = resolve_layout(EyeLayout::Auto, (uint32_t)pick.w, (uint32_t)pick.h) == EyeLayout::Half;
			std::fprintf(out, "        would open %dx%d @ %d, %s side by side\n", pick.w, pick.h, format_fps(pick),
			             half ? "half" : "full");
		} else {
			std::fprintf(out, "        no usable format\n");
		}
	}
	std::fflush(out);
}

bool
UsbCamera::open(const CameraDevice &d)
{
	close();
	removed_ = false;
	id_ = d.id;
	// The third look at the deny list (list() and select_camera() are the others),
	// from the name itself: nothing a caller puts in the struct gets past it.
	if (d.denied || is_denied_camera_name(d.name, deny_env())) {
		LOGW("camera: '%s' is a tracking, infrared or depth camera: not opened", d.name.c_str());
		begin_stream(d.name, 0, 0, 0);
		set_state(DesktopCameraState::Failed, "a tracking camera is never opened");
		return false;
	}
	CameraFormat f;
	if (!choose_format(d, want_fps_env(), &f)) {
		begin_stream(d.name, 0, 0, 0);
		set_state(DesktopCameraState::Failed, "it offers no format this app can use");
		return false;
	}
	begin_stream(d.name, (uint32_t)f.w, (uint32_t)f.h, (float)format_fps(f));
	LOGW("camera: opening '%s' as NV12 %dx%d @ %d", d.name.c_str(), f.w, f.h, format_fps(f));
	quit_ = false;
	g_open++;
	thread_ = std::thread(&UsbCamera::run, this, d.id, f);
	return true;
}

void
UsbCamera::close()
{
	quit_ = true;
	if (thread_.joinable()) {
		thread_.join();
		g_open--;
	}
}

void
UsbCamera::run(uint32_t id, CameraFormat f)
{
	SDL_CameraSpec spec = {};
	spec.format = SDL_PIXELFORMAT_NV12;
	spec.colorspace = SDL_COLORSPACE_UNKNOWN;
	spec.width = f.w;
	spec.height = f.h;
	spec.framerate_numerator = f.fps_num;
	spec.framerate_denominator = f.fps_den;
	SDL_Camera *cam = SDL_OpenCamera((SDL_CameraID)id, &spec);
	if (cam == nullptr) {
		const std::string err = SDL_GetError();
		const OpenFailure why = classify_open_error(err);
		set_state(why == OpenFailure::Denied  ? DesktopCameraState::Denied
		          : why == OpenFailure::InUse ? DesktopCameraState::InUse
		                                      : DesktopCameraState::Failed,
		          err);
		return;
	}
	// macOS asks the user; a Windows desktop app is answered at once. The answer
	// may take as long as the user likes.
	int perm;
	const double t_perm = now_s();
	while ((perm = (int)SDL_GetCameraPermissionState(cam)) == 0 && !quit_) {
		if (now_s() - t_perm > 0.3 && state() == DesktopCameraState::Opening) {
			set_state(DesktopCameraState::WaitingPermission);
		}
		SDL_Delay(10);
	}
	if (perm < 0) {
		set_state(DesktopCameraState::Denied);
		SDL_CloseCamera(cam);
		return;
	}
	if (state() == DesktopCameraState::WaitingPermission) {
		set_state(DesktopCameraState::Opening);
	}
	double last = now_s();
	bool first = true, bad_format = false;
	FrameClock clock;
	int64_t late_ns = 0, late_max_ns = 0, frames = 0;
	while (!quit_) {
		if (removed_) {
#if defined(_WIN32)
			set_state(state_after_removal(!first, true));
#else
			set_state(state_after_removal(!first, false));
#endif
			break; // the same camera plugged in again is another device to SDL
		}
		// The newest picture: an older one in the queue would only add delay.
		uint64_t ts = 0;
		SDL_Surface *s = newest_frame<SDL_Surface>(
		    [cam](uint64_t *t) {
			    Uint64 sdl_t = 0;
			    SDL_Surface *f = SDL_AcquireCameraFrame(cam, &sdl_t);
			    *t = (uint64_t)sdl_t;
			    return f;
		    },
		    [cam](SDL_Surface *f) { SDL_ReleaseCameraFrame(cam, f); }, &ts);
		const int64_t now_ns = mono_now_ns();
		const double now = (double)now_ns / 1e9;
		if (s == nullptr) {
			if (now - last > (first ? kFirstFrameS : kStallS) && state() != DesktopCameraState::Stalled) {
				set_state(DesktopCameraState::Stalled);
			}
			SDL_DelayNS(1000000); // SDL's queue cannot be waited on
			continue;
		}
		last = now;
		if (s->format != SDL_PIXELFORMAT_NV12) {
			if (!bad_format) {
				bad_format = true;
				set_state(DesktopCameraState::Failed, std::string("it delivers ") + SDL_GetPixelFormatName(s->format));
			}
			SDL_ReleaseCameraFrame(cam, s);
			continue;
		}
		Nv12View v;
		v.w = (uint32_t)s->w;
		v.h = (uint32_t)s->h;
		v.y = (const uint8_t *)s->pixels;
		v.y_pitch = v.uv_pitch = (size_t)s->pitch;
		v.uv = v.y + (size_t)s->pitch * (size_t)s->h;
		// The picture's own colour space is the one to trust (the format's is often unknown).
		const SDL_Colorspace cs = SDL_GetSurfaceColorspace(s);
		v.full_range = cs != SDL_COLORSPACE_UNKNOWN && SDL_COLORSPACERANGE(cs) == SDL_COLOR_RANGE_FULL;
		v.bt709 = cs != SDL_COLORSPACE_UNKNOWN && SDL_COLORSPACEMATRIX(cs) == SDL_MATRIX_COEFFICIENTS_BT709;
		if (first) {
			first = false;
			LOGW("camera: first picture %dx%d, %s range, BT.%s", s->w, s->h, v.full_range ? "full" : "limited",
			     v.bt709 ? "709" : "601");
		}
		const int64_t t = clock.stamp((int64_t)ts, now_ns);
		late_ns += now_ns - t;
		late_max_ns = std::max(late_max_ns, now_ns - t);
		frames++;
		publish(v, t);
		SDL_ReleaseCameraFrame(cam, s);
	}
	if (frames > 0) {
		LOGW("camera: %lld pictures; they came %.1f ms later than the fastest, at most %.1f ms", (long long)frames,
		     (double)late_ns / 1e6 / (double)frames, (double)late_max_ns / 1e6);
	}
	SDL_CloseCamera(cam);
}

} // namespace dxrcam
