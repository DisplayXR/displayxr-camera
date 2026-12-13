// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What the tests can make go wrong in the recorder. All zero in the app.
 */

#pragma once

#include <atomic>
#include <cstdint>

namespace dxrcam {
namespace desktop {

struct TestHooks
{
	//! A recording cannot grow past this many bytes (a full disk). 0 = no limit.
	std::atomic<uint64_t> file_limit{0};
	//! The encoder takes this much longer for every frame.
	std::atomic<uint32_t> encode_delay_ms{0};
	//! ... and once, at the start of frame 30, this much.
	std::atomic<uint32_t> encode_stall_ms{0};
	//! The disk takes this much longer for every fragment.
	std::atomic<uint32_t> disk_delay_ms{0};
	//! Opening the encoder takes this much longer.
	std::atomic<uint32_t> open_delay_ms{0};
	//! The room kept in front for the index; 0 = the recorder's own choice.
	std::atomic<uint32_t> index_room{0};
	//! stop() leaves the file as a crash after so many of the finishing steps would (1..).
	std::atomic<int> die_at_step{0};
	//! The first so many encoders do not open.
	std::atomic<uint32_t> refuse_encoders{0};
};

TestHooks &
test_hooks();

} // namespace desktop
} // namespace dxrcam
