// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Recording a video, see clip_session.h.
 */

#include "clip_session.h"

#include "camera_select.h"
#include "clip_frame.h"
#include "file_util.h"
#include "log.h"
#include "mono_clock.h"

#include <cstdlib>
#include <vector>

namespace dxrcam {

namespace {

//! Frames that may wait for the worker. The recorder has a queue of its own for
//! the encoder; this one only has to outlast a late wake-up.
constexpr size_t kQueue = 4;

//! Frames a second under which a clip is said to have holes, of the camera's own rate.
constexpr double kTooSlow = 0.85;

std::string
file_part(const std::string &path)
{
	const size_t at = path.find_last_of("/\\");
	return at == std::string::npos ? path : path.substr(at + 1);
}

} // namespace

bool
clip_too_slow(uint64_t frames, double duration_s, double camera_fps)
{
	// From the first frame to the last: one fewer than there are. In less than a second one late frame says nothing.
	return frames > 1 && duration_s >= 1 && (double)(frames - 1) / duration_s < kTooSlow * camera_fps;
}

ClipSession::ClipSession(std::unique_ptr<ClipRecorder> recorder, std::unique_ptr<Microphone> microphone)
    : rec_(std::move(recorder)), mic_(std::move(microphone))
{
}

ClipSession::~ClipSession()
{
	finish();
}

void
ClipSession::say(const std::string &text, double seconds)
{
	LOGW("video: %s", text.c_str());
	std::lock_guard<std::mutex> lk(notice_mutex_);
	notices_.push_back({text, seconds});
}

bool
ClipSession::take_notice(ClipNotice *out)
{
	std::lock_guard<std::mutex> lk(notice_mutex_);
	if (notices_.empty()) {
		return false;
	}
	*out = notices_.front();
	notices_.pop_front();
	return true;
}

bool
ClipSession::take_saved(std::string *path)
{
	if (saved_.empty()) {
		return false;
	}
	*path = saved_;
	saved_.clear();
	return true;
}

double
ClipSession::elapsed_s() const
{
	return phase_ == ClipPhase::Recording || phase_ == ClipPhase::Saving ? rec_->stats().duration_s : 0.0;
}

// ---------------------------------------------------------------------------
// Start and end
// ---------------------------------------------------------------------------

bool
ClipSession::start(const ClipSetup &setup, const std::shared_ptr<const CpuStereoFrame> &now, std::string *why)
{
	if (phase_ != ClipPhase::Idle) {
		*why = "the last video is still being saved";
		return false;
	}
	uint32_t w, h;
	if (!now || !clip_eye_size(*now, &w, &h)) {
		*why = "this picture cannot be recorded";
		return false;
	}
	setup_ = setup;
	picture_delay_ns_ = picture_delay_ns(setup.camera, std::getenv("DXRCAM_PICTURE_DELAY_MS"));
	first_ = now;
	want_sound_ = setup.mic.kind != MicChoice::Kind::Off;
	if (want_sound_ && mic_->permission() == MicPermission::NotAsked) {
		mic_->ask();
		phase_ = ClipPhase::WaitingMic;
		return true;
	}
	return begin(why);
}

bool
ClipSession::begin(std::string *why)
{
	const std::shared_ptr<const CpuStereoFrame> f = std::move(first_);
	ClipConfig c;
	clip_eye_size(*f, &c.eye_w, &c.eye_h);
	c.fps = setup_.fps > 0 ? setup_.fps : 30;
	const WallTime t = wall_time_now();
	for (uint32_t n = 0; n < 1000; n++) {
		c.path = setup_.folder + "/" + capture_file_name(t, true, n);
		if (!file_exists(c.path)) {
			break;
		}
	}
	// What a photo of this camera says, where it applies to a clip.
	CaptureFacts facts;
	facts.software = setup_.software;
	facts.time = t;
	facts.external = f->external;
	facts.rectified = !f->external || f->rectified;
	facts.camera_name = setup_.camera;
	facts.eye_w = c.eye_w;
	facts.eye_h = c.eye_h;
	facts.pixel_source = "stream";
	c.stereo = stereo_meta_of(facts);

	// The microphone first: the recorder has to know whether there is sound.
	// Blocks that come before the recorder runs are not taken.
	sound_ = mic_lost_ = false;
	std::string silent;
	if (want_sound_ && mic_->permission() == MicPermission::Denied) {
		silent = "microphone access is off in the system's privacy settings";
	} else if (want_sound_) {
		const std::vector<std::string> names = mic_->names();
		const int i = choose_microphone(names, setup_.mic, setup_.camera);
		const Microphone::Sink sink = [this](const ClipSound &s) {
			if (take_sound_) {
				rec_->push_audio(s);
			}
		};
		sound_ = mic_->open(i, sink, &silent) || (i != kMicSystem && mic_->open(kMicSystem, sink, &silent));
	}
	c.audio = sound_;
	if (!rec_->start(c, why)) {
		mic_->close();
		phase_ = ClipPhase::Idle;
		return false;
	}
	LOGW("video: recording %ux%u per eye at %.0f, %s sound, into %s", c.eye_w, c.eye_h, c.fps, sound_ ? "with" : "no",
	     c.path.c_str());
	because_.clear();
	changed_ = drained_ = false;
	take_sound_ = sound_;
	phase_ = ClipPhase::Recording;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		queue_.clear();
		taking_ = true;
		draining_ = false;
		stream_ = f->stream_generation;
		frame_w_ = f->width;
		frame_h_ = f->height;
		pixel_aspect_ = f->pixel_aspect;
		taken_ = dropped_ = 0;
	}
	worker_ = std::thread(&ClipSession::worker, this);
	if (want_sound_ && !sound_) {
		say("Recording without sound: " + silent, 6);
	}
	return true;
}

void
ClipSession::stop()
{
	if (phase_ == ClipPhase::WaitingMic) {
		phase_ = ClipPhase::Idle;
		first_.reset();
	} else {
		end("");
	}
}

void
ClipSession::end(const std::string &because)
{
	if (phase_ != ClipPhase::Recording) {
		return;
	}
	because_ = because;
	phase_ = ClipPhase::Saving;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		taking_ = false;
		draining_ = true; // the worker hands over what waits, then ends the clip
	}
	cv_.notify_all();
}

void
ClipSession::poll(bool camera_live)
{
	if (phase_ == ClipPhase::WaitingMic) {
		if (!camera_live) {
			stop();
		} else if (mic_->permission() != MicPermission::NotAsked) {
			std::string why;
			if (!begin(&why)) {
				say("Not recording: " + why, 5);
			}
		}
		return;
	}
	if (phase_ == ClipPhase::Recording) {
		if (sound_ && !mic_lost_ && mic_->lost()) {
			mic_lost_ = true;
			say("The microphone was unplugged. The video goes on without sound", 6);
		}
		if (!camera_live) {
			end("The camera stopped");
		} else if (changed_) {
			end("The camera's picture changed");
		} else if (!rec_->stats().problem.empty() || rec_->finished()) {
			end(""); // by itself: the recorder's own words say why
		}
	}
	if (phase_ == ClipPhase::Saving && drained_ && rec_->finished()) {
		complete();
	}
}

void
ClipSession::complete()
{
	take_sound_ = false;
	mic_->close();
	if (worker_.joinable()) {
		worker_.join();
	}
	const double seconds = rec_->stats().duration_s;
	const ClipResult r = rec_->stop();
	const bool slow = clip_too_slow(r.frames, seconds, setup_.fps);
	phase_ = ClipPhase::Idle;
	LOGW("video: %s %s; %llu frames, %llu + %llu left out%s%s", r.ok ? "saved" : "FAILED", r.path.c_str(),
	     (unsigned long long)r.frames, (unsigned long long)dropped_, (unsigned long long)r.frames_dropped,
	     r.error.empty() ? "" : "; ", r.error.c_str());
	if (r.frames > 1 && seconds > 0) {
		LOGW("video: %.1f frames a second of the camera's %.0f%s", (double)(r.frames - 1) / seconds, setup_.fps,
		     slow ? ": too few" : "");
	}
	if (!r.ok) {
		std::string t = "The video could not be saved: " + (r.error.empty() ? "unknown error" : r.error);
		if (!r.path.empty()) {
			t += ". What was recorded is in " + file_part(r.path);
		}
		say(t, 8);
		return;
	}
	saved_ = r.path;
	std::string t = because_.empty() ? "Video saved" : because_ + ". The video up to then is saved";
	if (!r.warning.empty()) {
		t += ". " + r.warning;
	} else if (want_sound_ && !sound_) {
		t += ", without sound";
	}
	if (slow && setup_.measured_fps > 0 && setup_.measured_fps < kTooSlow * setup_.fps) {
		// Already so before the clip: a webcam takes longer pictures in the dark, or it is this computer.
		t += ". This computer could not keep up, or the camera has too little light: some pictures are missing";
	} else if (slow || (dropped_ + r.frames_dropped) * 20 > taken_ + dropped_) {
		t += ". This computer could not keep up: some pictures are missing";
	}
	say(t, t.size() > 20 ? 6 : 2);
}

void
ClipSession::finish()
{
	stop();
	if (phase_ == ClipPhase::Saving) {
		complete();
	}
	if (repair_.joinable()) {
		repair_.join();
	}
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------

void
ClipSession::push(const std::shared_ptr<const CpuStereoFrame> &f, const ConvergenceSnapshot &conv)
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (!taking_) {
			return;
		}
		if (f->stream_generation != stream_ || f->width != frame_w_ || f->height != frame_h_ ||
		    f->pixel_aspect != pixel_aspect_) {
			taking_ = false; // another camera, or the eyes lie differently: not in one clip
			changed_ = true;
			return;
		}
		if (queue_.size() >= kQueue) {
			dropped_++;
			return;
		}
		taken_++;
		queue_.push_back({f, conv});
	}
	cv_.notify_one();
}

void
ClipSession::worker()
{
	int64_t spent_ns = 0;
	uint64_t n = 0;
	for (;;) {
		Item it;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			cv_.wait(lk, [this] { return !queue_.empty() || draining_; });
			if (queue_.empty()) {
				break;
			}
			it = std::move(queue_.front());
			queue_.pop_front();
		}
		const int64_t t0 = mono_now_ns();
		const CpuStereoFrame &f = *it.frame;
		ClipFrame v;
		v.y = f.data.data();
		v.y_pitch = f.y_pitch;
		v.uv = f.data.data() + f.uv_offset;
		v.uv_pitch = f.uv_pitch;
		v.half_sbs_rows = f.pixel_aspect > 1.5f ? f.height : 0; // clip_eye_size() took it: 1 or 2
		v.timestamp_ns = it.frame->time.left_ns - picture_delay_ns_; // when it was seen, as the sound is when it was heard
		v.meta = frame_meta_of(it.conv, it.frame->result, 0, Pinhole(), 0);
		rec_->push_video(v);
		spent_ns += mono_now_ns() - t0;
		n++;
	}
	if (n > 0) {
		// Where the time goes when a computer cannot keep up.
		LOGW("video: %llu frames given to the recorder, %.2f ms each with size, colour and copy", (unsigned long long)n,
		     (double)spent_ns / 1e6 / (double)n);
	}
	rec_->request_stop();
	drained_ = true;
}

// ---------------------------------------------------------------------------
// After a crash
// ---------------------------------------------------------------------------

void
ClipSession::repair_interrupted(const std::string &folder)
{
	if (repair_.joinable()) {
		return;
	}
	repair_ = std::thread([this, folder] {
		unsigned ok = 0, failed = 0;
		for (const std::string &path : rec_->find_interrupted(folder)) {
			const ClipResult r = rec_->recover(path);
			LOGW("video: interrupted recording %s: %s", path.c_str(), r.ok ? r.path.c_str() : r.error.c_str());
			(r.ok ? ok : failed)++;
		}
		if (ok > 0) {
			say(ok == 1 ? "The last video was cut off. What was recorded is saved"
			            : std::to_string(ok) + " videos were cut off. What was recorded is saved",
			    8);
		}
		if (failed > 0) {
			say(failed == 1 ? "A video that was cut off could not be repaired. Its file is still there"
			                : std::to_string(failed) + " videos that were cut off could not be repaired. Their files are still there",
			    8);
		}
	});
}

} // namespace dxrcam
