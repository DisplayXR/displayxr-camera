// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The monotonic clock, on every platform the app builds for.
 */

#pragma once

#include <cstdint>

#ifdef _WIN32
#include <chrono>
#else
#include <time.h>
#endif

namespace dxrcam {

//! Nanoseconds on one monotonic clock (CLOCK_MONOTONIC on POSIX, the clock of
//! the runtime's camera timestamps on Android; the steady clock on Windows).
inline int64_t
mono_now_ns()
{
#ifdef _WIN32
	return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
	           std::chrono::steady_clock::now().time_since_epoch())
	    .count();
#else
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
#endif
}

} // namespace dxrcam
