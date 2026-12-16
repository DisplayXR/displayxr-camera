// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Recording with a recorder that writes nothing (clip_session.h): what it is
// given, and every way a clip ends. The synthetic camera and microphone only.
#include "../../tests/check.h"
#include "camera_select.h"
#include "clip_session.h"
#include "stub_recorder.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>

using namespace dxrcam;

namespace {

struct Rig
{
	std::shared_ptr<StubLog> log = std::make_shared<StubLog>();
	FakeCamera cam;
	std::unique_ptr<ClipSession> clip;
	ClipSetup setup;
	std::string said, saved, why;

	explicit Rig(FakeMicrophone::Mode mic = FakeMicrophone::Mode::Normal, uint32_t h = 360)
	{
		clip = std::make_unique<ClipSession>(std::make_unique<StubRecorder>(log), std::make_unique<FakeMicrophone>(mic));
		FakeOptions o;
		o.w = 640;
		o.h = h;
		o.fps = 30;
		cam.start(o);
		cam.set_frame_sink([this](const std::shared_ptr<const CpuStereoFrame> &f) {
			ConvergenceSnapshot c;
			c.valid = true;
			c.c = 0.03f;
			clip->push(f, c);
		});
		setup.folder = std::filesystem::temp_directory_path().u8string();
		setup.camera = cam.name();
		setup.software = "test";
		setup.fps = 30;
		until([this] { return cam.latest() != nullptr; });
	}
	~Rig()
	{
		cam.stop();
	}
	void
	poll()
	{
		clip->poll(cam.state() == DesktopCameraState::Streaming);
		for (ClipNotice n; clip->take_notice(&n);) {
			said += n.text + "|";
		}
		clip->take_saved(&saved);
	}
	template <typename F>
	bool
	until(F done, double seconds = 15)
	{
		const int64_t end = mono_now_ns() + (int64_t)(seconds * 1e9);
		for (; !done(); std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
			if (mono_now_ns() > end) {
				return false;
			}
			poll();
		}
		return true;
	}
	bool
	start()
	{
		return clip->start(setup, cam.latest(), &why);
	}
	uint64_t
	frames()
	{
		std::lock_guard<std::mutex> lk(log->m);
		return log->frames;
	}
	bool
	idle()
	{
		return until([this] { return clip->phase() == ClipPhase::Idle; });
	}
	bool
	has(const char *text) const
	{
		return said.find(text) != std::string::npos;
	}
};

//! How far the nearest pair of a flash and a click is from the flash coming @p early_ms
//! before the click, ms. The nearest: a busy computer leaves frames out, now and then the
//! one a flash begins with, and a wrong offset is wrong for every pair.
double
off_by(StubLog &log, double early_ms)
{
	std::lock_guard<std::mutex> lk(log.m);
	double best = 1e9;
	for (const int64_t f : log.flashes) {
		for (const int64_t c : log.clicks) {
			best = std::min(best, std::fabs((double)(c - f) / 1e6 - early_ms));
		}
	}
	return best;
}

} // namespace

int
main()
{
	// Start and stop: the clip's size, what it says of itself, its pictures and
	// its sound, and the two on one clock.
	{
		Rig r;
		CHECK(r.start() && r.clip->phase() == ClipPhase::Recording);
		CHECK(!r.start()); // one at a time
		CHECK(r.until([&] { return r.clip->elapsed_s() > 1.1 && off_by(*r.log, 0) < 1.0; }));
		CHECK(r.clip->elapsed_s() > 1.0);
		r.log->finish_ns = 200000000LL;
		r.clip->stop();
		CHECK(r.clip->phase() == ClipPhase::Saving);
		CHECK(!r.start());
		CHECK(r.idle() && r.log->stops == 1 && r.log->late_pushes == 0);
		// Or "Video saved. This computer could not keep up ...", on a busy one.
		CHECK(r.has("Video saved") && r.saved == r.log->config.path);
		const ClipConfig &c = r.log->config;
		CHECK(c.eye_w == 320 && c.eye_h == 180 && c.audio && c.fps == 30);
		CHECK(c.path.size() > 8 && c.path.compare(c.path.size() - 8, 8, "_sbs.mp4") == 0);
		CHECK(c.stereo.cameraName == r.cam.name() && c.stereo.facing == "external" && c.stereo.pixelSource == "stream");
		CHECK(c.stereo.calibrationSource == "none" && !c.stereo.baselineMm);
		CHECK(c.stereo.eyeWidth == 320 && c.stereo.eyeHeight == 180);
		CHECK(r.log->metas[0].convergenceValid && r.log->metas[0].convergence == 0.03f);
		bool rising = true;
		for (size_t i = 1; i < r.log->times.size(); i++) {
			rising &= r.log->times[i] > r.log->times[i - 1];
		}
		CHECK(rising);
		std::printf("flash and click %.3f ms apart\n", off_by(*r.log, 0));
		{ // A camera whose pictures arrive late: they get the time they were seen.
			Rig e;
			e.setup.camera = "SpatialLabs Eyes";
			CHECK(e.start() && e.until([&] { return off_by(*e.log, (double)picture_delay_ns("SpatialLabs Eyes", nullptr) / 1e6) < 1.0; }));
			e.clip->stop();
			CHECK(e.idle());
		}
		// And again, with the same recorder and another name or second.
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		r.clip->stop();
		CHECK(r.idle() && r.log->starts == 2);
	}
	// Unplugged: ended, saved, and said.
	{
		Rig r;
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		r.cam.set_state(DesktopCameraState::Lost);
		r.cam.stop();
		r.cam.set_state(DesktopCameraState::Lost);
		CHECK(r.idle() && r.log->stops == 1 && !r.saved.empty());
		CHECK(r.has("The camera stopped. The video up to then is saved"));
	}
	// The eyes lie differently from now on: not in the same clip.
	{
		Rig r;
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		r.cam.set_layout(EyeLayout::Full, false);
		CHECK(r.idle() && !r.saved.empty() && r.has("picture changed"));
	}
	// The app is closed while it records: the clip is complete before it is gone.
	{
		Rig r;
		r.log->finish_ns = 100000000LL;
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		r.cam.stop();
		r.clip.reset();
		CHECK(r.log->stops == 1 && r.log->frames > 3 && r.log->late_pushes == 0);
	}
	// The disk is full: with a clip of what fitted, and without.
	for (const bool keeps : {true, false}) {
		Rig r;
		r.log->disk_full_after = 5;
		r.log->keeps_clip = keeps;
		CHECK(r.start() && r.idle());
		CHECK(r.log->stops == 1 && r.log->frames == 5 && r.has("the disk is full"));
		CHECK(r.saved.empty() != keeps);
		CHECK(keeps || r.has("What was recorded is in DXR_"));
	}
	// The recorder does not start: nothing is left open.
	{
		Rig r;
		r.log->refuse = true;
		CHECK(!r.start() && r.why == "no encoder" && r.clip->phase() == ClipPhase::Idle);
		r.log->refuse = false;
		CHECK(r.start());
	}
	// No microphone, none allowed, none wanted: the clip is made, and says it.
	{
		Rig r(FakeMicrophone::Mode::None);
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		CHECK(!r.log->config.audio && r.has("Recording without sound: no microphone was found"));
		r.clip->stop();
		CHECK(r.idle() && r.has("Video saved, without sound") && r.log->sound_frames == 0);
	}
	{
		Rig r(FakeMicrophone::Mode::Denied);
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		CHECK(!r.log->config.audio && r.has("without sound: microphone access is off"));
	}
	{
		Rig r;
		r.setup.mic.kind = MicChoice::Kind::Off;
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		r.clip->stop();
		CHECK(r.idle() && !r.log->config.audio && r.log->sound_frames == 0 && r.said == "Video saved|");
	}
	// The system asks first: the clip starts with the answer, or not at all when
	// the user presses the button again.
	{
		Rig r(FakeMicrophone::Mode::Ask);
		CHECK(r.start() && r.clip->phase() == ClipPhase::WaitingMic && r.log->starts == 0);
		r.clip->stop();
		CHECK(r.clip->phase() == ClipPhase::Idle);
		CHECK(r.start() && r.until([&] { return r.frames() > 3; }));
		CHECK(r.log->config.audio);
	}
	// The microphone goes, the video stays.
	{
		Rig r(FakeMicrophone::Mode::Drop);
		CHECK(r.start() && r.until([&] { return r.has("The microphone was unplugged"); }));
		const uint64_t n = r.frames();
		CHECK(r.until([&] { return r.frames() > n + 3; }) && r.clip->phase() == ClipPhase::Recording);
	}
	// Fewer pictures than the camera's rate is said, also when none was left out.
	{
		CHECK(clip_too_slow(887, 30, 60) && clip_too_slow(1526, 30, 60) && !clip_too_slow(1618, 30, 60)); // 85 % is 1530
		CHECK(!clip_too_slow(1535, 30, 60) && !clip_too_slow(61, 1, 60) && !clip_too_slow(10, 0.5, 60));
		CHECK(!clip_too_slow(0, 0, 60) && !clip_too_slow(1, 2, 60));
		for (const float before : {60.0f, 30.0f}) {
			Rig r;
			r.setup.fps = 60; // and it delivers 30
			r.setup.measured_fps = before;
			CHECK(r.start() && r.until([&] { return r.clip->elapsed_s() > 1.1; }));
			r.clip->stop();
			CHECK(r.idle() && r.has("This computer could not keep up") && r.has("some pictures are missing"));
			CHECK(r.has("too little light") == (before == 30) && r.log->config.fps == 60);
		}
	}
	// After a crash: one line, and the files that cannot be repaired are named as such.
	{
		Rig r;
		r.log->interrupted = {"a_sbs.recording.mp4"};
		r.clip->repair_interrupted("somewhere");
		CHECK(r.until([&] { return r.has("The last video was cut off. What was recorded is saved"); }));
		Rig q;
		q.log->interrupted = {"a", "b"};
		q.log->repair_fails = true;
		q.clip->repair_interrupted("somewhere");
		CHECK(q.until([&] { return q.has("could not be repaired. Their files are still there"); }));
	}
	return CHECK_DONE();
}
