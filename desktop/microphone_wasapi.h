// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The microphone on Windows, through WASAPI. SDL asks Windows for its
 *         smallest buffer, about 20 ms, and does not see that sound was lost
 *         when a busy computer fetches it later than that. This one has a second
 *         of buffer, and takes each block's time from the device.
 */

#pragma once

#include "microphone.h"

#include <condition_variable>
#include <mutex>

namespace dxrcam {

class WasapiMicrophone : public Microphone
{
public:
	~WasapiMicrophone() override;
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
	run(std::wstring id); //!< empty: the system's default

	std::vector<std::wstring> ids_; //!< of the last names()
	Sink sink_;
	std::thread thread_;
	std::atomic<bool> quit_{false}, lost_{false};
	std::mutex mutex_;
	std::condition_variable cv_;
	int opened_ = 0; //!< under mutex_: 0 = not known yet, 1 = it runs, -1 = it does not
};

} // namespace dxrcam
