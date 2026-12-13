// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Which microphone, its clock, and the synthetic one, see microphone.h.
 */

#include "microphone.h"

#include "camera_fake.h"
#include "mono_clock.h"

#include <chrono>
#include <cmath>

namespace dxrcam {

namespace {

//! Lower case, letters and digits only (bytes above ASCII are letters).
std::string
plain(const std::string &s)
{
	std::string o;
	for (const char ch : s) {
		const unsigned char c = (unsigned char)ch;
		if (c >= 'A' && c <= 'Z') {
			o += (char)(c - 'A' + 'a');
		} else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80) {
			o += (char)c;
		}
	}
	return o;
}

} // namespace

int
choose_microphone(const std::vector<std::string> &names, const MicChoice &choice, const std::string &camera)
{
	if (choice.kind == MicChoice::Kind::Named) {
		for (size_t i = 0; i < names.size(); i++) {
			if (names[i] == choice.name) {
				return (int)i;
			}
		}
	}
	const std::string cam = plain(camera);
	for (size_t i = 0; i < names.size() && cam.size() >= 4; i++) {
		if (plain(names[i]).find(cam) != std::string::npos) {
			return (int)i;
		}
	}
	return kMicSystem;
}

int64_t
MicClock::stamp(int64_t now, size_t frames, uint32_t rate)
{
	constexpr int64_t kGapNs = 100000000LL;
	const int64_t length = (int64_t)((double)frames * 1e9 / (double)rate);
	const int64_t latest = now - length;
	const int64_t late = latest - next_;
	if (!started_ || late < 0 || late > kGapNs) {
		started_ = true;
		next_ = latest;
	} else {
		next_ += late / 256;
	}
	const int64_t t = next_;
	next_ += length;
	return t;
}

// ---------------------------------------------------------------------------

FakeMicrophone::~FakeMicrophone()
{
	close();
}

std::vector<std::string>
FakeMicrophone::names()
{
	if (mode_ == Mode::None) {
		return {};
	}
	return {"Desk microphone", "Microphone (Synthetic 3D camera)"};
}

MicPermission
FakeMicrophone::permission()
{
	if (mode_ == Mode::Denied) {
		return MicPermission::Denied;
	}
	if (mode_ == Mode::Ask && (asked_ns_ == 0 || mono_now_ns() - asked_ns_ < 1000000000LL)) {
		return MicPermission::NotAsked;
	}
	return MicPermission::Granted;
}

void
FakeMicrophone::ask()
{
	asked_ns_ = mono_now_ns();
}

bool
FakeMicrophone::open(int, Sink sink, std::string *why)
{
	close();
	if (mode_ == Mode::None || mode_ == Mode::Denied) {
		*why = "no microphone was found";
		return false;
	}
	sink_ = std::move(sink);
	quit_ = lost_ = false;
	thread_ = std::thread(&FakeMicrophone::run, this);
	return true;
}

void
FakeMicrophone::close()
{
	quit_ = true;
	if (thread_.joinable()) {
		thread_.join();
	}
}

void
FakeMicrophone::run()
{
	constexpr int64_t kBlockNs = 10000000LL;
	constexpr size_t kBlock = kMicRate / 100;
	constexpr double kTau = 6.283185307179586;
	std::vector<float> s(kBlock * 2);
	const int64_t t0 = mono_now_ns();
	for (int64_t t = t0 / kBlockNs * kBlockNs; !quit_; t += kBlockNs) {
		const int64_t now = mono_now_ns();
		if (now < t + kBlockNs) {
			std::this_thread::sleep_for(std::chrono::nanoseconds(t + kBlockNs - now)); // the block is full then
		}
		if (mode_ == Mode::Drop && t - t0 > 2000000000LL) {
			lost_ = true;
			return;
		}
		const int64_t phase = t % kFakeFlashPeriodNs;
		for (size_t i = 0; i < kBlock; i++) {
			const double at = (double)phase / 1e9 + (double)i / kMicRate;
			double v = 0.01 * std::sin(kTau * 200 * at);
			if (at < 0.005) {
				v = 0.8 * std::cos(kTau * 1000 * at); // full from its first sample
			}
			s[i * 2] = s[i * 2 + 1] = (float)v;
		}
		ClipSound c;
		c.data = s.data();
		c.frames = kBlock;
		c.timestamp_ns = t;
		sink_(c);
	}
}

} // namespace dxrcam
