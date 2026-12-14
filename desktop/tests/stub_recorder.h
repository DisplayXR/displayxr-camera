// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A ClipRecorder that encodes nothing and writes no file: it remembers
 *         what it was given and fails on demand. For the tests, and for looking
 *         at the video controls (-DDXRCAM_STUB_RECORDER=ON).
 */

#pragma once

#include "camera_fake.h"
#include "clip_recorder.h"
#include "mono_clock.h"
#include "nv12_rows.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

namespace dxrcam {

//! Shared with the test, which outlives the recorder.
struct StubLog
{
	// What it does
	bool refuse = false;         //!< start() fails
	uint64_t disk_full_after = 0; //!< frames, then the clip ends by itself (0 = never)
	bool keeps_clip = true;      //!< ... and what was recorded is a finished clip
	int64_t finish_ns = 0;       //!< how long completing the file takes
	std::vector<std::string> interrupted;
	bool repair_fails = false;

	// What it saw
	std::mutex m;
	ClipConfig config;
	uint64_t starts = 0, stops = 0, frames = 0, late_pushes = 0;
	std::vector<int64_t> times;
	std::vector<dxrmedia::FrameMeta> metas;
	std::vector<uint8_t> last; //!< the last frame, tight NV12
	size_t sound_frames = 0;
	std::vector<int64_t> clicks, flashes; //!< where they begin
	bool loud = false, bright = false;
};

class StubRecorder : public ClipRecorder
{
public:
	explicit StubRecorder(std::shared_ptr<StubLog> log) : log_(std::move(log)) {}

	bool
	start(const ClipConfig &c, std::string *why) override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		if (log_->refuse) {
			*why = "no encoder";
			return false;
		}
		log_->config = c;
		log_->starts++;
		log_->frames = log_->sound_frames = 0;
		log_->times.clear();
		log_->metas.clear();
		running_ = true;
		done_ns_ = 0;
		problem_.clear();
		return true;
	}
	void
	push_video(const ClipFrame &f) override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		if (!running_) {
			log_->late_pushes++;
			return;
		}
		const ClipConfig &c = log_->config;
		const size_t w = (size_t)c.eye_w * 2, h = c.eye_h;
		log_->last.resize(w * h * 3 / 2);
		for (size_t r = 0; r < h + h / 2; r++) {
			const bool luma = r < h;
			const uint8_t *const in = luma ? f.y : f.uv;
			const size_t pitch = luma ? f.y_pitch : f.uv_pitch, row = luma ? r : r - h;
			uint8_t *const o = &log_->last[r * w];
			if (f.half_sbs_rows != 0) {
				halved_row(in, pitch, luma ? f.half_sbs_rows : (f.half_sbs_rows + 1) / 2, (uint32_t)row, (uint32_t)w, o);
			} else {
				std::copy_n(in + row * pitch, w, o);
			}
		}
		log_->times.push_back(f.timestamp_ns);
		log_->metas.push_back(f.meta);
		log_->frames++;
		// The synthetic camera's flash: the middle of its square, in the left eye.
		const float u = (kFakeFlashX + kFakeFlashSize * 0.5f) * 9 / 16, v = kFakeFlashY + kFakeFlashSize * 0.5f;
		const bool bright = log_->last[(size_t)(v * (float)h) * w + (size_t)(u * (float)c.eye_w)] > 200;
		if (bright && !log_->bright) {
			log_->flashes.push_back(f.timestamp_ns);
		}
		log_->bright = bright;
		if (log_->disk_full_after != 0 && log_->frames >= log_->disk_full_after) {
			problem_ = "the disk is full";
			running_ = false;
			done_ns_ = mono_now_ns() + log_->finish_ns;
		}
	}
	void
	push_audio(const ClipSound &s) override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		if (!running_) {
			return;
		}
		log_->sound_frames += s.frames;
		for (size_t i = 0; i < s.frames; i++) {
			const bool loud = std::fabs(s.data[i * 2]) > 0.5f;
			const int64_t t = s.timestamp_ns + (int64_t)i * 1000000000LL / 48000;
			if (loud && (log_->clicks.empty() || t - log_->clicks.back() > 100000000LL)) {
				log_->clicks.push_back(t);
			}
		}
	}
	void
	request_stop() override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		if (running_) {
			running_ = false;
			done_ns_ = mono_now_ns() + log_->finish_ns;
		}
	}
	bool
	finished() const override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		return !running_ && done_ns_ != 0 && mono_now_ns() >= done_ns_;
	}
	ClipResult
	stop() override
	{
		request_stop();
		std::lock_guard<std::mutex> lk(log_->m);
		log_->stops++;
		ClipResult r;
		r.frames = log_->frames;
		r.ok = problem_.empty() || log_->keeps_clip;
		if (r.ok) {
			r.path = log_->config.path;
			r.warning = problem_.empty() ? "" : "It ended early: " + problem_;
		} else {
			r.error = problem_;
			r.path = log_->config.path.substr(0, log_->config.path.size() - 4) + ".recording.mp4";
		}
		return r;
	}
	ClipStats
	stats() const override
	{
		std::lock_guard<std::mutex> lk(log_->m);
		ClipStats s;
		s.problem = problem_;
		if (!log_->times.empty()) {
			s.duration_s = (double)(log_->times.back() - log_->times.front()) / 1e9;
		}
		return s;
	}
	std::vector<std::string>
	find_interrupted(const std::string &) override
	{
		return log_->interrupted;
	}
	ClipResult
	recover(const std::string &path) override
	{
		ClipResult r;
		r.ok = !log_->repair_fails;
		r.path = path;
		r.error = r.ok ? "" : "there is no picture in it";
		return r;
	}

private:
	std::shared_ptr<StubLog> log_;
	bool running_ = false;
	int64_t done_ns_ = 0;
	std::string problem_;
};

} // namespace dxrcam
