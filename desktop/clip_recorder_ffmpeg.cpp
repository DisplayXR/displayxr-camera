// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The app's recorder: the library in src/desktop/recorder/, call for call.
 */

#include "clip_recorder.h"

#include "log.h"
#include "mono_clock.h"
#include "prepare.h"
#include "recorder.h"

#include <atomic>
#include <cstdlib>

namespace dxrcam {

namespace {

ClipResult
result_of(const desktop::RecorderResult &r)
{
	ClipResult c;
	c.ok = r.ok;
	c.path = r.path;
	c.error = r.error;
	c.warning = r.warning;
	c.frames = r.frames;
	c.frames_dropped = r.frames_dropped;
	return c;
}

class FfmpegRecorder : public ClipRecorder
{
public:
	bool
	start(const ClipConfig &c, std::string *why) override
	{
		desktop::RecorderConfig r;
		r.path = c.path;
		r.eye_width = c.eye_w;
		r.eye_height = c.eye_h;
		r.fps = c.fps;
		r.color = desktop::ColorSpace::Bt601Full;
		r.audio = c.audio;
		r.stereo = c.stereo;
		// For comparing encoders on one computer: DXRCAM_ENCODER=hevc_qsv, and its options.
		if (const char *e = std::getenv("DXRCAM_ENCODER")) {
			r.encoder = e;
		}
		if (const char *e = std::getenv("DXRCAM_ENCODER_OPTIONS")) {
			r.encoder_options = e;
		}
		if (!r.encoder.empty() || !r.encoder_options.empty()) {
			LOGW("video: encoder \"%s\" with options \"%s\", as the environment asks", r.encoder.c_str(),
			     r.encoder_options.c_str());
		}
		cpu_ns_ = desktop::process_cpu_ns();
		start_ns_ = mono_now_ns();
		used_cores_ = 0;
		early_ = 0;
		return rec_.start(r, why);
	}
	void
	push_video(const ClipFrame &f) override
	{
		desktop::VideoFrame v;
		v.y = f.y;
		v.y_pitch = f.y_pitch;
		v.uv = f.uv;
		v.uv_pitch = f.uv_pitch;
		v.half_sbs_rows = f.half_sbs_rows;
		v.timestamp_ns = f.timestamp_ns;
		v.meta = f.meta;
		if (rec_.push_video(v) == desktop::PushResult::NotRecording) {
			early_++; // the encoder is still starting: the clip begins after these
		}
	}
	void
	push_audio(const ClipSound &s) override
	{
		desktop::AudioChunk a;
		a.data = s.data;
		a.frames = s.frames;
		a.channels = 2;
		a.sample_rate = 48000;
		a.format = desktop::SampleFormat::F32;
		a.timestamp_ns = s.timestamp_ns;
		rec_.push_audio(a);
	}
	void
	request_stop() override
	{
		if (used_cores_ == 0) {
			const int64_t cpu = desktop::process_cpu_ns() - cpu_ns_, wall = mono_now_ns() - start_ns_;
			used_cores_ = wall > 0 ? (double)cpu / (double)wall : 0;
			used_ms_ = (double)cpu / 1e6;
		}
		rec_.request_stop();
	}
	bool
	finished() const override
	{
		return rec_.finished();
	}
	ClipResult
	stop() override
	{
		const desktop::RecorderResult r = rec_.stop();
		LOGW("video: %s (%s), %llu bytes; sound %s, %.3f s late, %.3f s of gaps, clock %+.0f ppm",
		     r.encoder.empty() ? "no encoder" : r.encoder.c_str(), r.codec.c_str(), (unsigned long long)r.file_bytes,
		     r.has_audio ? "yes" : "no", r.audio_start_s, r.audio_gap_s, r.audio_drift_ppm);
		LOGW("video: %llu frames came before the encoder was ready, %llu had no later time than the one before",
		     (unsigned long long)early_.load(), (unsigned long long)r.frames_skipped);
		const desktop::RecorderTimings &t = r.timings;
		LOGW("video: %llu of %llu frames left out by the recorder; ms mean/max: size and colour %.1f/%.1f, encoder %.1f/%.1f, "
		     "to the disk thread %.1f/%.1f, disk %.0f/%.0f; longest queue %u of %u",
		     (unsigned long long)r.frames_dropped, (unsigned long long)(r.frames + r.frames_dropped), t.prepare.mean_ms,
		     t.prepare.max_ms, t.encode.mean_ms, t.encode.max_ms, t.hand_to_disk.mean_ms, t.hand_to_disk.max_ms,
		     t.disk.mean_ms, t.disk.max_ms, t.queue_longest, t.queue_limit);
		LOGW("video: processor time a frame, ms: size and colour %.2f (on %u threads), encoder %.2f, the whole app %.1f (%.1f cores)",
		     t.prepare_cpu_ms, t.prepare_threads, t.encode_cpu_ms, r.frames > 0 ? used_ms_ / (double)r.frames : 0.0,
		     used_cores_);
		return result_of(r);
	}
	ClipStats
	stats() const override
	{
		const desktop::RecorderStats s = rec_.stats();
		return {s.duration_s, s.problem};
	}
	std::vector<std::string>
	find_interrupted(const std::string &folder) override
	{
		return desktop::find_interrupted(folder);
	}
	ClipResult
	recover(const std::string &recording) override
	{
		return result_of(desktop::recover(recording));
	}

private:
	desktop::Recorder rec_;
	int64_t cpu_ns_ = 0, start_ns_ = 0;
	std::atomic<uint64_t> early_{0}; //!< given while the encoder was starting
	double used_cores_ = 0, used_ms_ = 0; //!< by the whole app, from start() to the end of the clip
};

} // namespace

std::unique_ptr<ClipRecorder>
make_clip_recorder()
{
	return std::unique_ptr<ClipRecorder>(new FfmpegRecorder);
}

} // namespace dxrcam
