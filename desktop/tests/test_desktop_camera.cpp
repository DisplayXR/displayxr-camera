// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The camera states' cards and the synthetic camera as a CameraFeed
// (desktop_camera.h, camera_fake.h).
#include "../../tests/check.h"
#include "camera_fake.h"
#include "convergence.h"

#include <chrono>
#include <cmath>
#include <thread>

using namespace dxrcam;

namespace {

bool
wait_frame(const FakeCamera &c, uint64_t after)
{
	for (int i = 0; i < 500; i++) {
		const auto f = c.latest();
		if (f && f->time.frame_index > after) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return false;
}

} // namespace

int
main()
{
	// Every state that is not a picture says something, or shows progress.
	for (uint32_t i = 0; i <= (uint32_t)DesktopCameraState::Failed; i++) {
		const DesktopCameraState s = (DesktopCameraState)i;
		const DesktopCard c = desktop_card(s, "Some camera");
		if (s == DesktopCameraState::Streaming) {
			CHECK(c.message.empty() && c.phase == CameraPhase::Streaming);
		} else {
			CHECK(c.busy || !c.message.empty());
			CHECK(c.button.empty() == (c.action == DesktopCardAction::None));
		}
	}

	FakeOptions o;
	std::string why;
	CHECK(!parse_fake_selector("SpatialLabs Eyes", &o, &why) && why.empty());
	CHECK(!parse_fake_selector("fake:nonsense", &o, &why) && !why.empty());
	CHECK(parse_fake_selector("fake", &o, &why) && o.w == 3840 && o.h == 2160 && o.fps == 60);
	CHECK(parse_fake_selector("fake:30,full,swap", &o, &why) && o.h == 1080 && o.fps == 30 && o.swapped);
	CHECK(parse_fake_selector("fake:denied", &o, &why) && o.hold && o.state == DesktopCameraState::Denied);

	// The scene's far wall is where it says it is: the shared estimator finds it.
	{
		std::vector<uint8_t> nv12;
		const uint32_t w = 1280, h = 720;
		draw_fake_scene(w, h, true, &nv12);
		std::vector<float> gl(U_STEREO_AUTO_CELLS), gr(U_STEREO_AUTO_CELLS);
		CHECK(upright_grids(nv12.data(), nv12.data() + w / 2, w, w / 2, h, 0, gl.data(), gr.data()));
		Convergence c;
		c.reset(1);
		uint64_t t = 1000000000ull;
		for (int i = 0; i < 30; i++, t += 100000000ull) {
			c.probe(gl.data(), gr.data(), t);
		}
		const ConvStatus s = c.status();
		std::printf("scene: near %.4f far %.4f\n", s.near_d, s.far_d);
		CHECK(s.measured);
		CHECK(std::fabs(s.near_d - kFakeMid) < 0.012f);
		CHECK(std::fabs(s.far_d - kFakeFar) < 0.012f);
	}

	// Only what moves is drawn again: the same picture as when all of it is, over a
	// run of the ball, the counter and the flash.
	for (const uint32_t w : {1280u, 644u}) {
		const uint32_t h = w == 1280 ? 720 : 362;
		std::vector<uint8_t> scene, kept;
		draw_fake_scene(w, h, true, &scene);
		kept = scene;
		bool same = true, moved = false;
		for (int i = 0; i < 90; i++) {
			const double t = i * 0.07;
			std::vector<uint8_t> whole = scene;
			draw_fake_motion(w, h, true, (uint64_t)i * 7, t, i % 30 == 0, whole.data());
			if (i > 0) {
				clear_fake_motion(w, h, (i - 1) * 0.07, scene.data(), kept.data());
			}
			moved |= whole != kept;
			draw_fake_motion(w, h, true, (uint64_t)i * 7, t, i % 30 == 0, kept.data());
			same &= whole == kept;
		}
		CHECK(same && moved);
	}

	// A feed: a stream with increasing frames; a layout change starts another.
	{
		FakeOptions f;
		f.w = 640;
		f.h = 360;
		f.fps = 60;
		FakeCamera cam;
		CHECK(cam.start(f));
		CHECK(wait_frame(cam, 2));
		const auto a = cam.latest();
		CHECK(a && a->id.valid && a->external && !a->rectified && a->pixel_aspect == 2.0f && a->width == 640);
		CHECK(cam.stats().streaming && cam.stats().mode.w == 640 && cam.stats().mode.h == 360);
		cam.set_layout(EyeLayout::Full, false);
		const uint64_t n = a ? a->time.frame_index : 0;
		CHECK(wait_frame(cam, n + 3));
		const auto b = cam.latest();
		CHECK(b && b->id.generation > a->id.generation && b->pixel_aspect == 1.0f);
		CHECK(cam.stats().mode.w == 320);
		cam.stop();
		cam.set_state(DesktopCameraState::Lost);
		CHECK(!cam.latest());
	}
	// What is said about the stream, and about a camera that went away.
	{
		CHECK(stream_text(3840, 2160, 60) == "3840 \xC3\x97 2160 \xC2\xB7 60 fps");
		CHECK(stream_text(3840, 2160, 0) == "3840 \xC3\x97 2160");
		CHECK(stream_text(0, 0, 60).empty());
		CHECK(shown_rate(60, 0) == 60 && shown_rate(60, 57.5f) == 60); // not measured yet; jitter
		CHECK(shown_rate(60, 30) == 30 && shown_rate(0, 25) == 25);
		CHECK(state_after_removal(false, true) == DesktopCameraState::InUse);
		CHECK(state_after_removal(true, true) == DesktopCameraState::Lost);
		CHECK(state_after_removal(false, false) == DesktopCameraState::Lost);
	}
	return CHECK_DONE();
}
