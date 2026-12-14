// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A camera that is not there: for development, screenshots and CI.
 *
 *     --camera=fake                 half side by side 3840x2160 at 60 fps
 *     --camera=fake:30,full         options, in any order: a frame rate; full
 *                                   (3840x1080, two whole eyes); swap (the eyes
 *                                   arrive exchanged); unplug (goes away for 4 s
 *                                   of every 12); none, opening, permission, denied, busy,
 *                                   stalled, failed (stays in that state)
 *                                   and for the microphone that goes with it:
 *                                   nomic, micdenied, micask, micdrop
 *     --camera=file:<path>          a JPEG / PNG side-by-side picture, or raw
 *                                   NV12 named ..._<w>x<h>.nv12, at 30 fps
 *
 * The synthetic scene has known disparities (fraction of the eye width, the
 * sign of docs/FORMAT.md: > 0 is nearer): kFakeFar for the textured wall,
 * kFakeMid for the disc in the middle and the frame counter, kFakeNear for the
 * ball that moves. The left eye carries a red square in its top left corner,
 * the right eye a blue one. The square in the top right corner flashes white for
 * kFakeFlashNs from every multiple of kFakeFlashPeriodNs on the mono_now_ns
 * clock, when the synthetic microphone clicks (microphone.h); frames are taken,
 * and stamped, on a grid of that clock with a frame on each such multiple.
 */

#pragma once

#include "desktop_camera.h"
#include "microphone.h"

#include <atomic>
#include <thread>

namespace dxrcam {

constexpr int64_t kFakeFlashPeriodNs = 2000000000LL, kFakeFlashNs = 50000000LL;
//! The flash square, in units of the picture's height (its width is 16/9).
constexpr float kFakeFlashX = 1.60f, kFakeFlashY = 0.04f, kFakeFlashSize = 0.12f;
constexpr float kFakeFar = 0.005f, kFakeMid = 0.030f, kFakeNear = 0.060f;

struct FakeOptions
{
	uint32_t w = 3840, h = 2160;
	float fps = 60;
	bool swapped = false;
	bool unplug = false;
	bool hold = false; //!< stay in @ref state instead of streaming
	DesktopCameraState state = DesktopCameraState::Streaming;
	FakeMicrophone::Mode mic = FakeMicrophone::Mode::Normal;
	std::string file; //!< a picture instead of the scene
};

//! The text after "--camera=" ("fake...", "file:..."). false: not a fake
//! camera's selector, or an option it does not know (@p why then says which).
bool
parse_fake_selector(const std::string &selector, FakeOptions *out, std::string *why);

//! The scene without the moving parts, then frame @p index of it. Tight NV12
//! (@p nv12: w * h * 3 / 2 bytes), BT.601 full range.
void
draw_fake_scene(uint32_t w, uint32_t h, bool half, std::vector<uint8_t> *nv12);
void
draw_fake_motion(uint32_t w, uint32_t h, bool half, uint64_t index, double t_s, bool flash, uint8_t *nv12);
//! Takes what draw_fake_motion() drew at @p t_s out of @p nv12 again, as far as the
//! next call does not draw over it: the ball. @p scene: draw_fake_scene()'s picture.
void
clear_fake_motion(uint32_t w, uint32_t h, double t_s, const uint8_t *scene, uint8_t *nv12);

class FakeCamera : public DesktopCamera
{
public:
	~FakeCamera() override;
	//! false: the file cannot be read (state Failed).
	bool
	start(const FakeOptions &options);
	void
	stop();

private:
	void
	run();

	FakeOptions opt_;
	std::vector<uint8_t> base_;
	std::thread thread_;
	std::atomic<bool> quit_{false};
};

} // namespace dxrcam
