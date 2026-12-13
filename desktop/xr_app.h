// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The desktop app's OpenXR side: instance, the Vulkan device the
 *         runtime makes, a session bound to the app's own window, the rendering
 *         modes and the one swapchain (the atlas every view is a tile of).
 *         Extension wire protocol only (CLAUDE.md rule 1).
 */

#pragma once

#include "vk_util.h"

#include <vulkan/vulkan.h>

#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <openxr/XR_DXR_display_info.h>
#include <openxr/XR_DXR_stereo_comfort.h>

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

constexpr uint32_t kMaxViews = 8;

struct RenderMode
{
	uint32_t index = 0;
	uint32_t views = 2, cols = 2, rows = 1;
	float sx = 1.0f, sy = 1.0f;
	bool hardware_3d = false, requestable = false, tracks = false;
	std::string name;
};

//! Where the 3D panel is, in the system's desktop pixels.
struct PanelInfo
{
	int32_t left = 0, top = 0;
	uint32_t w = 0, h = 0;
	float width_m = 0, height_m = 0;
};

class XrApp
{
public:
	~XrApp();

	//! Instance, system, panel. false: error() is a sentence for the user.
	bool
	init_instance();
	//! Device, session on @p native_window (HWND, or an NSView with a Metal
	//! layer), modes, swapchain. The window must already be where it will be.
	bool
	init_session(void *native_window);
	void
	destroy();

	const std::string &
	error() const
	{
		return error_;
	}
	const PanelInfo &
	panel() const
	{
		return panel_;
	}
	const VkCtx &
	vk() const
	{
		return vk_;
	}
	bool
	has_comfort() const
	{
		return has_comfort_;
	}

	//! Session state, mode changes. Every loop turn.
	void
	poll_events();
	bool
	running() const
	{
		return running_;
	}
	//! The runtime asks the app to quit, or the session is lost.
	bool
	exit_requested() const
	{
		return exit_;
	}

	const RenderMode &
	mode() const;
	//! Ask for the 3D mode (index 1) or the 2D mode (index 0); the mode in force
	//! changes when the runtime says so.
	bool
	request_3d(bool on);
	bool
	in_3d() const
	{
		return mode().views >= 2;
	}

	struct Frame
	{
		XrTime display_time = 0;
		bool render = false; //!< views and the image are there to draw
		uint32_t located = 0;
		XrView views[kMaxViews];
		bool viewer_tracked = false;
		XrStereoComfortDXR comfort;
		VkImage image = VK_NULL_HANDLE;
		uint32_t tile_w = 0, tile_h = 0, cols = 1, rows = 1;
		uint32_t submit = 1; //!< views with a tile of their own (at most 2: a pair has two)
	};
	//! xrWaitFrame, xrBeginFrame, the views, the swapchain image. false: no frame
	//! was begun (nothing to end).
	bool
	begin_frame(uint32_t window_w, uint32_t window_h, Frame *f);
	//! @p drawn: the image holds this frame. Always after a begin_frame() that was true.
	void
	end_frame(const Frame &f, bool drawn);

	VkFormat
	format() const
	{
		return format_;
	}
	bool
	mutable_format() const
	{
		return mutable_format_;
	}
	uint32_t
	atlas_w() const
	{
		return atlas_w_;
	}
	uint32_t
	atlas_h() const
	{
		return atlas_h_;
	}

private:
	bool
	fail(const char *what, int code);
	bool
	create_device();
	void
	enumerate_modes();
	bool
	create_swapchain();

	std::string error_;
	XrInstance instance_ = XR_NULL_HANDLE;
	XrSystemId system_ = XR_NULL_SYSTEM_ID;
	XrSession session_ = XR_NULL_HANDLE;
	XrSpace space_ = XR_NULL_HANDLE;
	XrSwapchain swapchain_ = XR_NULL_HANDLE;
	XrViewConfigurationType view_config_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	uint32_t max_views_ = 2;
	bool has_display_info_ = false, has_binding_ = false, has_comfort_ = false;
	uint32_t display_info_spec_ = 0;
	PanelInfo panel_;
	uint32_t worst_w_ = 0, worst_h_ = 0;
	VkInstance vk_instance_ = VK_NULL_HANDLE;
	VkCtx vk_;
	PFN_xrEnumerateDisplayRenderingModesDXR enum_modes_ = nullptr;
	PFN_xrRequestDisplayRenderingModeDXR request_mode_ = nullptr;
	std::vector<RenderMode> modes_;
	uint32_t mode_ = 0;
	VkFormat format_ = VK_FORMAT_UNDEFINED;
	bool mutable_format_ = false;
	uint32_t atlas_w_ = 0, atlas_h_ = 0;
	std::vector<XrSwapchainImageVulkanKHR> images_;
	XrSessionState state_ = XR_SESSION_STATE_UNKNOWN;
	bool running_ = false, exit_ = false;
	uint32_t frame_failures_ = 0;
	uint32_t image_index_ = 0;
	bool image_held_ = false;
};

} // namespace dxrcam
