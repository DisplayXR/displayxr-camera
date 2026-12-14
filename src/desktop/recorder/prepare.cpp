// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See prepare.h.
 */

#include "prepare.h"

#include "color_convert.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <ctime>
#endif

namespace dxrcam {
namespace desktop {

namespace {

constexpr uint32_t kPairs = 32; // row pairs in one piece: small enough that the last one is not waited for long

#ifdef _WIN32
int64_t
ns_of(const FILETIME &kernel, const FILETIME &user)
{
	const auto n = [](const FILETIME &f) { return (int64_t)((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime); };
	return (n(kernel) + n(user)) * 100;
}
#else
int64_t
ns_of(clockid_t clock)
{
	timespec t;
	return clock_gettime(clock, &t) == 0 ? (int64_t)t.tv_sec * 1000000000 + t.tv_nsec : 0;
}
#endif

} // namespace

int64_t
thread_cpu_ns()
{
#ifdef _WIN32
	// Counted in ticks of some 16 ms: true over a clip, not for one frame.
	FILETIME made, gone, kernel, user;
	return GetThreadTimes(GetCurrentThread(), &made, &gone, &kernel, &user) ? ns_of(kernel, user) : 0;
#else
	return ns_of(CLOCK_THREAD_CPUTIME_ID);
#endif
}

int64_t
process_cpu_ns()
{
#ifdef _WIN32
	FILETIME made, gone, kernel, user;
	return GetProcessTimes(GetCurrentProcess(), &made, &gone, &kernel, &user) ? ns_of(kernel, user) : 0;
#else
	return ns_of(CLOCK_PROCESS_CPUTIME_ID);
#endif
}

// ---------------------------------------------------------------------------

ReadyPicture::ReadyPicture(uint32_t width, uint32_t height)
{
	pitch = ((size_t)width + 63) & ~(size_t)63;
	const size_t rows = ((size_t)height + 31) & ~(size_t)31;
	size = pitch * rows * 3 / 2;
	memory_.reset(new uint8_t[size + 128]); // not set to anything; some readers look a little past the end
	y = memory_.get() + (64 - (uintptr_t)memory_.get() % 64) % 64;
	uv = y + pitch * rows;
}

// ---------------------------------------------------------------------------

Bands::Bands(uint32_t threads)
{
	for (uint32_t i = 1; i < threads; i++) {
		workers_.emplace_back(&Bands::work, this);
	}
}

Bands::~Bands()
{
	{
		std::lock_guard<std::mutex> lk(m_);
		quit_ = true;
	}
	wake_.notify_all();
	for (std::thread &t : workers_) {
		t.join();
	}
}

void
Bands::take_pieces(const std::function<void(uint32_t)> &piece, uint32_t pieces)
{
	const int64_t t0 = thread_cpu_ns();
	for (uint32_t i; (i = next_.fetch_add(1)) < pieces;) {
		piece(i);
	}
	cpu_ns_ += thread_cpu_ns() - t0;
}

void
Bands::work()
{
#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); // as the encoding thread
#endif
	uint64_t seen = 0;
	std::unique_lock<std::mutex> lk(m_);
	for (;;) {
		wake_.wait(lk, [&] { return quit_ || (piece_ != nullptr && turn_ != seen); });
		if (quit_) {
			return;
		}
		seen = turn_;
		const std::function<void(uint32_t)> *const piece = piece_;
		const uint32_t pieces = pieces_;
		inside_++;
		lk.unlock();
		take_pieces(*piece, pieces);
		lk.lock();
		if (--inside_ == 0) {
			done_.notify_one();
		}
	}
}

void
Bands::run(uint32_t pieces, const std::function<void(uint32_t)> &piece)
{
	if (workers_.empty() || pieces < 2) {
		next_ = 0;
		take_pieces(piece, pieces);
		return;
	}
	{
		std::lock_guard<std::mutex> lk(m_); // nobody is inside: the last run() waited for that
		next_ = 0;
		piece_ = &piece;
		pieces_ = pieces;
		turn_++;
	}
	wake_.notify_all();
	take_pieces(piece, pieces);
	std::unique_lock<std::mutex> lk(m_);
	piece_ = nullptr; // whoever wakes up now is too late
	done_.wait(lk, [&] { return inside_ == 0; });
}

uint32_t
prepare_threads()
{
	const uint32_t cores = std::thread::hardware_concurrency(); // 0: not known
	return cores == 1 ? 1 : std::min(4u, std::max(2u, cores / 4));
}

// ---------------------------------------------------------------------------

bool
can_prepare(const VideoFrame &f, uint32_t width, uint32_t height)
{
	return f.y != nullptr && f.uv != nullptr && f.y_pitch >= width && f.uv_pitch >= width &&
	       (f.half_sbs_rows == 0 || ((f.half_sbs_rows / 2) & ~1u) == height);
}

void
prepare(const VideoFrame &f, ColorSpace from, uint32_t width, uint32_t height, Bands *bands, ReadyPicture *out)
{
	const Nv12Matrix m = matrix_to_bt709(from);
	const bool convert = from != ColorSpace::Bt709Limited;
	const uint32_t pairs = height / 2, rows = f.half_sbs_rows;
	bands->run((pairs + kPairs - 1) / kPairs, [&](uint32_t piece) {
		std::vector<uint8_t> halved(rows != 0 && convert ? (size_t)width * 3 : 0); // two of luma, one of chroma
		for (uint32_t r = piece * kPairs, end = std::min(pairs, r + kPairs); r < end; r++) {
			uint8_t *const oy[2] = {out->y + 2 * r * out->pitch, out->y + (2 * r + 1) * out->pitch};
			uint8_t *const oc = out->uv + r * out->pitch;
			if (rows == 0) {
				const uint8_t *const y[2] = {f.y + 2 * r * f.y_pitch, f.y + (2 * r + 1) * f.y_pitch};
				const uint8_t *const c = f.uv + r * f.uv_pitch;
				if (convert) {
					convert_row_pair(m, y, c, oy, oc, width);
				} else {
					std::memcpy(oy[0], y[0], width);
					std::memcpy(oy[1], y[1], width);
					std::memcpy(oc, c, width);
				}
				continue;
			}
			uint8_t *const h = halved.data();
			uint8_t *const y[2] = {convert ? h : oy[0], convert ? h + width : oy[1]}, *const c = convert ? h + 2 * width : oc;
			halved_row(f.y, f.y_pitch, rows, 2 * r, width, y[0]);
			halved_row(f.y, f.y_pitch, rows, 2 * r + 1, width, y[1]);
			halved_row(f.uv, f.uv_pitch, (rows + 1) / 2, r, width, c);
			if (convert) {
				const uint8_t *const in[2] = {y[0], y[1]};
				convert_row_pair(m, in, c, oy, oc, width);
			}
		}
	});
}

} // namespace desktop
} // namespace dxrcam
