// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  A USB camera through SDL3's camera API, as NV12 (on Windows the
 *         system's camera service decodes an MJPEG-only camera to it).
 *         Adapted from displayxr-demo-mediaplayer's CameraSource.
 *
 * Threads: list() and open() / close() on the main thread; a worker opens the
 * device (so a slow activation never stops a frame), drains SDL's queue to the
 * newest picture and publishes it.
 */

#pragma once

#include "camera_select.h"
#include "desktop_camera.h"

#include <atomic>
#include <cstdio>
#include <thread>

namespace dxrcam {

class UsbCamera : public DesktopCamera
{
public:
	~UsbCamera() override;

	//! The cameras of this computer, denied ones marked; starts SDL's camera part
	//! on first use. @p rescan closes and reopens that part first: SDL's Windows
	//! driver does not notice a camera being plugged in. Not while one is open.
	static std::vector<CameraDevice>
	list(bool rescan);
	//! --camera-list.
	static void
	print_list(FILE *out);

	//! Returns at once; state() says how it goes. Refuses a denied camera,
	//! whatever the caller thinks of it. false: refused, or nothing usable.
	bool
	open(const CameraDevice &device);
	void
	close();
	bool
	is_open() const
	{
		return thread_.joinable();
	}
	uint32_t
	device_id() const
	{
		return id_;
	}
	//! SDL said this camera was removed.
	void
	removed()
	{
		removed_ = true;
	}

private:
	void
	run(uint32_t id, CameraFormat format);

	std::thread thread_;
	std::atomic<bool> quit_{false}, removed_{false};
	uint32_t id_ = 0;
};

} // namespace dxrcam
