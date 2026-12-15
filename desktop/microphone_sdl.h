// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The computer's microphones, through SDL3's audio API. Nothing is
 *         touched before names() or open(); listing opens no device.
 */

#pragma once

#include "microphone.h"

#include <SDL3/SDL.h>

#include <atomic>

namespace dxrcam {

//! The system's answer for this app (microphone_permission.*).
MicPermission
system_mic_permission();
void
ask_system_mic_permission();

class SdlMicrophone : public Microphone
{
public:
	~SdlMicrophone() override;
	std::vector<std::string>
	names() override;
	MicPermission
	permission() override
	{
		return system_mic_permission();
	}
	void
	ask() override
	{
		ask_system_mic_permission();
	}
	bool
	open(int index, Sink sink, std::string *why) override;
	void
	close() override;
	bool
	lost() override;

private:
	bool
	ready();
	static void SDLCALL
	on_data(void *self, SDL_AudioStream *stream, int additional, int total);
	static bool SDLCALL
	on_event(void *self, SDL_Event *e);

	bool tried_ = false, ready_ = false;
	std::vector<SDL_AudioDeviceID> ids_; //!< of the last names()
	SDL_AudioStream *stream_ = nullptr;
	Sink sink_;
	MicClock clock_;
	std::vector<float> block_;
	// What came since open(): sound is lost when the thread that fetches it is held up.
	struct Flow
	{
		int64_t first = 0, last = 0, longest = 0, sink = 0; //!< ns
		uint64_t blocks = 0, frames = 0, late = 0;          //!< late: over 25 ms after the one before
	};
	Flow flow_; //!< the audio thread's, while the stream is open
	std::atomic<uint32_t> removed_{0};  //!< a recording device that was unplugged meanwhile
	std::atomic<int64_t> removed_ns_{0};
};

} // namespace dxrcam
