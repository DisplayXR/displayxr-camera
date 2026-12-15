// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The computer's microphones, see microphone_sdl.h.
 */

#include "microphone_sdl.h"

#include "log.h"
#include "mono_clock.h"

#include <algorithm>

namespace dxrcam {

SdlMicrophone::~SdlMicrophone()
{
	close();
	if (ready_) {
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
}

bool
SdlMicrophone::ready()
{
	if (!tried_) {
		tried_ = true;
		ready_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
		if (!ready_) {
			LOGW("microphone: no audio system: %s", SDL_GetError());
		}
	}
	return ready_;
}

std::vector<std::string>
SdlMicrophone::names()
{
	std::vector<std::string> out;
	ids_.clear();
	if (!ready()) {
		return out;
	}
	int n = 0;
	SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n);
	for (int i = 0; ids != nullptr && i < n; i++) {
		const char *name = SDL_GetAudioDeviceName(ids[i]);
		if (name != nullptr) {
			ids_.push_back(ids[i]);
			out.push_back(name);
		}
	}
	SDL_free(ids);
	return out;
}

bool
SdlMicrophone::open(int index, Sink sink, std::string *why)
{
	close();
	if (!ready() || ids_.empty()) {
		*why = "no microphone was found";
		return false;
	}
	sink_ = std::move(sink);
	clock_ = MicClock();
	flow_ = Flow();
	removed_ = 0;
	// The default follows the system when the user changes it, or unplugs the one in use.
	const SDL_AudioDeviceID id =
	    index >= 0 && index < (int)ids_.size() ? ids_[(size_t)index] : SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
	const SDL_AudioSpec spec = {SDL_AUDIO_F32, 2, (int)kMicRate};
	stream_ = SDL_OpenAudioDeviceStream(id, &spec, &SdlMicrophone::on_data, this);
	if (stream_ == nullptr) {
		LOGW("microphone: not opened: %s", SDL_GetError());
		*why = "the microphone could not be opened";
		return false;
	}
	SDL_AddEventWatch(&SdlMicrophone::on_event, this);
	if (!SDL_ResumeAudioStreamDevice(stream_)) {
		LOGW("microphone: not started: %s", SDL_GetError());
		*why = "the microphone did not start";
		close();
		return false;
	}
	SDL_AudioSpec device = {};
	int frames = 0;
	SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &device, &frames);
	LOGW("microphone: %s: %d Hz, %d channels, blocks of %d",
	     index >= 0 ? SDL_GetAudioDeviceName(id) : "the system's default", device.freq, device.channels, frames);
	return true;
}

void
SdlMicrophone::close()
{
	if (stream_ != nullptr) {
		SDL_RemoveEventWatch(&SdlMicrophone::on_event, this);
		SDL_DestroyAudioStream(stream_); // closes the device with it, and waits for its thread
		stream_ = nullptr;
		const Flow &f = flow_;
		if (f.blocks > 1) {
			LOGW("microphone: %llu blocks, %.3f s of sound in %.3f s; longest wait for one %.1f ms, %llu over 25 ms; "
			     "longest hand-over %.1f ms",
			     (unsigned long long)f.blocks, (double)f.frames / kMicRate, (double)(f.last - f.first) / 1e9,
			     (double)f.longest / 1e6, (unsigned long long)f.late, (double)f.sink / 1e6);
		}
	}
}

void SDLCALL
SdlMicrophone::on_data(void *self, SDL_AudioStream *stream, int, int)
{
	SdlMicrophone *m = (SdlMicrophone *)self;
	const int64_t now = mono_now_ns();
	const int bytes = SDL_GetAudioStreamAvailable(stream);
	const size_t frames = bytes > 0 ? (size_t)bytes / (2 * sizeof(float)) : 0;
	if (frames == 0) {
		return;
	}
	m->block_.resize(frames * 2);
	const int got = SDL_GetAudioStreamData(stream, m->block_.data(), (int)(frames * 2 * sizeof(float)));
	if (got <= 0) {
		return;
	}
	ClipSound c;
	c.data = m->block_.data();
	c.frames = (size_t)got / (2 * sizeof(float));
	c.timestamp_ns = m->clock_.stamp(now, c.frames);
	m->sink_(c);
	Flow &f = m->flow_;
	if (f.blocks == 0) {
		f.first = now;
	} else {
		f.longest = std::max(f.longest, now - f.last);
		f.late += now - f.last > 25000000LL ? 1 : 0;
	}
	f.last = now;
	f.blocks++;
	f.frames += c.frames;
	f.sink = std::max(f.sink, mono_now_ns() - now);
}

bool SDLCALL
SdlMicrophone::on_event(void *self, SDL_Event *e)
{
	SdlMicrophone *m = (SdlMicrophone *)self;
	if (e->type == SDL_EVENT_AUDIO_DEVICE_REMOVED && e->adevice.recording) {
		m->removed_ns_ = mono_now_ns();
		m->removed_ = e->adevice.which;
	}
	return true;
}

bool
SdlMicrophone::lost()
{
	// SDL goes on with silence for a device that was unplugged. It forgets one
	// nobody uses, and moves a stream of the system's default to the next
	// default: one it still knows a second later is ours, and gone.
	const SDL_AudioDeviceID id = removed_;
	return stream_ != nullptr && id != 0 && mono_now_ns() - removed_ns_ > 1000000000LL &&
	       SDL_GetAudioDeviceName(id) != nullptr;
}

} // namespace dxrcam
