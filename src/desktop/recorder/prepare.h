// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A camera frame to the picture the encoder takes, in ONE pass: size
 *         (nv12_rows.h), colour (color_convert.h) and copy, two rows at a time, so
 *         that nothing of a 12 MB frame is read or written twice. A few threads
 *         share the rows, because one slow core must not be the limit.
 */

#pragma once

#include "recorder.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace dxrcam {
namespace desktop {

//! A picture in the file's colours, laid out as the encoders like it: the rows on
//! 64 bytes, room up to 32 whole rows, both planes in one block.
class ReadyPicture
{
public:
	ReadyPicture(uint32_t width, uint32_t height);
	uint8_t *y, *uv;
	size_t pitch;
	size_t size; //!< from y on

private:
	std::unique_ptr<uint8_t[]> memory_;
};

//! Threads that stay, for work in pieces. One caller at a time.
class Bands
{
public:
	//! @p threads with the caller's own: 1 starts none.
	explicit Bands(uint32_t threads);
	~Bands();
	Bands(const Bands &) = delete;
	Bands &
	operator=(const Bands &) = delete;

	//! @p piece(0 .. pieces - 1), each once, on whichever thread is free; returns
	//! when all are done. It does not wait for a thread that has not woken up yet.
	void
	run(uint32_t pieces, const std::function<void(uint32_t)> &piece);

	uint32_t
	threads() const
	{
		return (uint32_t)workers_.size() + 1;
	}
	//! What run() used of the processor since the last call, all threads, ns.
	int64_t
	take_cpu_ns()
	{
		return cpu_ns_.exchange(0);
	}

private:
	void
	work();
	void
	take_pieces(const std::function<void(uint32_t)> &piece, uint32_t pieces);

	std::vector<std::thread> workers_;
	std::mutex m_;
	std::condition_variable wake_, done_;
	const std::function<void(uint32_t)> *piece_ = nullptr; //!< null: nothing to do
	uint32_t pieces_ = 0, inside_ = 0;
	uint64_t turn_ = 0;
	bool quit_ = false;
	std::atomic<uint32_t> next_{0};
	std::atomic<int64_t> cpu_ns_{0};
};

//! The number of threads for this computer: 2 to 4, 1 where there is one core.
uint32_t
prepare_threads();

//! False: the frame is not one of @p width x @p height (null, a pitch too small, another half_sbs_rows).
bool
can_prepare(const VideoFrame &f, uint32_t width, uint32_t height);

//! @p f as @p out, in BT.709 limited. @p width and @p height: of the whole picture, even.
void
prepare(const VideoFrame &f, ColorSpace from, uint32_t width, uint32_t height, Bands *bands, ReadyPicture *out);

//! Processor time this thread, or the whole program, has used so far.
int64_t
thread_cpu_ns();
int64_t
process_cpu_ns();

} // namespace desktop
} // namespace dxrcam
