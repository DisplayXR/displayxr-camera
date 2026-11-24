// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// DisplayXR Camera, Android: the live 3D viewfinder (stage 2 of docs/DESIGN.md).
//
// One OpenXR instance, on the runtime's SERVICE path (com.displayxr.force_ipc in
// the manifest), does both jobs:
//   - a Vulkan session bound to this activity's own Surface
//     (XR_DXR_android_surface_binding) presents the woven viewfinder;
//   - XR_DXR_stereo_camera on the same instance delivers the rectified pair
//     (src/camera_stream.*). The app never opens a camera.
//
// Per frame: the newest pair is uploaded (src/nv12_pair_source.*), both eyes are
// drawn into their tiles of the swapchain with the frame turned upright, filled
// and centre-cropped, mirrored for a selfie, and shifted by the filtered
// convergence (src/view_math.*, src/preview_renderer.*). A worker thread
// measures convergence ten times a second (src/convergence.*, around the
// runtime's own rule in third_party/dxr_autoconv).
//
// Skeleton adapted from displayxr-runtime test_apps/handle/cube_handle_vk_android
// and displayxr-demo-mediaplayer/android (read, re-typed).

#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_TIMESPEC
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/XR_DXR_android_surface_binding.h>
#include <openxr/XR_DXR_display_info.h>
#include <openxr/XR_DXR_stereo_camera.h>
#include <openxr/XR_DXR_stereo_comfort.h>

#include "camera_stream.h"
#include "convergence.h"
#include "camui_overlay.h"
#include "camui_state.h"
#include "debug_hud.h"
#include "log.h"
#include "nv12_pair_source.h"
#include "preview_renderer.h"
#include "ui_inputs.h"
#include "view_math.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace dxrcam;

namespace {

constexpr uint32_t kMaxViews = 8;
constexpr uint32_t kFramesInFlight = 3;

int64_t
mono_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

std::string
sysprop(const char *name)
{
	char v[PROP_VALUE_MAX] = {0};
	__system_property_get(name, v);
	return v;
}

// ---- OpenXR / Vulkan state (android_main thread) ----
XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
XrSession g_session = XR_NULL_HANDLE;
XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
std::atomic<bool> g_running{false};
std::atomic<bool> g_exit{false};
XrSpace g_space = XR_NULL_HANDLE;
XrViewConfigurationType g_view_config = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
XrVersion g_vk_version = XR_MAKE_VERSION(1, 1, 0);
VkCtx g_vk;
VkInstance g_vk_instance = VK_NULL_HANDLE;

bool g_has_display_info = false;
bool g_has_surface_binding = false;
bool g_has_camera = false;
uint32_t g_camera_spec = 0;
bool g_has_comfort = false;
bool g_has_timespec = false;

PFN_xrSetAndroidSurfaceDXR g_set_surface = nullptr;
PFN_xrSetAndroidWindowGeometryDXR g_set_geometry = nullptr;
PFN_xrEnumerateDisplayRenderingModesDXR g_enum_modes = nullptr;

struct Mode
{
	uint32_t views = 2, cols = 2, rows = 1;
	float sx = 0.5f, sy = 1.0f;
	char name[64] = "Stereo";
};
Mode g_modes[kMaxViews];
uint32_t g_mode_count = 0;
std::atomic<uint32_t> g_mode{0};
uint32_t g_max_views = 2;
uint32_t g_panel_w = 0, g_panel_h = 0;
float g_panel_w_m = 0, g_panel_h_m = 0;

struct Atlas
{
	XrSwapchain sc = XR_NULL_HANDLE;
	uint32_t w = 0, h = 0;
	XrSwapchainImageVulkanKHR images[8] = {};
	uint32_t count = 0;
	VkFormat format = VK_FORMAT_UNDEFINED;
	bool mutable_format = false; //!< created with XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT
};
Atlas g_atlas;

PreviewRenderer g_renderer;
CameraStream g_camera;
Nv12PairSource g_source;
Convergence g_conv;
CamuiOverlay g_cam_ui; //!< the camera UI (src/ui), drawn into both eyes at zero disparity
HostUiState g_host_ui; //!< render thread: the UI choices the host keeps (pro panel, grid, depth plane)
#ifdef DXRCAM_DEBUG_HUD
DebugHud g_hud; //!< debug readout over the UI (build with -PdxrcamDebugHud=1)
#endif
std::atomic<bool> g_reset_input{false};        //!< pause / focus loss: drop any gesture
std::atomic<bool> g_permission_request{false}; //!< the camera card asks the activity to request CAMERA
ConnectionGate g_gate; //!< camera calls that may block vs the frame loop (camera_stream.h)
std::atomic<bool> g_pipeline_ready{false};

// ---- threads ----
// android_main only runs the Android looper (lifecycle + input stay responsive);
// every OpenXR call happens on the render thread (or the camera worker).
std::thread g_render_thread;
std::atomic<bool> g_render_quit{false};
std::mutex g_win_mutex;
std::condition_variable g_win_cv;
ANativeWindow *g_pending_window = nullptr;
uint64_t g_window_seq = 0;     //!< bumped by android_main on INIT/TERM_WINDOW
uint64_t g_window_applied = 0; //!< the render thread has published up to here
struct android_app *g_app = nullptr;

// ---- touch: UI thread -> queue -> render thread (UI first, then intents) ----
std::mutex g_touch_mutex;
std::deque<camui::TouchEvent> g_touch_queue;
std::atomic<uint32_t> g_reticle_serial{0};
std::atomic<bool> g_viewer_tracked{false};
std::mutex g_ui_mutex;
UiInputs g_ui_inputs; //!< the frame's UI state (HUD text reads it)

std::atomic<bool> g_runtime_unavailable{false};
std::atomic<ANativeWindow *> g_window{nullptr};
std::string g_files_dir;

// ---- values from the UI thread ----
std::atomic<int> g_rotation{1};
std::atomic<bool> g_natural_portrait{true};
std::atomic<bool> g_permission{false};
std::atomic<int> g_want_front{-1}; // -1 = not set by an intent
struct WinRect
{
	int32_t x = 0, y = 0, w = 0, h = 0, pw = 0, ph = 0, id = 0;
};
std::mutex g_rect_mutex;
WinRect g_rect;
uint64_t g_rect_seq = 0;

// ---- shared between the render loop, the convergence worker and the HUD ----
std::atomic<uint32_t> g_upright_rot{0};
std::atomic<bool> g_measure_mirror{false};
std::mutex g_view_mutex;
ViewParams g_view_params; //!< the last frame's view parameters (tap aiming)
std::atomic<float> g_render_fps{0};
std::atomic<float> g_applied_conv{0};
std::atomic<bool> g_conv_valid{false};
std::thread g_conv_thread;
std::atomic<bool> g_conv_quit{false};
std::atomic<uint64_t> g_conv_generation{0}; //!< bumps on camera switch: reset the rule

// ============================================================================
// Bring-up
// ============================================================================

bool
init_loader(struct android_app *app)
{
	PFN_xrInitializeLoaderKHR init = nullptr;
	if (XR_FAILED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&init)) ||
	    init == nullptr) {
		return false;
	}
	XrLoaderInitInfoAndroidKHR li = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
	li.applicationVM = app->activity->vm;
	li.applicationContext = app->activity->clazz;
	return XR_SUCCEEDED(init((const XrLoaderInitInfoBaseHeaderKHR *)&li));
}

bool
create_instance(struct android_app *app)
{
	g_runtime_unavailable = false;
	uint32_t n = 0;
	std::vector<XrExtensionProperties> props;
	if (XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr)) && n > 0) {
		props.resize(n, {XR_TYPE_EXTENSION_PROPERTIES});
		xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data());
	}
	for (const auto &p : props) {
		const std::string e = p.extensionName;
		if (e == XR_DXR_DISPLAY_INFO_EXTENSION_NAME) {
			g_has_display_info = true;
		} else if (e == XR_DXR_ANDROID_SURFACE_BINDING_EXTENSION_NAME) {
			g_has_surface_binding = true;
		} else if (e == XR_DXR_STEREO_CAMERA_EXTENSION_NAME) {
			g_has_camera = true;
			g_camera_spec = p.extensionVersion;
		} else if (e == XR_DXR_STEREO_COMFORT_EXTENSION_NAME) {
			g_has_comfort = true;
		} else if (e == XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME) {
			g_has_timespec = true;
		}
	}
	LOGW("runtime extensions: display_info=%d surface_binding=%d stereo_camera=%d (spec %u) stereo_comfort=%d "
	     "convert_timespec=%d",
	     g_has_display_info, g_has_surface_binding, g_has_camera, g_camera_spec, g_has_comfort, g_has_timespec);

	std::vector<const char *> exts = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
	                                  XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
	if (g_has_display_info) {
		exts.push_back(XR_DXR_DISPLAY_INFO_EXTENSION_NAME);
	}
	if (g_has_surface_binding) {
		exts.push_back(XR_DXR_ANDROID_SURFACE_BINDING_EXTENSION_NAME);
	}
	if (g_has_camera) {
		exts.push_back(XR_DXR_STEREO_CAMERA_EXTENSION_NAME);
	}
	if (g_has_comfort) {
		exts.push_back(XR_DXR_STEREO_COMFORT_EXTENSION_NAME);
	}
	if (g_has_timespec) {
		exts.push_back(XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
	}

	XrInstanceCreateInfoAndroidKHR ai = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
	ai.applicationVM = app->activity->vm;
	ai.applicationActivity = app->activity->clazz;
	XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
	ci.next = &ai;
	std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "DisplayXR Camera");
	ci.applicationInfo.applicationVersion = 1;
	std::snprintf(ci.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "displayxr-camera");
	ci.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
	ci.enabledExtensionCount = (uint32_t)exts.size();
	ci.enabledExtensionNames = exts.data();
	XrResult r = XR_ERROR_RUNTIME_UNAVAILABLE;
	for (int i = 0; i < 5 && r == XR_ERROR_RUNTIME_UNAVAILABLE; i++) {
		r = xrCreateInstance(&ci, &g_instance);
		if (r == XR_ERROR_RUNTIME_UNAVAILABLE) {
			usleep(400 * 1000);
		}
	}
	if (XR_FAILED(r)) {
		LOGE("xrCreateInstance -> %d", (int)r);
		g_runtime_unavailable = r == XR_ERROR_RUNTIME_UNAVAILABLE;
		return false;
	}
	XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
	xrGetInstanceProperties(g_instance, &ip);
	LOGW("instance up: runtime \"%s\" %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion),
	     XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion));
	return true;
}

bool
system_and_vulkan()
{
	XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO};
	sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	if (XR_FAILED(xrGetSystem(g_instance, &sgi, &g_system))) {
		sgi.formFactor = XR_FORM_FACTOR_HANDHELD_DISPLAY;
		if (XR_FAILED(xrGetSystem(g_instance, &sgi, &g_system))) {
			LOGE("xrGetSystem failed");
			return false;
		}
	}
	// The DXR multiview configuration reports the device's max view count; fall
	// back to PRIMARY_STEREO on a runtime that does not list it (runtime #1486).
	uint32_t n = 0;
	XrViewConfigurationType types[16];
	if (XR_SUCCEEDED(xrEnumerateViewConfigurations(g_instance, g_system, 16, &n, types))) {
		for (uint32_t i = 0; i < n; i++) {
			if (types[i] == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MULTIVIEW_DXR) {
				g_view_config = types[i];
			}
		}
	}

	PFN_xrGetVulkanGraphicsRequirements2KHR reqs_fn = nullptr;
	xrGetInstanceProcAddr(g_instance, "xrGetVulkanGraphicsRequirements2KHR", (PFN_xrVoidFunction *)&reqs_fn);
	XrGraphicsRequirementsVulkanKHR reqs = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
	if (reqs_fn == nullptr || XR_FAILED(reqs_fn(g_instance, g_system, &reqs))) {
		LOGE("xrGetVulkanGraphicsRequirements2KHR failed");
		return false;
	}
	g_vk_version = reqs.minApiVersionSupported;

	PFN_xrCreateVulkanInstanceKHR create_inst = nullptr;
	PFN_xrGetVulkanGraphicsDevice2KHR get_dev = nullptr;
	PFN_xrCreateVulkanDeviceKHR create_dev = nullptr;
	xrGetInstanceProcAddr(g_instance, "xrCreateVulkanInstanceKHR", (PFN_xrVoidFunction *)&create_inst);
	xrGetInstanceProcAddr(g_instance, "xrGetVulkanGraphicsDevice2KHR", (PFN_xrVoidFunction *)&get_dev);
	xrGetInstanceProcAddr(g_instance, "xrCreateVulkanDeviceKHR", (PFN_xrVoidFunction *)&create_dev);
	if (create_inst == nullptr || get_dev == nullptr || create_dev == nullptr) {
		return false;
	}
	VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.pApplicationName = "DisplayXR Camera";
	app.apiVersion = VK_MAKE_VERSION(XR_VERSION_MAJOR(g_vk_version), XR_VERSION_MINOR(g_vk_version), 0);
	VkInstanceCreateInfo vci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	vci.pApplicationInfo = &app;
	XrVulkanInstanceCreateInfoKHR xci = {XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
	xci.systemId = g_system;
	xci.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
	xci.vulkanCreateInfo = &vci;
	VkResult vr = VK_SUCCESS;
	if (XR_FAILED(create_inst(g_instance, &xci, &g_vk_instance, &vr)) || vr != VK_SUCCESS) {
		LOGE("xrCreateVulkanInstanceKHR failed (%d)", (int)vr);
		return false;
	}
	XrVulkanGraphicsDeviceGetInfoKHR gdi = {XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
	gdi.systemId = g_system;
	gdi.vulkanInstance = g_vk_instance;
	if (XR_FAILED(get_dev(g_instance, &gdi, &g_vk.phys))) {
		return false;
	}
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &qn, nullptr);
	std::vector<VkQueueFamilyProperties> qf(qn);
	vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &qn, qf.data());
	g_vk.queue_family = UINT32_MAX;
	for (uint32_t i = 0; i < qn; i++) {
		if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			g_vk.queue_family = i;
			break;
		}
	}
	if (g_vk.queue_family == UINT32_MAX) {
		return false;
	}
	const float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qci.queueFamilyIndex = g_vk.queue_family;
	qci.queueCount = 1;
	qci.pQueuePriorities = &prio;
	VkPhysicalDeviceFeatures feats = {};
	VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	dci.pEnabledFeatures = &feats;
	XrVulkanDeviceCreateInfoKHR xdi = {XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
	xdi.systemId = g_system;
	xdi.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
	xdi.vulkanPhysicalDevice = g_vk.phys;
	xdi.vulkanCreateInfo = &dci;
	if (XR_FAILED(create_dev(g_instance, &xdi, &g_vk.device, &vr)) || vr != VK_SUCCESS) {
		LOGE("xrCreateVulkanDeviceKHR failed (%d)", (int)vr);
		return false;
	}
	vkGetDeviceQueue(g_vk.device, g_vk.queue_family, 0, &g_vk.queue);
	return true;
}

WinRect
window_rect()
{
	std::lock_guard<std::mutex> lk(g_rect_mutex);
	return g_rect;
}

bool
create_session()
{
	XrGraphicsBindingVulkanKHR gb = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
	gb.instance = g_vk_instance;
	gb.physicalDevice = g_vk.phys;
	gb.device = g_vk.device;
	gb.queueFamilyIndex = g_vk.queue_family;
	gb.queueIndex = 0;
	XrSessionCreateInfo ci = {XR_TYPE_SESSION_CREATE_INFO};
	ci.next = &gb;
	ci.systemId = g_system;
	XrAndroidSurfaceBindingCreateInfoDXR sb = {XR_TYPE_ANDROID_SURFACE_BINDING_CREATE_INFO_DXR};
	if (g_has_surface_binding) {
		const WinRect r = window_rect();
		sb.next = &gb;
		sb.nativeWindow = g_window.load();
		sb.screenOffsetX = r.x;
		sb.screenOffsetY = r.y;
		sb.transparentBackgroundEnabled = XR_FALSE;
		ci.next = &sb;
	}
	XrResult r = xrCreateSession(g_instance, &ci, &g_session);
	if (XR_FAILED(r)) {
		LOGE("xrCreateSession -> %d", (int)r);
		return false;
	}
	LOGW("session created (%s)", g_has_surface_binding ? "bound to the activity's own Surface" : "runtime window");
	if (g_has_surface_binding) {
		xrGetInstanceProcAddr(g_instance, "xrSetAndroidSurfaceDXR", (PFN_xrVoidFunction *)&g_set_surface);
		xrGetInstanceProcAddr(g_instance, "xrSetAndroidWindowGeometryDXR", (PFN_xrVoidFunction *)&g_set_geometry);
	}
	XrReferenceSpaceCreateInfo rs = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	rs.poseInReferenceSpace.orientation.w = 1.0f;
	return XR_SUCCEEDED(xrCreateReferenceSpace(g_session, &rs, &g_space));
}

void
query_display()
{
	uint32_t vc = 0;
	if (XR_SUCCEEDED(xrEnumerateViewConfigurationViews(g_instance, g_system, g_view_config, 0, &vc, nullptr)) &&
	    vc > 0) {
		g_max_views = std::min(vc, kMaxViews);
	}
	if (g_has_display_info) {
		XrDisplayInfoDXR di = {XR_TYPE_DISPLAY_INFO_DXR};
		XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};
		sp.next = &di;
		if (XR_SUCCEEDED(xrGetSystemProperties(g_instance, g_system, &sp))) {
			g_panel_w = di.displayPixelWidth;
			g_panel_h = di.displayPixelHeight;
			g_panel_w_m = di.displaySizeMeters.width;
			g_panel_h_m = di.displaySizeMeters.height;
		}
		xrGetInstanceProcAddr(g_instance, "xrEnumerateDisplayRenderingModesDXR", (PFN_xrVoidFunction *)&g_enum_modes);
	}
	if (g_enum_modes != nullptr) {
		uint32_t mc = 0;
		if (XR_SUCCEEDED(g_enum_modes(g_session, 0, &mc, nullptr)) && mc > 0) {
			mc = std::min(mc, kMaxViews);
			XrDisplayRenderingModeInfoDXR m[kMaxViews];
			for (auto &x : m) {
				x = {XR_TYPE_DISPLAY_RENDERING_MODE_INFO_DXR};
			}
			if (XR_SUCCEEDED(g_enum_modes(g_session, mc, &mc, m))) {
				g_mode_count = mc;
				for (uint32_t i = 0; i < mc; i++) {
					g_modes[i].views = std::max(1u, m[i].viewCount);
					g_modes[i].cols = std::max(1u, m[i].tileColumns);
					g_modes[i].rows = std::max(1u, m[i].tileRows);
					g_modes[i].sx = m[i].viewScaleX > 0 ? m[i].viewScaleX : 1.0f;
					g_modes[i].sy = m[i].viewScaleY > 0 ? m[i].viewScaleY : 1.0f;
					std::snprintf(g_modes[i].name, sizeof(g_modes[i].name), "%s", m[i].modeName);
					if (m[i].isActive) {
						g_mode = m[i].modeIndex;
					}
					LOGW("mode [%u] %s views=%u tiles=%ux%u scale=%.2fx%.2f active=%d", m[i].modeIndex,
					     g_modes[i].name, g_modes[i].views, g_modes[i].cols, g_modes[i].rows, g_modes[i].sx,
					     g_modes[i].sy, (int)m[i].isActive);
				}
			}
		}
	}
	LOGW("display %ux%u px, %.3fx%.3f m; view config %d, max %u views", g_panel_w, g_panel_h, g_panel_w_m,
	     g_panel_h_m, (int)g_view_config, g_max_views);
}

const Mode &
active_mode()
{
	static const Mode kDefault;
	const uint32_t i = g_mode.load();
	return (g_mode_count == 0 || i >= g_mode_count) ? kDefault : g_modes[i];
}

bool
create_swapchain()
{
	uint32_t fc = 0;
	xrEnumerateSwapchainFormats(g_session, 0, &fc, nullptr);
	std::vector<int64_t> formats(fc);
	xrEnumerateSwapchainFormats(g_session, fc, &fc, formats.data());
	// An honest 8-bit _SRGB format first (runtime #1623 / ADR-021): the shaders
	// decode their display-referred output and the attachment re-encodes it.
	const int64_t pref[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM,
	                        VK_FORMAT_R8G8B8A8_UNORM};
	for (int64_t p : pref) {
		if (g_atlas.format == VK_FORMAT_UNDEFINED && std::find(formats.begin(), formats.end(), p) != formats.end()) {
			g_atlas.format = (VkFormat)p;
		}
	}
	if (g_atlas.format == VK_FORMAT_UNDEFINED) {
		LOGE("no 8-bit RGBA swapchain format");
		return false;
	}
	// Landscape only: the atlas holds every mode's tile grid at the panel's
	// landscape size (long x short).
	uint32_t big = std::max(g_panel_w, g_panel_h), small = std::min(g_panel_w, g_panel_h);
	if (big == 0) {
		big = 2560;
		small = 1600;
	}
	uint32_t aw = big, ah = small;
	for (uint32_t i = 0; i < g_mode_count; i++) {
		aw = std::max(aw, (uint32_t)(g_modes[i].cols * g_modes[i].sx * big));
		ah = std::max(ah, (uint32_t)(g_modes[i].rows * g_modes[i].sy * small));
	}
	XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
	// MUTABLE_FORMAT: an _SRGB swapchain can then be drawn through a UNORM view
	// (the UI blends in the encoded space; overlay.h). TRANSFER_SRC: the debug dump.
	ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT |
	                XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
	ci.format = g_atlas.format;
	ci.sampleCount = 1;
	ci.width = aw;
	ci.height = ah;
	ci.faceCount = 1;
	ci.arraySize = 1;
	ci.mipCount = 1;
	XrResult r = xrCreateSwapchain(g_session, &ci, &g_atlas.sc);
	g_atlas.mutable_format = XR_SUCCEEDED(r);
	if (XR_FAILED(r)) {
		LOGW("xrCreateSwapchain with MUTABLE_FORMAT -> %d; retrying without (overlay in the picture pass)", (int)r);
		ci.usageFlags &= ~(XrSwapchainUsageFlags)XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
		r = xrCreateSwapchain(g_session, &ci, &g_atlas.sc);
	}
	if (XR_FAILED(r)) {
		// The debug dump reads the swapchain back; without TRANSFER_SRC it is simply off.
		LOGW("xrCreateSwapchain with TRANSFER_SRC -> %d; retrying without (no debug dump)", (int)r);
		ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
		r = xrCreateSwapchain(g_session, &ci, &g_atlas.sc);
	}
	if (XR_FAILED(r)) {
		LOGE("xrCreateSwapchain -> %d", (int)r);
		return false;
	}
	g_atlas.w = aw;
	g_atlas.h = ah;
	uint32_t n = 0;
	xrEnumerateSwapchainImages(g_atlas.sc, 0, &n, nullptr);
	n = std::min(n, 8u);
	for (uint32_t i = 0; i < n; i++) {
		g_atlas.images[i] = {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR};
	}
	xrEnumerateSwapchainImages(g_atlas.sc, n, &n, (XrSwapchainImageBaseHeader *)g_atlas.images);
	g_atlas.count = n;
	LOGW("swapchain %ux%u format %d (%s), MUTABLE_FORMAT %s, %u images", aw, ah, (int)g_atlas.format,
	     (g_atlas.format == VK_FORMAT_B8G8R8A8_SRGB || g_atlas.format == VK_FORMAT_R8G8B8A8_SRGB) ? "_SRGB" : "UNORM",
	     g_atlas.mutable_format ? "yes" : "no", n);
	return true;
}

// ============================================================================
// Convergence worker: ten probes a second, off the render thread.
// ============================================================================

void
convergence_worker()
{
	std::vector<float> gl(U_STEREO_AUTO_CELLS), gr(U_STEREO_AUTO_CELLS);
	uint64_t last_index = 0;
	uint64_t gen = g_conv_generation.load();
	int64_t cost_sum = 0;
	uint32_t cost_n = 0;
	while (!g_conv_quit) {
		const int64_t t0 = mono_ns();
		if (g_conv_generation.load() != gen) {
			gen = g_conv_generation.load();
			g_conv.reset();
			last_index = 0;
		}
		LumaPair l = g_source.latest_luma();
		const uint32_t rot = g_upright_rot.load();
		if (l.left != nullptr && l.frame_index != last_index && (rot == 0 || rot == 180)) {
			last_index = l.frame_index;
			// Measured on the UPRIGHT, unmirrored pair (view_math.h): a half turn
			// swaps the lenses and turns each eye.
			if (rot == 0) {
				grid_from_y8(l.left, l.pitch, l.eye_w, l.eye_h, false, gl.data());
				grid_from_y8(l.right, l.pitch, l.eye_w, l.eye_h, false, gr.data());
			} else {
				grid_from_y8(l.right, l.pitch, l.eye_w, l.eye_h, true, gl.data());
				grid_from_y8(l.left, l.pitch, l.eye_w, l.eye_h, true, gr.data());
			}
			g_conv.probe(gl.data(), gr.data(), (uint64_t)mono_ns());
			cost_sum += mono_ns() - t0;
			if (++cost_n == 50) {
				LOGI("convergence: probe cost %.2f ms (grids + estimate + filter)", cost_sum / 50 / 1e6);
				cost_sum = 0;
				cost_n = 0;
			}
		}
		const int64_t spent = mono_ns() - t0;
		const int64_t period = 100000000LL;
		if (spent < period) {
			usleep((useconds_t)((period - spent) / 1000));
		}
	}
}

// ============================================================================
// Events, frames
// ============================================================================

bool
session_visible()
{
	return g_state == XR_SESSION_STATE_VISIBLE || g_state == XR_SESSION_STATE_FOCUSED;
}

void
poll_events()
{
	for (;;) {
		XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};
		if (xrPollEvent(g_instance, &ev) != XR_SUCCESS) {
			break;
		}
		g_camera.on_event(ev);
		if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			const auto *e = (const XrEventDataSessionStateChanged *)&ev;
			g_state = e->state;
			LOGW("session state -> %d", (int)e->state);
			if (e->state == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
				bi.primaryViewConfigurationType = g_view_config;
				g_running = XR_SUCCEEDED(xrBeginSession(g_session, &bi));
			} else if (e->state == XR_SESSION_STATE_STOPPING) {
				xrEndSession(g_session);
				g_running = false;
			} else if (e->state == XR_SESSION_STATE_EXITING || e->state == XR_SESSION_STATE_LOSS_PENDING) {
				g_exit = true;
			}
		} else if (ev.type == XR_TYPE_EVENT_DATA_RENDERING_MODE_CHANGED_DXR) {
			const auto *e = (const XrEventDataRenderingModeChangedDXR *)&ev;
			if (e->currentModeIndex < g_mode_count) {
				g_mode = e->currentModeIndex;
				LOGW("rendering mode -> %u (%s)", e->currentModeIndex, g_modes[e->currentModeIndex].name);
			}
		} else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			g_exit = true;
		}
	}
	g_camera.set_gate(g_permission.load(), session_visible());
}

void
push_geometry()
{
	if (g_set_geometry == nullptr) {
		return;
	}
	static uint64_t last = 0;
	WinRect r;
	uint64_t seq;
	{
		std::lock_guard<std::mutex> lk(g_rect_mutex);
		r = g_rect;
		seq = g_rect_seq;
	}
	if (seq == last || r.w <= 0 || r.h <= 0) {
		return;
	}
	last = seq;
	XrAndroidWindowGeometryDXR g = {XR_TYPE_ANDROID_WINDOW_GEOMETRY_DXR};
	g.windowRect = {{r.x, r.y}, {r.w, r.h}};
	g.panelExtent = {r.pw, r.ph};
	g.displayId = r.id;
	const XrResult res = g_set_geometry(g_session, &g);
	LOGI("window rect %d,%d %dx%d panel %dx%d -> %d", r.x, r.y, r.w, r.h, r.pw, r.ph, (int)res);
}

void
publish_surface(ANativeWindow *win)
{
	g_window = win;
	if (g_set_surface == nullptr || g_session == XR_NULL_HANDLE) {
		return;
	}
	XrAndroidSurfaceBindingCreateInfoDXR b = {XR_TYPE_ANDROID_SURFACE_BINDING_CREATE_INFO_DXR};
	b.nativeWindow = win;
	const WinRect r = window_rect();
	b.screenOffsetX = r.x;
	b.screenOffsetY = r.y;
	const XrResult res = g_set_surface(g_session, win != nullptr ? &b : nullptr);
	LOGW("xrSetAndroidSurfaceDXR(%p) -> %d", (void *)win, (int)res);
}

// Comfort bounds from XR_DXR_stereo_comfort (metres on the glass) -> fractions
// of the upright eye's width, smoothed (the values are per locate, unsmoothed).
void
update_comfort(const XrStereoComfortDXR &c, float canvas_w_m, float visible_u)
{
	static float front = -1, behind = -1;
	static int64_t last_push = 0;
	if (c.zone == XR_STEREO_COMFORT_ZONE_DEFAULT_DXR || canvas_w_m <= 0.0f) {
		return; // not filled
	}
	// On-screen fraction of the canvas = fraction of the displayed eye; a centre
	// crop shows visible_u of the eye, so in eye widths it is that much smaller.
	const float f = c.frontDisparityMeters / canvas_w_m * visible_u;
	const float b = std::isfinite(c.behindDisparityMeters) ? c.behindDisparityMeters / canvas_w_m * visible_u : 1e6f;
	front = front < 0 ? f : front + 0.1f * (f - front);
	behind = behind < 0 ? b : (b > 1e5f ? b : behind + 0.1f * (b - behind));
	const int64_t now = mono_ns();
	if (now - last_push > 500000000LL) {
		last_push = now;
		static bool logged = false;
		if (!logged) {
			logged = true;
			LOGW("comfort from the runtime: zone %d, viewer %.2f m (%s), front %.4f m / behind %.4f m on the glass "
			     "-> %.4f / %.4f eye widths",
			     (int)c.zone, c.viewerDistanceMeters, c.viewerTracked ? "tracked" : "nominal",
			     c.frontDisparityMeters, c.behindDisparityMeters, front, behind);
		}
		g_conv.set_comfort(front, behind, true);
	}
}

void
maybe_dump(bool *dump_now, std::string *path)
{
	*dump_now = false;
	static uint64_t frame = 0;
	if (++frame % 15 != 0 || g_files_dir.empty()) {
		return;
	}
	const std::string trig = g_files_dir + "/dump_trigger";
	if (access(trig.c_str(), F_OK) != 0) {
		return;
	}
	unlink(trig.c_str());
	*dump_now = true;
	*path = g_files_dir + "/viewfinder_dump.png";
	// The source pair as delivered (luma), for comparison with the composed tiles.
	LumaPair l = g_source.latest_luma();
	if (l.left != nullptr) {
		std::vector<uint8_t> y((size_t)l.eye_w * 2 * l.eye_h);
		for (uint32_t row = 0; row < l.eye_h; row++) {
			std::memcpy(&y[(size_t)row * l.eye_w * 2], l.left + (size_t)row * l.pitch, (size_t)l.eye_w * 2);
		}
		const std::string raw = g_files_dir + "/source_luma_" + std::to_string(l.eye_w * 2) + "x" +
		                        std::to_string(l.eye_h) + ".y8";
		std::thread([raw, y = std::move(y)]() { // file I/O off the render thread
			FILE *f = std::fopen(raw.c_str(), "wb");
			if (f != nullptr) {
				std::fwrite(y.data(), 1, y.size(), f);
				std::fclose(f);
			}
		}).detach();
	}
	const ConvStatus s = g_conv.status();
	LOGW("dump: conv applied %.4f (valid %d) target %.4f mode %u; near %.4f screen %.4f far %.4f; rot %u",
	     g_applied_conv.load(), (int)g_conv_valid.load(), s.target, (unsigned)s.mode, s.near_d, s.screen_d, s.far_d,
	     g_upright_rot.load());
}

void
switch_camera(Facing nf)
{
	g_want_front = nf == Facing::Front ? 1 : 0;
	if (nf != g_camera.stats().facing) {
		g_camera.set_facing(nf);
		g_conv_generation++;
	}
}

// The UI for this frame: touches go to camui FIRST, then its intents are
// applied (the host decides). Render thread.
void
run_ui(const UiInputs &inputs, const TileLayout &tl, const WinRect &wr)
{
	if (!g_cam_ui.ready()) {
		return;
	}
	const uint32_t sw = wr.w > 0 ? (uint32_t)wr.w : tl.tile_w, sh = wr.h > 0 ? (uint32_t)wr.h : tl.tile_h;
	g_cam_ui.set_layout(tl.tile_w, tl.tile_h, sw, sh);
	if (g_reset_input.exchange(false)) {
		g_cam_ui.reset_input();
	}
	std::deque<camui::TouchEvent> q;
	{
		std::lock_guard<std::mutex> lk(g_touch_mutex);
		q.swap(g_touch_queue);
	}
	for (const camui::TouchEvent &e : q) {
		g_cam_ui.touch(e);
	}
	// The picture rect as canvas fractions (reticle placement).
	PictureRect pic;
	float x0, y0, x1, y1;
	g_cam_ui.picture_to_canvas(0, 0, &x0, &y0);
	g_cam_ui.picture_to_canvas(1, 1, &x1, &y1);
	pic = {x0, y0, x1 - x0, y1 - y0};
	g_host_ui.depth_plane = g_conv.held() ? camui::DepthPlaneMode::Hold : camui::DepthPlaneMode::FollowSubject;
	const camui::State state = to_camui_state(inputs, g_host_ui, pic);
	const std::vector<camui::Intent> intents = g_cam_ui.update(state, (double)mono_ns() / 1e9);

	for (const camui::Intent &it : intents) {
		switch (it.kind) {
		case camui::IntentKind::TapPicture: {
			float cx, cy, u, v;
			g_cam_ui.picture_to_canvas(it.x, it.y, &cx, &cy);
			ViewParams vp;
			{
				std::lock_guard<std::mutex> lk(g_view_mutex);
				vp = g_view_params;
			}
			canvas_to_upright_left(vp, cx, cy, &u, &v);
			LOGW("ui: tap picture %.3f,%.3f (canvas %.3f,%.3f) -> left eye %.3f,%.3f: converge there and track it",
			     it.x, it.y, cx, cy, u, v);
			g_conv.tap(u, v);
			g_reticle_serial++;
			break;
		}
		case camui::IntentKind::DoubleTapPicture:
			LOGW("ui: double tap: automatic convergence");
			g_conv.automatic();
			break;
		case camui::IntentKind::Flip: {
			const Facing nf = g_camera.stats().facing == Facing::Front ? Facing::Rear : Facing::Front;
			LOGW("ui: flip -> %s camera", nf == Facing::Front ? "front" : "rear");
			switch_camera(nf);
			break;
		}
		case camui::IntentKind::WarningAction:
			LOGW("ui: warning action: use the front camera");
			switch_camera(Facing::Front);
			break;
		case camui::IntentKind::CameraCardAction:
			if (inputs.camera_status == UiCameraStatus::WaitingForPermission) {
				LOGW("ui: camera card: ask for the CAMERA permission again");
				g_permission_request = true;
			} else {
				LOGW("ui: camera card: retry the camera");
				g_camera.set_facing(g_camera.stats().facing); // wakes the worker; it retries
			}
			break;
		case camui::IntentKind::SetProOpen:
			g_host_ui.pro_open = it.value > 0.5f;
			LOGW("ui: pro panel %s", g_host_ui.pro_open ? "open" : "closed");
			break;
		case camui::IntentKind::SetGrid:
			g_host_ui.grid = it.value > 0.5f;
			LOGW("ui: grid %s", g_host_ui.grid ? "on" : "off");
			break;
		case camui::IntentKind::SetDepthGuide:
			g_host_ui.depth_guide = it.value > 0.5f;
			LOGW("ui: depth guide %s", g_host_ui.depth_guide ? "on" : "off");
			break;
		case camui::IntentKind::SetKeepOriginals:
			g_host_ui.keep_originals = it.value > 0.5f;
			LOGW("ui: keep originals %s (capture is the next stage)", g_host_ui.keep_originals ? "on" : "off");
			break;
		case camui::IntentKind::SetDepthPlaneMode: {
			const bool hold = (int)it.value == (int)camui::DepthPlaneMode::Hold;
			g_conv.hold(hold);
			float c = 0;
			if (hold && g_conv.value((uint64_t)mono_ns(), &c)) {
				// The held plane as a distance: Z = f B / disparity.
				const CameraStats cs = g_camera.stats();
				const float dpx = c * (float)(cs.calib.valid ? cs.calib.eye_w : cs.camera.eye_w);
				// Zero disparity is infinitely far (a parallel rig): camui shows "∞".
				g_host_ui.depth_plane_m = (cs.calib.valid && dpx > 0.5f)
				                              ? cs.calib.fx * cs.calib.baseline_mm / 1000.0f / dpx
				                              : INFINITY;
			}
			LOGW("ui: depth plane %s", hold ? "HOLD" : "follow subject");
			break;
		}
		case camui::IntentKind::SetMode:
			g_host_ui.mode = it.value > 0.5f ? camui::Mode::Video : camui::Mode::Photo;
			LOGW("ui: mode -> %s (capture is the next stage)", g_host_ui.mode == camui::Mode::Video ? "video" : "photo");
			break;
		default:
			// Shutter, thumbnail / review, focus, exposure, ...: capture is the next stage.
			LOGW("ui: intent %d (value %.3f, phase %d) not handled in the viewfinder stage", (int)it.kind, it.value,
			     (int)it.phase);
			break;
		}
	}
}

void
render_frame()
{
	push_geometry();

	XrFrameState fs = {XR_TYPE_FRAME_STATE};
	XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO};
	if (XR_FAILED(xrWaitFrame(g_session, &wi, &fs))) {
		return;
	}
	XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
	if (XR_FAILED(xrBeginFrame(g_session, &bi))) {
		return;
	}

	XrCompositionLayerProjectionView pv[kMaxViews] = {};
	bool rendered = false;
	uint32_t layer_views = 0;
	if (fs.shouldRender && g_pipeline_ready) {
		XrViewState vs = {XR_TYPE_VIEW_STATE};
		XrStereoComfortDXR comfort = {XR_TYPE_STEREO_COMFORT_DXR};
		comfort.zone = XR_STEREO_COMFORT_ZONE_DEFAULT_DXR; // "not filled" marker
		XrViewEyeTrackingStateDXR eyes = {XR_TYPE_VIEW_EYE_TRACKING_STATE_DXR};
		void **tail = &vs.next;
		if (g_has_comfort) {
			*tail = &comfort;
			tail = &comfort.next;
		}
		if (g_has_display_info) {
			*tail = &eyes; // the viewer is tracked: the UI's "2D" chip when not
		}
		XrViewLocateInfo li = {XR_TYPE_VIEW_LOCATE_INFO};
		li.viewConfigurationType = g_view_config;
		li.displayTime = fs.predictedDisplayTime;
		li.space = g_space;
		XrView views[kMaxViews];
		for (auto &v : views) {
			v = {XR_TYPE_VIEW};
		}
		uint32_t located = 0;
		const Mode &m = active_mode();
		const uint32_t submit = std::min(m.views, 2u);
		if (XR_SUCCEEDED(xrLocateViews(g_session, &li, &vs, g_max_views, &located, views)) && located >= submit) {
			g_viewer_tracked = g_has_display_info && eyes.isTracking == XR_TRUE;
			// Tile size: the landscape panel x the mode's view scale.
			const WinRect wr = window_rect();
			const uint32_t big = std::max(g_panel_w, g_panel_h), small = std::min(g_panel_w, g_panel_h);
			TileLayout tl;
			tl.view_count = submit;
			tl.cols = m.cols;
			tl.rows = m.rows;
			tl.tile_w = std::min((uint32_t)((big ? big : g_atlas.w / m.cols) * m.sx), g_atlas.w / m.cols);
			tl.tile_h = std::min((uint32_t)((small ? small : g_atlas.h / m.rows) * m.sy), g_atlas.h / m.rows);

			// The swapchain image first: nothing is recorded unless there is one.
			XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
			uint32_t idx = 0;
			XrResult r = xrAcquireSwapchainImage(g_atlas.sc, &ai, &idx);
			if (XR_SUCCEEDED(r)) {
				XrSwapchainImageWaitInfo wti = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
				wti.timeout = XR_INFINITE_DURATION;
				r = xrWaitSwapchainImage(g_atlas.sc, &wti);
			}

			// View parameters for this frame.
			const CameraStats cs = g_camera.stats();
			const Facing facing = cs.facing;
			ViewParams vp;
			RectifiedStereoPair pair;
			VkCommandBuffer cmd = VK_NULL_HANDLE;
			uint32_t slot = 0;
			bool have_pair = false;
			if (XR_SUCCEEDED(r)) {
				slot = g_renderer.begin_frame(&cmd);
				have_pair = g_source.prepare(cmd, slot, &pair);
			}
			vp.eye_w = have_pair ? pair.eye_w : cs.camera.eye_w;
			vp.eye_h = have_pair ? pair.eye_h : cs.camera.eye_h;
			vp.rotation_cw = upright_rotation(cs.camera.orientation_deg, (uint32_t)g_rotation.load(), facing,
			                                  g_natural_portrait.load());
			vp.canvas_aspect = (wr.w > 0 && wr.h > 0) ? (float)wr.w / (float)wr.h
			                                          : (small ? (float)big / (float)small : 16.0f / 10.0f);
			vp.mirror = facing == Facing::Front;
			float c = 0.0f;
			const bool cv = g_conv.value((uint64_t)mono_ns(), &c);
			vp.convergence = cv ? c : 0.0f;
			g_applied_conv = vp.convergence;
			g_conv_valid = cv;
			g_upright_rot = vp.rotation_cw;
			const ViewMapping mapping = compute_view_mapping(vp);
			{
				std::lock_guard<std::mutex> lk(g_view_mutex);
				g_view_params = vp;
			}
			if (g_has_comfort) {
				// Canvas width in metres: the window's share of the panel's
				// landscape width.
				const float long_m = std::max(g_panel_w_m, g_panel_h_m);
				const float canvas_m = (wr.w > 0 && wr.pw > 0) ? long_m * (float)wr.w / (float)std::max(wr.pw, wr.ph)
				                                               : long_m;
				update_comfort(comfort, canvas_m, mapping.visible_u);
			}

			// The frame's UI state (what camui will get; the debug HUD prints it).
			{
				UiSources src;
				src.camera = cs;
				src.conv = g_conv.status();
				src.applied_convergence = vp.convergence;
				src.convergence_valid = cv;
				src.viewer_tracked = g_viewer_tracked.load();
				src.view = vp;
				src.reticle_serial = g_reticle_serial.load();
				UiInputs ui = build_ui_inputs(src);
				run_ui(ui, tl, wr);
				std::lock_guard<std::mutex> lk(g_ui_mutex);
				g_ui_inputs = std::move(ui);
			}

#ifdef DXRCAM_DEBUG_HUD
			// Debug HUD: bottom-left of the canvas, one texel per canvas pixel.
			const float cw = wr.w > 0 ? (float)wr.w : (float)big, ch = wr.h > 0 ? (float)wr.h : (float)small;
			g_hud.set_placement(0.12f, 0.62f, cw, ch);
#endif

			bool dump = false;
			std::string dump_path;
			maybe_dump(&dump, &dump_path);

			if (XR_SUCCEEDED(r)) {
				g_renderer.render_and_submit(cmd, slot, g_atlas.images[idx].image, g_atlas.w, g_atlas.h, tl,
				                             have_pair ? &pair : nullptr, mapping, dump ? dump_path.c_str() : nullptr);
				XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
				r = xrReleaseSwapchainImage(g_atlas.sc, &ri);
			}
			if (XR_SUCCEEDED(r)) {
				for (uint32_t i = 0; i < located; i++) {
					const uint32_t v = i < submit ? i : 0; // ADR-041: the tail aliases view 0's tile
					pv[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
					pv[i].pose = views[i].pose;
					pv[i].fov = views[i].fov;
					pv[i].subImage.swapchain = g_atlas.sc;
					pv[i].subImage.imageRect.offset = {(int32_t)((v % tl.cols) * tl.tile_w),
					                                   (int32_t)((v / tl.cols) * tl.tile_h)};
					pv[i].subImage.imageRect.extent = {(int32_t)tl.tile_w, (int32_t)tl.tile_h};
				}
				layer_views = located;
				rendered = true;
			}
		}
	}

	XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	layer.space = g_space;
	layer.viewCount = layer_views;
	layer.views = pv;
	const XrCompositionLayerBaseHeader *layers[1] = {(const XrCompositionLayerBaseHeader *)&layer};
	XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
	ei.displayTime = fs.predictedDisplayTime;
	ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	ei.layerCount = rendered ? 1 : 0;
	ei.layers = rendered ? layers : nullptr;
	xrEndFrame(g_session, &ei);

	// Render rate, and one INFO line every two seconds for measurements.
	static int64_t t0 = mono_ns();
	static uint32_t frames = 0;
	frames++;
	const int64_t now = mono_ns();
	if (now - t0 >= 2000000000LL) {
		g_render_fps = frames / ((now - t0) / 1e9f);
		const CameraStats cs = g_camera.stats();
		const ConvStatus s = g_conv.status();
		LOGI("viewfinder: render %.1f fps, camera %.1f fps (%s), conv %.4f (target %.4f, mode %u), near %.4f far "
		     "%.4f, rot %u",
		     g_render_fps.load(), cs.fps, cs.status.c_str(), g_applied_conv.load(), s.target, (unsigned)s.mode,
		     s.near_d, s.far_d, g_upright_rot.load());
		t0 = now;
		frames = 0;
	}

	// Debug: switch cameras with `adb shell setprop debug.dxrcam.facing front|rear`.
	static int64_t last_prop = 0;
	if (now - last_prop > 1000000000LL) {
		last_prop = now;
		const std::string f = sysprop("debug.dxrcam.facing");
		int want = g_want_front.load();
		if (f == "front") {
			want = 1;
		} else if (f == "rear") {
			want = 0;
		}
		if (want >= 0) {
			const Facing nf = want ? Facing::Front : Facing::Rear;
			if (nf != g_camera.stats().facing) {
				g_camera.set_facing(nf);
				g_conv_generation++;
			}
		}
	}
}

bool
bring_up(struct android_app *app)
{
	if (!create_instance(app) || !system_and_vulkan() || !create_session()) {
		return false;
	}
	query_display();
	if (!create_swapchain()) {
		return false;
	}
	if (!g_renderer.init(g_vk, g_atlas.format, g_atlas.mutable_format, kFramesInFlight)) {
		LOGE("renderer init failed");
		return false;
	}
	// The overlay hook (overlay.h): the camera UI, plus the debug readout in a debug build.
	std::vector<EyeOverlay *> overlays;
	if (g_cam_ui.init(g_vk, g_renderer.overlay_target())) {
		overlays.push_back(&g_cam_ui);
	}
#ifdef DXRCAM_DEBUG_HUD
	if (g_hud.init(g_vk, g_renderer.overlay_target())) {
		overlays.push_back(&g_hud);
	}
#endif
	g_renderer.set_overlays(overlays);
	g_source.init(g_vk, &g_camera, kFramesInFlight);
	g_camera.set_connection_gate(&g_gate);
	if (g_has_camera && g_camera.init(g_instance, g_system, g_camera_spec)) {
		const int wf = g_want_front.load();
		const std::string f = sysprop("debug.dxrcam.facing");
		const Facing facing = (wf == 1 || f == "front") ? Facing::Front : Facing::Rear;
		g_camera.start(facing);
	} else {
		LOGE("the runtime offers no XR_DXR_stereo_camera: no viewfinder");
	}
	if (!g_has_comfort) {
		LOGW("XR_DXR_stereo_comfort not offered: fixed comfort bounds (front %.3f, behind %.3f eye widths)",
		     g_conv.status().comfort_front, g_conv.status().comfort_behind);
	}
	g_conv_quit = false;
	g_conv_thread = std::thread(convergence_worker);
	g_pipeline_ready = true;
	return true;
}

void
tear_down()
{
	g_pipeline_ready = false;
	g_conv_quit = true;
	if (g_conv_thread.joinable()) {
		g_conv_thread.join();
	}
	// Known limit: a camera start blocked in the runtime's consent dialog cannot be
	// interrupted; stop() waits for it (at most the dialog's 60 s).
	g_camera.stop();
	g_renderer.wait_idle();
	g_renderer.set_overlays({});
	g_cam_ui.destroy();
#ifdef DXRCAM_DEBUG_HUD
	g_hud.destroy();
#endif
	g_source.destroy();
	g_renderer.destroy();
	if (g_atlas.sc != XR_NULL_HANDLE) {
		xrDestroySwapchain(g_atlas.sc);
		g_atlas.sc = XR_NULL_HANDLE;
	}
	if (g_space != XR_NULL_HANDLE) {
		xrDestroySpace(g_space);
		g_space = XR_NULL_HANDLE;
	}
	if (g_session != XR_NULL_HANDLE) {
		xrDestroySession(g_session);
		g_session = XR_NULL_HANDLE;
	}
	if (g_vk.device != VK_NULL_HANDLE) {
		vkDestroyDevice(g_vk.device, nullptr);
		g_vk = VkCtx();
	}
	if (g_vk_instance != VK_NULL_HANDLE) {
		vkDestroyInstance(g_vk_instance, nullptr);
		g_vk_instance = VK_NULL_HANDLE;
	}
	if (g_instance != XR_NULL_HANDLE) {
		xrDestroyInstance(g_instance);
		g_instance = XR_NULL_HANDLE;
	}
}

// ============================================================================
// The render thread: every OpenXR call of the frame loop happens here, so the
// thread Android watches (android_main, which serves the activity's lifecycle
// and input) never waits on the runtime.
// ============================================================================

void
render_thread_main()
{
	if (!init_loader(g_app)) {
		LOGE("OpenXR loader init failed");
	}
	bool waiting_logged = false;
	while (!g_render_quit) {
		// Window changes from android_main.
		ANativeWindow *win = nullptr;
		uint64_t seq = 0;
		{
			std::lock_guard<std::mutex> lk(g_win_mutex);
			win = g_pending_window;
			seq = g_window_seq;
		}
		const bool window_changed = seq != g_window_applied;

		// A camera call that may block (the consent dialog) owns the connection:
		// do not touch it, keep the thread alive and say so in the UI state.
		if (g_instance != XR_NULL_HANDLE && !g_gate.try_enter_frame()) {
			if (!waiting_logged) {
				waiting_logged = true;
				LOGW("frame loop paused: the camera is waiting for the runtime (consent dialog)");
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			continue;
		}
		const bool in_gate = g_instance != XR_NULL_HANDLE;
		if (waiting_logged) {
			waiting_logged = false;
			LOGW("frame loop resumed");
		}

		if (window_changed) {
			const bool first = g_instance == XR_NULL_HANDLE && win != nullptr;
			if (first) {
				g_window = win;
				if (bring_up(g_app)) {
					LOGW("bring-up complete");
				} else {
					LOGE("bring-up failed");
				}
			} else {
				publish_surface(win);
			}
			{
				std::lock_guard<std::mutex> lk(g_win_mutex);
				g_window_applied = seq;
			}
			g_win_cv.notify_all();
			if (first) {
				continue; // the gate was not entered for this pass (no instance before it)
			}
		}

		if (g_instance == XR_NULL_HANDLE) {
			if (in_gate) {
				g_gate.leave_frame();
			}
			std::unique_lock<std::mutex> lk(g_win_mutex);
			g_win_cv.wait_for(lk, std::chrono::milliseconds(100));
			continue;
		}
		poll_events();
		if (g_exit) {
			g_gate.leave_frame();
			LOGW("session exiting: finishing the activity");
			ANativeActivity_finish(g_app->activity);
			break;
		}
		const bool have_window = g_window.load() != nullptr;
		if (have_window && g_running) {
			render_frame();
			g_gate.leave_frame();
		} else {
			g_gate.leave_frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
	}
	tear_down();
}

void
handle_cmd(struct android_app *app, int32_t cmd)
{
	switch (cmd) {
	case APP_CMD_INIT_WINDOW:
	case APP_CMD_TERM_WINDOW: {
		std::unique_lock<std::mutex> lk(g_win_mutex);
		g_pending_window = cmd == APP_CMD_INIT_WINDOW ? app->window : nullptr;
		const uint64_t seq = ++g_window_seq;
		g_win_cv.notify_all();
		if (cmd == APP_CMD_TERM_WINDOW) {
			// The Surface goes away when this returns: give the render thread a
			// moment to tell the runtime first, but never block the looper long
			// (if the connection is held by a consent wait, it publishes later;
			// the runtime holds its own ANativeWindow reference).
			g_win_cv.wait_for(lk, std::chrono::milliseconds(500), [seq] { return g_window_applied >= seq; });
		}
		break;
	}
	default: break;
	}
}

// ---- HUD text: the UI state, printed ----
std::string
fmt_d(float d, uint32_t eye_w)
{
	char b[48];
	std::snprintf(b, sizeof(b), "%+.2f%% (%+.0fpx)", d * 100.0f, d * (float)eye_w);
	return b;
}

const char *
status_name(UiCameraStatus s)
{
	switch (s) {
	case UiCameraStatus::Live: return "LIVE";
	case UiCameraStatus::Paused: return "PAUSED";
	case UiCameraStatus::Unavailable: return "UNAVAILABLE";
	case UiCameraStatus::WaitingForPermission: return "WAITING FOR CAMERA PERMISSION";
	}
	return "?";
}

std::string
hud_text()
{
	const CameraStats cs = g_camera.stats();
	const ConvStatus s = g_conv.status();
	UiInputs ui;
	{
		std::lock_guard<std::mutex> lk(g_ui_mutex);
		ui = g_ui_inputs;
	}
	const uint32_t ew = cs.camera.eye_w ? cs.camera.eye_w : 1;
	char l[8][224];
	std::snprintf(l[0], sizeof(l[0]), "%s | %s | %s | viewer %s", ui.camera_name.c_str(), ui.capture_text.c_str(),
	              status_name(ui.camera_status), ui.viewer_tracked ? "tracked" : "not tracked (2D)");
	std::snprintf(l[1], sizeof(l[1]), "%s | stream %.1f fps (src %.1f) | render %.1f fps | turn %u", cs.status.c_str(),
	              cs.fps, cs.source_fps, g_render_fps.load(), g_upright_rot.load());
	if (s.measured) {
		std::snprintf(l[2], sizeof(l[2]), "disparity near %s far %s | %u blocks", fmt_d(s.near_d, ew).c_str(),
		              fmt_d(s.far_d, ew).c_str(), s.blocks);
	} else {
		std::snprintf(l[2], sizeof(l[2]), "disparity: no confident estimate (%u blocks)", s.blocks);
	}
	const char *mode = s.mode == ConvMode::Auto ? "AUTO" : (s.mode == ConvMode::Tap ? "TAP" : "TAP LOST (holding)");
	std::snprintf(l[3], sizeof(l[3]), "screen plane %s -> target %s%s", fmt_d(s.screen_d, ew).c_str(),
	              fmt_d(s.target, ew).c_str(), s.clamped ? " (clamped)" : "");
	std::snprintf(l[4], sizeof(l[4]), "convergence %s %s | cuts %u",
	              ui.convergence_valid ? fmt_d(ui.convergence, ew).c_str() : "--", mode, s.cuts);
	std::snprintf(l[5], sizeof(l[5]), "comfort front %.2f%% behind %.2f%% (%s) cap %.0f%%", s.comfort_front * 100,
	              s.comfort_behind > 100 ? 9999.0f : s.comfort_behind * 100,
	              s.comfort_from_runtime ? "XR_DXR_stereo_comfort" : "fixed", s.cap * 100);
	if (ui.meter.visible) {
		std::snprintf(l[6], sizeof(l[6]), "meter (0 far..1 near): comfort %.2f-%.2f scene %.2f-%.2f screen %.2f",
		              ui.meter.comfort_far, ui.meter.comfort_near, ui.meter.scene_far, ui.meter.scene_near,
		              ui.meter.screen);
	} else {
		std::snprintf(l[6], sizeof(l[6]), "meter hidden (no estimate)");
	}
	const char *warn = ui.warning.kind == UiWarning::TooNear ? "TOO NEAR" : (ui.warning.kind == UiWarning::TooDeep ? "TOO DEEP" : "none");
	std::snprintf(l[7], sizeof(l[7]), "reticle %s %.2f,%.2f %.2f m | warning %s%s", ui.reticle.visible ? "on" : "off",
	              ui.reticle.x, ui.reticle.y, ui.reticle.distance_m, warn,
	              ui.warning.kind == UiWarning::TooNear ? (std::string(" (step back to ") +
	                                                       std::to_string(ui.warning.suggest_m).substr(0, 4) + " m)").c_str()
	                                                    : "");
	std::string out;
	for (int i = 0; i < 8; i++) {
		out += l[i];
		if (i < 7) {
			out += '\n';
		}
	}
	return out;
}

} // namespace

// ============================================================================
// JNI (MainActivity). None of these call OpenXR: they only hand values over.
// ============================================================================

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetRotation(JNIEnv *, jobject, jint rotation, jboolean natural_portrait)
{
	g_rotation = rotation & 3;
	g_natural_portrait = natural_portrait == JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetWindowRect(
    JNIEnv *, jobject, jint x, jint y, jint w, jint h, jint pw, jint ph, jint id)
{
	std::lock_guard<std::mutex> lk(g_rect_mutex);
	g_rect = WinRect{x, y, w, h, pw, ph, id};
	g_rect_seq++;
}

//! Raw touch (MotionEvent actionMasked, pointer id, surface px, uptime ns): queued
//! for the render thread, where it goes to the UI first.
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeTouch(
    JNIEnv *, jobject, jint action, jint pointer_id, jfloat x, jfloat y, jlong time_ns)
{
	camui::TouchEvent e;
	switch (action) {
	case 0: // ACTION_DOWN
	case 5: e.type = camui::TouchType::Down; break; // ACTION_POINTER_DOWN
	case 1: // ACTION_UP
	case 6: e.type = camui::TouchType::Up; break;   // ACTION_POINTER_UP
	case 2: e.type = camui::TouchType::Move; break;
	case 3: e.type = camui::TouchType::Cancel; break;
	default: return;
	}
	e.pointer_id = pointer_id;
	e.x = x;
	e.y = y;
	e.t = (double)time_ns / 1e9; // SystemClock.uptimeNanos: CLOCK_MONOTONIC, the render loop's clock
	std::lock_guard<std::mutex> lk(g_touch_mutex);
	g_touch_queue.push_back(e);
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetCameraPermission(JNIEnv *, jobject, jboolean granted)
{
	g_permission = granted == JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetFacing(JNIEnv *, jobject, jboolean front)
{
	g_want_front = front == JNI_TRUE ? 1 : 0;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeHudText(JNIEnv *env, jobject)
{
#ifdef DXRCAM_DEBUG_HUD
	if (!g_pipeline_ready) {
		return env->NewStringUTF("DisplayXR Camera: starting");
	}
	return env->NewStringUTF(hud_text().c_str());
#else
	(void)env;
	return nullptr; // no debug readout in this build
#endif
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetHudBitmap(JNIEnv *env, jobject, jbyteArray rgba, jint w, jint h)
{
	if (rgba == nullptr || w <= 0 || h <= 0 || env->GetArrayLength(rgba) < w * h * 4) {
		return;
	}
#ifdef DXRCAM_DEBUG_HUD
	jbyte *p = env->GetByteArrayElements(rgba, nullptr);
	g_hud.set_pixels((const uint8_t *)p, (uint32_t)w, (uint32_t)h);
	env->ReleaseByteArrayElements(rgba, p, JNI_ABORT);
#else
	(void)env;
#endif
}

//! Pause / focus loss: camui drops any gesture in progress (README "reset_input").
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeResetInput(JNIEnv *, jobject)
{
	g_reset_input = true;
}

//! Polled by the activity: the camera card asked for the CAMERA permission again.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakePermissionRequest(JNIEnv *, jobject)
{
	return g_permission_request.exchange(false) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeRuntimeUnavailable(JNIEnv *, jobject)
{
	return g_runtime_unavailable ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeXrReady(JNIEnv *, jobject)
{
	return g_instance != XR_NULL_HANDLE ? JNI_TRUE : JNI_FALSE;
}

extern "C" void
android_main(struct android_app *app)
{
	LOGW("DisplayXR Camera: android_main");
	g_app = app;
	app->onAppCmd = handle_cmd;
	if (app->activity->externalDataPath != nullptr) {
		g_files_dir = app->activity->externalDataPath;
	}
	g_render_quit = false;
	g_render_thread = std::thread(render_thread_main);
	// This thread only serves the looper: lifecycle commands and input stay
	// responsive whatever the runtime is doing.
	while (true) {
		int events;
		struct android_poll_source *source;
		while (ALooper_pollAll(-1, nullptr, &events, (void **)&source) >= 0) {
			if (source != nullptr) {
				source->process(app, source);
			}
			if (app->destroyRequested != 0) {
				g_render_quit = true;
				g_win_cv.notify_all();
				if (g_render_thread.joinable()) {
					g_render_thread.join();
				}
				return;
			}
		}
	}
}
