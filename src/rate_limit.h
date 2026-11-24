// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A rate limit that never loses the last value (trailing edge): a
 *         slider drag sends at most one value per interval, and the value it
 *         stopped on always goes out. Pure; host-tested.
 */

#pragma once

namespace dxrcam {

class TrailingLimiter
{
public:
	explicit TrailingLimiter(double interval_s) : interval_(interval_s) {}

	//! A new value at time @p t. True: send it now. False: it is held, and
	//! due() will say when to send it. @p final (the drag ended) sends now.
	bool
	offer(double t, bool final)
	{
		if (final || t - last_ >= interval_) {
			last_ = t;
			pending_ = false;
			return true;
		}
		pending_ = true;
		return false;
	}

	//! Poll (every frame): true = send the held value now.
	bool
	due(double t)
	{
		if (pending_ && t - last_ >= interval_) {
			last_ = t;
			pending_ = false;
			return true;
		}
		return false;
	}

	bool
	pending() const
	{
		return pending_;
	}

private:
	double interval_;
	double last_ = -1e9;
	bool pending_ = false;
};

} // namespace dxrcam
