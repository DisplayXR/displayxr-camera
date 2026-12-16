// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which cameras of this computer the app may open, and how: the pure
 *         half (no SDL, no platform headers; tests/test_camera_select.cpp).
 *         From displayxr-demo-mediaplayer's CameraSelect.
 *
 * THE RULE this file exists for (CLAUDE.md rule 2): a 3D display's own
 * eye-tracking camera is listed by the system like any other camera. Opening it
 * takes the picture away from the eye tracker, and the display stops following
 * the viewer. A denied camera is flagged when it is listed, never returned by a
 * selector (not even by its exact name), and refused again by UsbCamera::open().
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

struct CameraFormat
{
	uint32_t sdl_format = 0; //!< SDL_PixelFormat (opaque here)
	int w = 0, h = 0;
	int fps_num = 0, fps_den = 1;
	bool mjpg = false; //!< compressed and not decoded by the system: not usable here
	bool nv12 = false;
};

struct CameraDevice
{
	uint32_t id = 0; //!< SDL_CameraID
	std::string name;
	bool denied = false; //!< a tracking / infrared / depth camera: listed, NEVER opened
	std::vector<CameraFormat> formats;
};

//! Frames a second, rounded (29.97 is 30).
int
format_fps(const CameraFormat &f);

//! Case-insensitive parts of a name that say "not a camera to film with":
//! "tracking", "ir camera", "infrared", "depth", and @p extra ("a;b;c", the
//! environment variable DXRCAM_CAMERA_DENY), which can only add to the list.
bool
is_denied_camera_name(const std::string &name, const std::string &extra);

//! The frame lies about twice as wide as a picture does, or the camera is a
//! known half side-by-side one: opened without being asked for.
bool
looks_stereo(const CameraDevice &d);

/*!
 * The camera to open when the user chose none: the one named @p remembered if
 * it is there, else the first that looks stereo. -1: none. A plain webcam is
 * never opened by itself (the app would film the user with a camera that has no
 * 3D picture); the picker offers it.
 */
int
default_camera(const std::vector<CameraDevice> &devs, const std::string &remembered);

//! "" / "auto": default_camera(); digits: the n-th camera that is not denied;
//! else the first not-denied one whose name contains @p selector. -1: none.
int
select_camera(const std::vector<CameraDevice> &devs, const std::string &selector, const std::string &remembered);

//! The largest picture, then the rate nearest to @p want_fps (0: the highest up
//! to 60), then NV12 over a format that needs converting. false: none usable.
bool
choose_format(const CameraDevice &d, int want_fps, CameraFormat *out);

/*!
 * How old a picture of this camera is when SDL hands it over, ns: its exposure,
 * the camera's own processing, USB, the system's decoder. Nothing reports the
 * part inside the camera (the system's timestamp starts after it), and SDL's
 * timestamp counts from the arrival of the first picture, so it is measured
 * once per camera model: hands clapping, the picture against the sound. 0 for
 * a camera nobody has measured. DXRCAM_PICTURE_DELAY_MS (@p override_ms)
 * replaces it, 0 to 1000.
 */
int64_t
picture_delay_ns(const std::string &name, const char *override_ms);

/*!
 * When a picture was taken, as far as the system says: its own time of a frame
 * is steady, but SDL moves it to an unknown start, while the time it is handed
 * over is on our clock but comes later on a busy computer. No picture arrives
 * before it was made, so the fastest so far ties the two together. What is left
 * is the shortest way from the system's time to the app, the same for every
 * frame: part of picture_delay_ns().
 */
class FrameClock
{
public:
	//! @p system_ns: SDL's time of the frame; @p now_ns: mono_now_ns(), just after it was handed over.
	int64_t
	stamp(int64_t system_ns, int64_t now_ns);

private:
	bool started_ = false;
	int64_t least_ = 0, last_ = 0;
};

/*!
 * The newest picture waiting, with its own time; older ones are given back.
 * @p acquire(uint64_t *time) returns a picture or nullptr, as SDL_AcquireCameraFrame:
 * with none waiting it also sets the time to 0, so each ask has a time of its own.
 */
template <class Frame, class Acquire, class Release>
Frame *
newest_frame(Acquire acquire, Release release, uint64_t *out_time)
{
	uint64_t t = 0;
	Frame *f = acquire(&t);
	while (f != nullptr) {
		uint64_t newer_t = 0;
		Frame *newer = acquire(&newer_t);
		if (newer == nullptr) {
			break;
		}
		release(f);
		f = newer;
		t = newer_t;
	}
	*out_time = t;
	return f;
}

//! Why SDL could not open a camera, from its error text (best effort: the text
//! is the system's own, and its codes appear in it only sometimes).
enum class OpenFailure : uint32_t
{
	Denied, //!< the system's camera permission
	InUse,  //!< another app holds it
	Other,
};
OpenFailure
classify_open_error(const std::string &error);

} // namespace dxrcam
