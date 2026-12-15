// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The microphone of a recording: 48 kHz stereo, timestamped on the
 *         cameras' clock (mono_now_ns). Open only while a clip is recorded.
 *         SdlMicrophone (microphone_sdl.h) is the real one; FakeMicrophone goes
 *         with the synthetic camera. tests/test_microphone.cpp.
 */

#pragma once

#include "clip_recorder.h"

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace dxrcam {

constexpr uint32_t kMicRate = 48000;

//! What the user chose in the picker (remembered).
struct MicChoice
{
	enum class Kind : uint32_t
	{
		Auto, //!< the open camera's own, else the system's
		Off,
		Named,
	};
	Kind kind = Kind::Auto;
	std::string name; //!< Named
};

constexpr int kMicSystem = -1; //!< the system's default microphone

/*!
 * The microphone to open: an index into @p names, or kMicSystem. Auto looks for
 * the one whose name holds the camera's ("Microphone (Foo 3D)" for "Foo 3D").
 * A named one that is not plugged in: as Auto. (Off is the caller's.)
 */
int
choose_microphone(const std::vector<std::string> &names, const MicChoice &choice, const std::string &camera);

/*!
 * When the first sample of a block was captured. The system hands a block over
 * when its last sample is in, or somewhat LATER, never earlier: the first is at
 * most the block's length ago. The blocks follow each other without a gap, so
 * the earliest of these bounds counts, which takes the jitter of the audio
 * thread out; a slow pull follows a device clock that differs from ours, and a
 * real gap starts over.
 */
class MicClock
{
public:
	//! @p now_ns: when the block (@p frames samples) was handed over.
	int64_t
	stamp(int64_t now_ns, size_t frames, uint32_t rate = kMicRate);

private:
	bool started_ = false;
	int64_t next_ = 0;
};

enum class MicPermission : uint32_t
{
	Granted,
	NotAsked, //!< ask() makes the system put the question to the user
	Denied,
};

//! The system's answer for this app (microphone_permission.*).
MicPermission
system_mic_permission();
void
ask_system_mic_permission();

class Microphone
{
public:
	typedef std::function<void(const ClipSound &)> Sink; //!< on the audio thread

	virtual ~Microphone() = default;
	virtual std::vector<std::string>
	names() = 0;
	virtual MicPermission
	permission() = 0;
	virtual void
	ask() = 0;
	//! @p index of names(), or kMicSystem. false: @p why.
	virtual bool
	open(int index, Sink sink, std::string *why) = 0;
	//! The sink is not called after this returns.
	virtual void
	close() = 0;
	//! The open one was unplugged.
	virtual bool
	lost() = 0;
};

/*!
 * The microphone of the synthetic camera: a faint hum, and a click (5 ms of
 * 1 kHz) whose first sample lies exactly at every multiple of kFakeFlashPeriodNs
 * on the mono_now_ns clock, where the synthetic picture's flash begins
 * (camera_fake.h). The distance of the two in a recorded file is the offset
 * between sound and picture.
 */
class FakeMicrophone : public Microphone
{
public:
	enum class Mode : uint32_t
	{
		Normal,
		None,   //!< no microphone at this computer
		Denied, //!< switched off in the system's settings
		Ask,    //!< the system asks; the answer comes after a second
		Drop,   //!< unplugged 2 s after it was opened
	};
	explicit FakeMicrophone(Mode mode = Mode::Normal) : mode_(mode) {}
	~FakeMicrophone() override;
	std::vector<std::string>
	names() override;
	MicPermission
	permission() override;
	void
	ask() override;
	bool
	open(int index, Sink sink, std::string *why) override;
	void
	close() override;
	bool
	lost() override
	{
		return lost_;
	}

private:
	void
	run();

	const Mode mode_;
	int64_t asked_ns_ = 0;
	Sink sink_;
	std::thread thread_;
	std::atomic<bool> quit_{false}, lost_{false};
};

} // namespace dxrcam
