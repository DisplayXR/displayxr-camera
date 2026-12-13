// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The desktop app's OpenXR side, see xr_app.h.
 */

#include "xr_app.h"

#include "log.h"
#include "screen_layout.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <openxr/XR_DXR_win32_window_binding.h>
#define DXRCAM_BINDING_EXT XR_DXR_WIN32_WINDOW_BINDING_EXTENSION_NAME
#elif defined(__APPLE__)
#include <openxr/XR_DXR_cocoa_window_binding.h>
#define DXRCAM_BINDING_EXT XR_DXR_COCOA_WINDOW_BINDING_EXTENSION_NAME
#else
// Linux: XR_DXR_wayland_surface_binding / XR_DXR_xlib_window_binding are the
// next step; until then the runtime makes its own window.
#define DXRCAM_BINDING_EXT ""
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace dxrcam {

namespace {

// display_info v27 / v28, newer than the vendored header (v26): an older runtime
// never sends the event and leaves the struct as it was.
#ifndef XR_TYPE_EVENT_DATA_RENDERING_MODE_TABLE_CHANGED_DXR
#define XR_TYPE_EVENT_DATA_RENDERING_MODE_TABLE_CHANGED_DXR ((XrStructureType)1004999451)
#endif
#ifndef XR_TYPE_DISPLAY_RENDERING_WORST_CASE_DXR
#define XR_TYPE_DISPLAY_RENDERING_WORST_CASE_DXR ((XrStructureType)1004999452)
struct XrDisplayRenderingWorstCaseDXR
{
	XrStructureType type;
	void *next;
	uint32_t maxAtlasWidthPixels, maxAtlasHeightPixels;
	uint32_t maxViewWidthPixels, maxViewHeightPixels;
	uint32_t maxViewCount;
};
#endif

//! Every located view is submitted; one the active mode does not show repeats
//! view 0's picture under its own pose and fov (the name is displayxr-common's).
void
DxrAliasInactiveViews(XrCompositionLayerProjectionView *pv, const XrView *views, uint32_t located, uint32_t active)
{
	for (uint32_t i = active; i < located; i++) {
		pv[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
		pv[i].pose = views[i].pose;
		pv[i].fov = views[i].fov;
		pv[i].subImage = pv[0].subImage;
	}
}

template <typename F>
bool
load(XrInstance i, const char *name, F *fn)
{
	return XR_SUCCEEDED(xrGetInstanceProcAddr(i, name, (PFN_xrVoidFunction *)fn)) && *fn != nullptr;
}

} // namespace

XrApp::~XrApp()
{
	destroy();
}

bool
XrApp::fail(const char *what, int code)
{
	char b[200];
	std::snprintf(b, sizeof(b), "The DisplayXR runtime refused %s (%d).", what, code);
	error_ = b;
	LOGE("%s", b);
	return false;
}

bool
XrApp::init_instance()
{
	uint32_t n = 0;
	std::vector<XrExtensionProperties> props;
	if (XR_FAILED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr)) || n == 0) {
		error_ = "No DisplayXR runtime was found. Install DisplayXR, then start DXR Camera again.";
		LOGE("%s", error_.c_str());
		return false;
	}
	props.resize(n, {XR_TYPE_EXTENSION_PROPERTIES});
	xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data());
	bool vulkan = false;
	for (const XrExtensionProperties &p : props) {
		const std::string e = p.extensionName;
		if (e == XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME) {
			vulkan = true;
		} else if (e == XR_DXR_DISPLAY_INFO_EXTENSION_NAME) {
			has_display_info_ = true;
			display_info_spec_ = p.extensionVersion;
		} else if (e == XR_DXR_STEREO_COMFORT_EXTENSION_NAME) {
			has_comfort_ = true;
		} else if (e == DXRCAM_BINDING_EXT) {
			has_binding_ = true;
		}
	}
	LOGW("runtime extensions: vulkan_enable2=%d display_info=%d (spec %u) window_binding=%d stereo_comfort=%d", vulkan,
	     has_display_info_, display_info_spec_, has_binding_, has_comfort_);
	if (!vulkan || !has_display_info_) {
		error_ = "The active OpenXR runtime is not DisplayXR. Make DisplayXR the active runtime, then start DXR Camera "
		         "again.";
		LOGE("%s", error_.c_str());
		return false;
	}
	std::vector<const char *> exts = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_DXR_DISPLAY_INFO_EXTENSION_NAME};
	if (has_binding_) {
		exts.push_back(DXRCAM_BINDING_EXT);
	}
	if (has_comfort_) {
		exts.push_back(XR_DXR_STEREO_COMFORT_EXTENSION_NAME);
	}
	XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
	std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "DXR Camera");
	ci.applicationInfo.applicationVersion = 1;
	std::snprintf(ci.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "displayxr-camera");
	ci.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
	ci.enabledExtensionCount = (uint32_t)exts.size();
	ci.enabledExtensionNames = exts.data();
	XrResult r = xrCreateInstance(&ci, &instance_);
	if (XR_FAILED(r)) {
		return fail("to start", (int)r);
	}
	XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
	xrGetInstanceProperties(instance_, &ip);
	LOGW("runtime \"%s\" %u.%u.%u", ip.runtimeName, (unsigned)XR_VERSION_MAJOR(ip.runtimeVersion),
	     (unsigned)XR_VERSION_MINOR(ip.runtimeVersion), (unsigned)XR_VERSION_PATCH(ip.runtimeVersion));

	XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO};
	sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	r = xrGetSystem(instance_, &sgi, &system_);
	if (XR_FAILED(r)) {
		return fail("a display", (int)r);
	}
	// The multiview configuration reports every mode's views; PRIMARY_STEREO on a
	// runtime that does not list it.
	XrViewConfigurationType types[16];
	uint32_t tn = 0;
	if (XR_SUCCEEDED(xrEnumerateViewConfigurations(instance_, system_, 16, &tn, types))) {
		for (uint32_t i = 0; i < tn; i++) {
			if (types[i] == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MULTIVIEW_DXR) {
				view_config_ = types[i];
			}
		}
	}
	uint32_t vc = 0;
	if (XR_SUCCEEDED(xrEnumerateViewConfigurationViews(instance_, system_, view_config_, 0, &vc, nullptr)) && vc > 0) {
		max_views_ = std::min(vc, kMaxViews);
	}

	XrDisplayRenderingWorstCaseDXR worst = {};
	worst.type = XR_TYPE_DISPLAY_RENDERING_WORST_CASE_DXR;
	XrDisplayDesktopPositionDXR pos = {};
	pos.type = XR_TYPE_DISPLAY_DESKTOP_POSITION_DXR;
	pos.next = &worst;
	XrDisplayInfoDXR di = {};
	di.type = XR_TYPE_DISPLAY_INFO_DXR;
	di.next = &pos;
	XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};
	sp.next = &di;
	if (XR_SUCCEEDED(xrGetSystemProperties(instance_, system_, &sp))) {
		panel_.left = pos.left;
		panel_.top = pos.top;
		panel_.w = di.displayPixelWidth;
		panel_.h = di.displayPixelHeight;
		panel_.width_m = di.displaySizeMeters.width;
		panel_.height_m = di.displaySizeMeters.height;
		worst_w_ = worst.maxAtlasWidthPixels;
		worst_h_ = worst.maxAtlasHeightPixels;
	}
	LOGW("3D panel %ux%u px, %.3fx%.3f m at desktop (%d, %d); at most %u views; worst-case atlas %ux%u", panel_.w,
	     panel_.h, panel_.width_m, panel_.height_m, panel_.left, panel_.top, max_views_, worst_w_, worst_h_);
	return true;
}

bool
XrApp::create_device()
{
#ifdef _WIN32
	// Delay-loaded (CMakeLists.txt): say what is missing instead of failing at the first call.
	if (LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) == nullptr) {
		error_ = "This PC's graphics driver has no Vulkan. Install the latest graphics driver, then start DXR Camera "
		         "again.";
		return false;
	}
#endif
	PFN_xrGetVulkanGraphicsRequirements2KHR get_req = nullptr;
	PFN_xrCreateVulkanInstanceKHR create_instance = nullptr;
	PFN_xrGetVulkanGraphicsDevice2KHR get_device = nullptr;
	PFN_xrCreateVulkanDeviceKHR create_dev = nullptr;
	if (!load(instance_, "xrGetVulkanGraphicsRequirements2KHR", &get_req) ||
	    !load(instance_, "xrCreateVulkanInstanceKHR", &create_instance) ||
	    !load(instance_, "xrGetVulkanGraphicsDevice2KHR", &get_device) ||
	    !load(instance_, "xrCreateVulkanDeviceKHR", &create_dev)) {
		return fail("Vulkan", 0);
	}
	XrGraphicsRequirementsVulkan2KHR req = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
	XrResult r = get_req(instance_, system_, &req);
	if (XR_FAILED(r)) {
		return fail("Vulkan", (int)r);
	}
	VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.pApplicationName = "DXR Camera";
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ici.pApplicationInfo = &app;
	std::vector<const char *> iexts;
#if defined(__APPLE__)
	// MoltenVK is a portability driver: the loader lists it only on request.
	uint32_t en = 0;
	vkEnumerateInstanceExtensionProperties(nullptr, &en, nullptr);
	std::vector<VkExtensionProperties> have(en);
	vkEnumerateInstanceExtensionProperties(nullptr, &en, have.data());
	for (const VkExtensionProperties &e : have) {
		if (std::strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
			iexts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
			ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
		}
	}
#endif
	ici.enabledExtensionCount = (uint32_t)iexts.size();
	ici.ppEnabledExtensionNames = iexts.data();
	XrVulkanInstanceCreateInfoKHR xi = {XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
	xi.systemId = system_;
	xi.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
	xi.vulkanCreateInfo = &ici;
	VkResult vr = VK_SUCCESS;
	r = create_instance(instance_, &xi, &vk_instance_, &vr);
	if (XR_FAILED(r) || vr != VK_SUCCESS) {
		return fail("a Vulkan instance", XR_FAILED(r) ? (int)r : (int)vr);
	}
	XrVulkanGraphicsDeviceGetInfoKHR gd = {XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
	gd.systemId = system_;
	gd.vulkanInstance = vk_instance_;
	r = get_device(instance_, &gd, &vk_.phys);
	if (XR_FAILED(r)) {
		return fail("a graphics device", (int)r);
	}
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(vk_.phys, &qn, nullptr);
	std::vector<VkQueueFamilyProperties> qf(qn);
	vkGetPhysicalDeviceQueueFamilyProperties(vk_.phys, &qn, qf.data());
	vk_.queue_family = UINT32_MAX;
	for (uint32_t i = 0; i < qn && vk_.queue_family == UINT32_MAX; i++) {
		if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
			vk_.queue_family = i;
		}
	}
	if (vk_.queue_family == UINT32_MAX) {
		return fail("a graphics queue", 0);
	}
	// The runtime adds the extensions and features it needs itself.
	std::vector<const char *> dexts;
	uint32_t dn = 0;
	vkEnumerateDeviceExtensionProperties(vk_.phys, nullptr, &dn, nullptr);
	std::vector<VkExtensionProperties> dp(dn);
	vkEnumerateDeviceExtensionProperties(vk_.phys, nullptr, &dn, dp.data());
	for (const VkExtensionProperties &e : dp) {
		if (std::strcmp(e.extensionName, "VK_KHR_portability_subset") == 0) {
			dexts.push_back("VK_KHR_portability_subset");
		}
	}
	const float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qci.queueFamilyIndex = vk_.queue_family;
	qci.queueCount = 1;
	qci.pQueuePriorities = &prio;
	VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	dci.enabledExtensionCount = (uint32_t)dexts.size();
	dci.ppEnabledExtensionNames = dexts.data();
	XrVulkanDeviceCreateInfoKHR xd = {XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
	xd.systemId = system_;
	xd.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
	xd.vulkanPhysicalDevice = vk_.phys;
	xd.vulkanCreateInfo = &dci;
	r = create_dev(instance_, &xd, &vk_.device, &vr);
	if (XR_FAILED(r) || vr != VK_SUCCESS) {
		return fail("a Vulkan device", XR_FAILED(r) ? (int)r : (int)vr);
	}
	vkGetDeviceQueue(vk_.device, vk_.queue_family, 0, &vk_.queue);
	VkPhysicalDeviceProperties pp;
	vkGetPhysicalDeviceProperties(vk_.phys, &pp);
	LOGW("vulkan: %s", pp.deviceName);
	return true;
}

bool
XrApp::init_session(void *native_window)
{
	if (!create_device()) {
		return false;
	}
	XrGraphicsBindingVulkan2KHR gb = {XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
	gb.instance = vk_instance_;
	gb.physicalDevice = vk_.phys;
	gb.device = vk_.device;
	gb.queueFamilyIndex = vk_.queue_family;
	gb.queueIndex = 0;
#if defined(_WIN32)
	XrWin32WindowBindingCreateInfoDXR wb = {};
	wb.type = XR_TYPE_WIN32_WINDOW_BINDING_CREATE_INFO_DXR;
	wb.windowHandle = native_window;
#elif defined(__APPLE__)
	XrCocoaWindowBindingCreateInfoDXR wb = {};
	wb.type = XR_TYPE_COCOA_WINDOW_BINDING_CREATE_INFO_DXR;
	wb.viewHandle = native_window;
#endif
#if defined(_WIN32) || defined(__APPLE__)
	if (has_binding_ && native_window != nullptr) {
		gb.next = &wb;
	}
#else
	(void)native_window;
#endif
	XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO};
	sci.next = &gb;
	sci.systemId = system_;
	XrResult r = xrCreateSession(instance_, &sci, &session_);
	if (XR_FAILED(r)) {
		return fail("a session", (int)r);
	}
	XrReferenceSpaceCreateInfo rs = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	rs.poseInReferenceSpace.orientation.w = 1.0f;
	r = xrCreateReferenceSpace(session_, &rs, &space_);
	if (XR_FAILED(r)) {
		return fail("a reference space", (int)r);
	}
	load(instance_, "xrEnumerateDisplayRenderingModesDXR", &enum_modes_);
	load(instance_, "xrRequestDisplayRenderingModeDXR", &request_mode_);
	enumerate_modes();
	return create_swapchain();
}

void
XrApp::enumerate_modes()
{
	uint32_t n = 0;
	if (enum_modes_ == nullptr || XR_FAILED(enum_modes_(session_, 0, &n, nullptr)) || n == 0) {
		return;
	}
	std::vector<XrDisplayRenderingModeInfoDXR> m(n);
	std::vector<XrDisplayRenderingModeTrackingInfoDXR> t(n);
	for (uint32_t i = 0; i < n; i++) {
		t[i] = {};
		t[i].type = XR_TYPE_DISPLAY_RENDERING_MODE_TRACKING_INFO_DXR;
		m[i] = {};
		m[i].type = XR_TYPE_DISPLAY_RENDERING_MODE_INFO_DXR;
		m[i].next = &t[i];
	}
	if (XR_FAILED(enum_modes_(session_, n, &n, m.data()))) {
		return;
	}
	modes_.clear();
	for (uint32_t i = 0; i < n && i < m.size(); i++) {
		RenderMode r;
		r.index = m[i].modeIndex;
		r.views = std::max(1u, m[i].viewCount);
		r.cols = std::max(1u, m[i].tileColumns);
		r.rows = std::max(1u, m[i].tileRows);
		r.sx = m[i].viewScaleX > 0 ? m[i].viewScaleX : 1.0f;
		r.sy = m[i].viewScaleY > 0 ? m[i].viewScaleY : 1.0f;
		r.hardware_3d = m[i].hardwareDisplay3D == XR_TRUE;
		r.requestable = m[i].isRequestable == XR_TRUE;
		r.tracks = t[i].hasTracking == XR_TRUE;
		r.name = m[i].modeName;
		if (m[i].isActive == XR_TRUE) {
			mode_ = r.index;
		}
		LOGW("mode [%u] %s: %u views, %ux%u tiles, scale %.2fx%.2f, 3D hardware %d, tracking %d, requestable %d%s",
		     r.index, r.name.c_str(), r.views, r.cols, r.rows, r.sx, r.sy, r.hardware_3d, r.tracks, r.requestable,
		     m[i].isActive == XR_TRUE ? " (active)" : "");
		modes_.push_back(r);
	}
}

bool
XrApp::create_swapchain()
{
	uint32_t fc = 0;
	xrEnumerateSwapchainFormats(session_, 0, &fc, nullptr);
	std::vector<int64_t> formats(fc);
	xrEnumerateSwapchainFormats(session_, fc, &fc, formats.data());
	// _SRGB first: what the shaders write is meant for the display as it is.
	for (VkFormat p : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
		if (format_ == VK_FORMAT_UNDEFINED && std::find(formats.begin(), formats.end(), (int64_t)p) != formats.end()) {
			format_ = p;
		}
	}
	if (format_ == VK_FORMAT_UNDEFINED) {
		return fail("a picture format", 0);
	}
	// Once, for the largest any mode can ask for; never again (a mode or window
	// change only moves the tiles inside it).
	std::vector<ModeGrid> grids;
	for (const RenderMode &m : modes_) {
		grids.push_back(ModeGrid{m.cols, m.rows, m.sx, m.sy});
	}
	const Extent e = atlas_extent(grids, std::max(panel_.w, panel_.h), std::min(panel_.w, panel_.h),
	                              panel_.h > panel_.w ? kClassPortrait : kClassLandscape);
	atlas_w_ = std::max(e.w, worst_w_);
	atlas_h_ = std::max(e.h, worst_h_);
	XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
	ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
	ci.format = format_;
	ci.sampleCount = 1;
	ci.width = atlas_w_;
	ci.height = atlas_h_;
	ci.faceCount = ci.arraySize = ci.mipCount = 1;
	XrResult r = xrCreateSwapchain(session_, &ci, &swapchain_);
	mutable_format_ = XR_SUCCEEDED(r);
	if (XR_FAILED(r)) {
		LOGW("xrCreateSwapchain with MUTABLE_FORMAT -> %d; again without (the UI is drawn in the picture's pass)", (int)r);
		ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
		r = xrCreateSwapchain(session_, &ci, &swapchain_);
	}
	if (XR_FAILED(r)) {
		return fail("a swapchain", (int)r);
	}
	uint32_t n = 0;
	xrEnumerateSwapchainImages(swapchain_, 0, &n, nullptr);
	images_.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
	r = xrEnumerateSwapchainImages(swapchain_, n, &n, (XrSwapchainImageBaseHeader *)images_.data());
	if (XR_FAILED(r) || images_.empty()) {
		return fail("the swapchain's images", (int)r);
	}
	LOGW("swapchain %ux%u, format %d, %u images", atlas_w_, atlas_h_, (int)format_, n);
	return true;
}

const RenderMode &
XrApp::mode() const
{
	static const RenderMode kDefault;
	for (const RenderMode &m : modes_) {
		if (m.index == mode_) {
			return m;
		}
	}
	return kDefault;
}

bool
XrApp::request_3d(bool on)
{
	// Two modes by position: 0 is 2D, 1 is the display's 3D. (An older runtime
	// with more: 1 is still its first 3D mode.)
	const uint32_t want = on ? 1 : 0;
	for (const RenderMode &m : modes_) {
		if (m.index == want && m.requestable && request_mode_ != nullptr) {
			const XrResult r = request_mode_(session_, want);
			LOGW("asked for rendering mode %u (%s) -> %d", want, m.name.c_str(), (int)r);
			return XR_SUCCEEDED(r);
		}
	}
	LOGW("rendering mode %u cannot be asked for", want);
	return false;
}

void
XrApp::poll_events()
{
	for (;;) {
		XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};
		const XrResult pr = xrPollEvent(instance_, &ev);
		if (pr == XR_EVENT_UNAVAILABLE) {
			return;
		}
		if (pr != XR_SUCCESS) {
			LOGE("xrPollEvent -> %d: the runtime is gone", (int)pr);
			error_ = "The connection to the DisplayXR runtime was lost.";
			exit_ = true;
			return;
		}
		switch ((int)ev.type) {
		case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
			state_ = ((const XrEventDataSessionStateChanged *)&ev)->state;
			LOGW("session state -> %d", (int)state_);
			if (state_ == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
				bi.primaryViewConfigurationType = view_config_;
				running_ = XR_SUCCEEDED(xrBeginSession(session_, &bi));
			} else if (state_ == XR_SESSION_STATE_STOPPING) {
				running_ = false;
				xrEndSession(session_);
			} else if (state_ == XR_SESSION_STATE_EXITING || state_ == XR_SESSION_STATE_LOSS_PENDING) {
				running_ = false;
				exit_ = true;
				if (state_ == XR_SESSION_STATE_LOSS_PENDING) {
					error_ = "The connection to the DisplayXR runtime was lost.";
				}
			}
			break;
		}
		case XR_TYPE_EVENT_DATA_RENDERING_MODE_CHANGED_DXR: {
			mode_ = ((const XrEventDataRenderingModeChangedDXR *)&ev)->currentModeIndex;
			const uint32_t now = mode_;
			enumerate_modes(); // a mode's shape can change with the display
			mode_ = now;
			LOGW("rendering mode -> %u (%s)", mode_, mode().name.c_str());
			break;
		}
		case (int)XR_TYPE_EVENT_DATA_RENDERING_MODE_TABLE_CHANGED_DXR:
			enumerate_modes();
			break;
		case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
			error_ = "The connection to the DisplayXR runtime was lost.";
			running_ = false;
			exit_ = true;
			break;
		default: break;
		}
	}
}

bool
XrApp::begin_frame(uint32_t window_w, uint32_t window_h, Frame *f)
{
	*f = Frame();
	XrFrameState fs = {XR_TYPE_FRAME_STATE};
	XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO};
	XrResult r = xrWaitFrame(session_, &wi, &fs);
	if (XR_SUCCEEDED(r)) {
		XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
		r = xrBeginFrame(session_, &bi);
	}
	if (XR_FAILED(r)) {
		if (r == XR_ERROR_SESSION_LOST || r == XR_ERROR_INSTANCE_LOST) {
			LOGE("the session was lost (%d)", (int)r);
			error_ = "The connection to the DisplayXR runtime was lost.";
			running_ = false;
			exit_ = true;
			return false;
		}
		if (frame_failures_++ == 0) {
			LOGW("xrWaitFrame / xrBeginFrame -> %d: backing off", (int)r);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(std::min(500u, 10u << std::min(frame_failures_, 6u))));
		return false;
	}
	frame_failures_ = 0;
	f->display_time = fs.predictedDisplayTime;
	f->comfort = {};
	f->comfort.type = XR_TYPE_STEREO_COMFORT_DXR;
	if (!fs.shouldRender) {
		return true;
	}
	XrViewState vs = {XR_TYPE_VIEW_STATE};
	XrViewEyeTrackingStateDXR eyes = {};
	eyes.type = XR_TYPE_VIEW_EYE_TRACKING_STATE_DXR;
	vs.next = &eyes;
	if (has_comfort_) {
		f->comfort.next = nullptr;
		eyes.next = &f->comfort;
	}
	XrViewLocateInfo li = {XR_TYPE_VIEW_LOCATE_INFO};
	li.viewConfigurationType = view_config_;
	li.displayTime = fs.predictedDisplayTime;
	li.space = space_;
	for (XrView &v : f->views) {
		v = {XR_TYPE_VIEW};
	}
	if (XR_FAILED(xrLocateViews(session_, &li, &vs, max_views_, &f->located, f->views)) || f->located == 0) {
		return true;
	}
	f->comfort.next = nullptr;
	const RenderMode &m = mode();
	f->viewer_tracked = eyes.isTracking == XR_TRUE;
	f->submit = std::min(std::min(m.views, 2u), f->located);
	f->cols = m.cols;
	f->rows = m.rows;
	// A view is the window times the mode's scale, inside the atlas.
	f->tile_w = std::min((uint32_t)((float)window_w * m.sx + 0.5f), atlas_w_ / m.cols);
	f->tile_h = std::min((uint32_t)((float)window_h * m.sy + 0.5f), atlas_h_ / m.rows);
	if (f->tile_w == 0 || f->tile_h == 0) {
		return true; // minimised
	}
	XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
	if (XR_FAILED(xrAcquireSwapchainImage(swapchain_, &ai, &image_index_))) {
		return true;
	}
	image_held_ = true;
	XrSwapchainImageWaitInfo wt = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
	wt.timeout = XR_INFINITE_DURATION;
	if (XR_FAILED(xrWaitSwapchainImage(swapchain_, &wt))) {
		return true;
	}
	f->image = images_[image_index_].image;
	f->render = true;
	return true;
}

void
XrApp::end_frame(const Frame &f, bool drawn)
{
	if (image_held_) {
		image_held_ = false;
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		drawn = XR_SUCCEEDED(xrReleaseSwapchainImage(swapchain_, &ri)) && drawn;
	}
	XrCompositionLayerProjectionView pv[kMaxViews];
	for (uint32_t i = 0; i < f.submit; i++) {
		pv[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
		pv[i].pose = f.views[i].pose;
		pv[i].fov = f.views[i].fov;
		pv[i].subImage.swapchain = swapchain_;
		pv[i].subImage.imageRect.offset = {(int32_t)((i % f.cols) * f.tile_w), (int32_t)((i / f.cols) * f.tile_h)};
		pv[i].subImage.imageRect.extent = {(int32_t)f.tile_w, (int32_t)f.tile_h};
	}
	DxrAliasInactiveViews(pv, f.views, f.located, f.submit);
	XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	layer.space = space_;
	layer.viewCount = f.located;
	layer.views = pv;
	const XrCompositionLayerBaseHeader *layers[1] = {(const XrCompositionLayerBaseHeader *)&layer};
	XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
	ei.displayTime = f.display_time;
	ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	const bool show = drawn && f.render;
	ei.layerCount = show ? 1 : 0;
	ei.layers = show ? layers : nullptr;
	xrEndFrame(session_, &ei);
}

void
XrApp::destroy()
{
	if (swapchain_ != XR_NULL_HANDLE) {
		xrDestroySwapchain(swapchain_);
		swapchain_ = XR_NULL_HANDLE;
	}
	if (space_ != XR_NULL_HANDLE) {
		xrDestroySpace(space_);
		space_ = XR_NULL_HANDLE;
	}
	if (session_ != XR_NULL_HANDLE) {
		xrDestroySession(session_);
		session_ = XR_NULL_HANDLE;
	}
	if (vk_.device != VK_NULL_HANDLE) {
		vkDestroyDevice(vk_.device, nullptr);
		vk_ = VkCtx();
	}
	if (vk_instance_ != VK_NULL_HANDLE) {
		vkDestroyInstance(vk_instance_, nullptr);
		vk_instance_ = VK_NULL_HANDLE;
	}
	if (instance_ != XR_NULL_HANDLE) {
		xrDestroyInstance(instance_);
		instance_ = XR_NULL_HANDLE;
	}
}

} // namespace dxrcam
