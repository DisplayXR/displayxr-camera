// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Release GPU-visible things (Vulkan objects, decoder images) only once
 *         no frame in flight can use them, without waiting for the device.
 *
 * The render loop waits for a slot's fence before reusing it (begin_frame), so
 * after frames_in_flight + 1 further frame starts every frame that could have
 * recorded a use of an object retired now has completed on the GPU. That is
 * the countdown. vkDeviceWaitIdle is not an option on the render thread: the
 * device and queue are shared with the OpenXR runtime, which submits on them
 * inside xrEndFrame / xrWaitFrame and from its own compositor
 * (XR_KHR_vulkan_enable2: the app must not touch the queue during those calls,
 * and vkDeviceWaitIdle needs every queue of the device externally
 * synchronised). Pure, host-tested; one thread (the render thread).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace dxrcam {

class DeferredRelease
{
public:
	//! Run @p release after @p frames more frame_begun() calls.
	void
	retire(std::function<void()> release, uint32_t frames)
	{
		if (!release) {
			return;
		}
		if (frames == 0) {
			release();
			return;
		}
		items_.push_back({frames, std::move(release)});
	}

	//! A frame started: its slot's fence was waited for.
	void
	frame_begun()
	{
		std::vector<Item> due;
		for (auto it = items_.begin(); it != items_.end();) {
			if (--it->frames == 0) {
				due.push_back(std::move(*it));
				it = items_.erase(it);
			} else {
				++it;
			}
		}
		for (Item &i : due) {
			i.release(); // after the list is consistent (a release may retire more)
		}
	}

	//! The device is idle (teardown): everything now.
	void
	flush()
	{
		std::vector<Item> all;
		all.swap(items_);
		for (Item &i : all) {
			i.release();
		}
	}

	size_t
	pending() const
	{
		return items_.size();
	}

private:
	struct Item
	{
		uint32_t frames;
		std::function<void()> release;
	};
	std::vector<Item> items_;
};

} // namespace dxrcam
