// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// DXR Camera, Android: the live 3D viewfinder (stage 2 of docs/DESIGN.md).
//
// One OpenXR instance, on the runtime's SERVICE path (com.displayxr.force_ipc in
// the manifest), does both jobs:
//   - a Vulkan session bound to this activity's own Surface
//     (XR_DXR_android_surface_binding) presents the woven viewfinder;
//   - XR_DXR_stereo_camera on the same instance delivers the rectified pair
//     (src/camera_stream.*). The app never opens a camera.
//
// Per frame: the newest pair is made sampleable — on a spec v8 runtime the RAW
// pair is uploaded and rectified on the GPU by the app (src/raw_pair_source.*,
// src/stereo_rectify.*), else the runtime's rectified pair is uploaded
// (src/nv12_pair_source.*) — and both eyes are drawn into their tiles of the
// swapchain with the frame turned upright, filled and centre-cropped, mirrored
// for a selfie, and shifted by the filtered convergence (src/view_math.*,
// src/preview_renderer.*). A worker thread measures convergence ten times a
// second (src/convergence.*, around the runtime's own rule in
// third_party/dxr_autoconv) and drives the lens from it (src/focus_controller.*).
//
// Skeleton adapted from displayxr-runtime test_apps/handle/cube_handle_vk_android
// and displayxr-demo-mediaplayer/android (read, re-typed).

#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <fcntl.h>
#include <sys/stat.h>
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
#include "capture_list.h"
#include "capture_sweep.h"
#include "capture_host.h"
#include "capture_meta.h"
#include "convergence.h"
#include "camui_overlay.h"
#include "camui_state.h"
#include "debug_hud.h"
#include "depth_math.h"
#include "focus_controller.h"
#include "capture_settings.h"
#include "host_intents.h"
#include "log.h"
#include "nv12_pair_source.h"
#include "preview_renderer.h"
#include "pair_sync.h"
#include "rate_limit.h"
#include "recording.h"
#include "review_host.h"
#include "shutter_blink.h"
#include "still_capture.h"
#include "video_recorder.h"

#include "dxrmedia/stills.h"
#include "dxrmedia/video.h"
#include "raw_pair_source.h"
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

// ============================================================================
// The bridge: what the activity's UI thread hands to native. Process-lifetime
// FACTS (rotation, window rect, permission) plus queues and one-shot requests
// that every new run clears (Bridge::start_run). No run state lives here.
// ============================================================================
std::atomic<bool> g_reset_input{false};        //!< pause / focus loss: drop any gesture
std::atomic<bool> g_permission_request{false}; //!< the camera card asks the activity to request CAMERA
std::mutex g_touch_mutex;
std::deque<camui::TouchEvent> g_touch_queue;
std::atomic<bool> g_runtime_unavailable{false};
std::string g_files_dir;
std::atomic<int> g_rotation{1};
std::atomic<bool> g_natural_portrait{true};
//! The screen class the open stream needs (view_math.h stereo_screen_class):
//! -1 none yet, else (int)ScreenClass. The activity polls it and asks for that
//! orientation (sensorLandscape / sensorPortrait); a process-lifetime fact.
std::atomic<int> g_required_class{-1};
//! The hint pill while the runtime does not weave 3D for the screen as held.
//! The capture sizes file (capture_settings.h), in the app's private storage.
std::string
settings_path()
{
	return g_files_dir.empty() ? std::string() : g_files_dir + "/capture_settings.txt";
}

const char *const kNoStereoHere = "3D is not available in this orientation: showing 2D";
//! A press while the camera's two lenses are not lined up yet (src/pair_sync.h).
const char *const kLensSyncNotice = "One moment: the camera is starting";
std::atomic<bool> g_permission{false};
std::atomic<bool> g_permission_denied{false}; //!< "don't ask again": only the settings page can grant it
std::atomic<bool> g_settings_request{false};  //!< the camera card asks the activity to open the app's settings
std::atomic<int> g_want_front{-1}; // -1 = not set by an intent
// Capture (stage 3): what the activity does for the capture stage, polled from
// its frame callback (the publish copy runs on its own thread there).
std::mutex g_publish_mutex;
std::deque<PublishRequest> g_publish_queue;
std::atomic<int> g_feedback{0};                 //!< CaptureFeedback, latest wins
std::atomic<bool> g_audio_request{false};      //!< native asks the activity for RECORD_AUDIO
std::atomic<bool> g_audio_granted{false};
std::atomic<bool> g_audio_decided{false};      //!< asked once (this install), answered
std::atomic<bool> g_debuggable{false};          //!< ApplicationInfo.FLAG_DEBUGGABLE (the debug trigger)
std::mutex g_device_mutex;
std::string g_make, g_model, g_app_version;
// Review (stage 3): the session's captures (process-wide: the publisher reports
// into it), the activity's hand-offs, and the Java calls the loader makes.
CaptureList g_captures;
std::mutex g_player_mutex;
std::deque<std::string> g_player_requests;     //!< "uri\nmime": ACTION_VIEW, polled by the activity
std::atomic<bool> g_player_stills{false}, g_player_clips{false};
std::atomic<bool> g_review_open{false};        //!< the activity's back key goes to Review
std::atomic<bool> g_review_back{false};
std::atomic<bool> g_review_pause{false};       //!< the activity paused / stopped: Review's clip stops playing
// Post to Gallery (stage 4): requests to the activity's GalleryPoster, and its
// reports back (any thread -> the render thread).
struct PostReport
{
	bool active = false;
	std::string label, notice;
};
std::mutex g_post_mutex;
std::deque<std::string> g_post_requests;       //!< "post\nuri\nname\nmime" | "cancel", polled by the activity
std::deque<PostReport> g_post_reports;         //!< from GalleryPoster's thread
JavaVM *g_vm = nullptr;
jclass g_activity_class = nullptr;             //!< global ref, cached on the UI thread
jmethodID g_open_for_read = nullptr, g_delete_uri = nullptr, g_list_captures = nullptr, g_thumbnail_for = nullptr;

//! The JNIEnv of this thread, attaching it if needed (detached when the thread ends).
JNIEnv *
jni_env()
{
	if (g_vm == nullptr) {
		return nullptr;
	}
	JNIEnv *env = nullptr;
	if (g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_OK) {
		return env;
	}
	if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
		return nullptr;
	}
	static thread_local struct Detach
	{
		~Detach()
		{
			if (g_vm != nullptr) {
				g_vm->DetachCurrentThread();
			}
		}
	} detach;
	(void)detach;
	return env;
}

//! MainActivity.openForRead(uri): a readable fd of a gallery item, or -1.
int
java_open_for_read(const std::string &uri)
{
	JNIEnv *env = jni_env();
	if (env == nullptr || g_activity_class == nullptr || g_open_for_read == nullptr) {
		return -1;
	}
	jstring u = env->NewStringUTF(uri.c_str());
	const jint fd = env->CallStaticIntMethod(g_activity_class, g_open_for_read, u);
	env->DeleteLocalRef(u);
	if (env->ExceptionCheck()) {
		env->ExceptionClear();
		return -1;
	}
	return fd;
}

//! MainActivity.listOwnCaptures(): the app's own DCIM/DisplayXR items, newest first.
std::string
java_list_captures()
{
	JNIEnv *env = jni_env();
	if (env == nullptr || g_activity_class == nullptr || g_list_captures == nullptr) {
		return std::string();
	}
	jstring r = (jstring)env->CallStaticObjectMethod(g_activity_class, g_list_captures);
	if (env->ExceptionCheck()) {
		env->ExceptionClear();
		return std::string();
	}
	if (r == nullptr) {
		return std::string();
	}
	const char *c = env->GetStringUTFChars(r, nullptr);
	std::string s = c != nullptr ? c : "";
	env->ReleaseStringUTFChars(r, c);
	env->DeleteLocalRef(r);
	return s;
}

//! MainActivity.thumbnailFor(uri, video): [w, h (big-endian u32)] + RGBA8 of the left eye.
bool
java_thumbnail_for(const std::string &uri, bool video, std::vector<uint8_t> *rgba, uint32_t *w, uint32_t *h)
{
	JNIEnv *env = jni_env();
	if (env == nullptr || g_activity_class == nullptr || g_thumbnail_for == nullptr) {
		return false;
	}
	jstring u = env->NewStringUTF(uri.c_str());
	jbyteArray a = (jbyteArray)env->CallStaticObjectMethod(g_activity_class, g_thumbnail_for, u,
	                                                         video ? JNI_TRUE : JNI_FALSE);
	env->DeleteLocalRef(u);
	if (env->ExceptionCheck()) {
		env->ExceptionClear();
		return false;
	}
	if (a == nullptr) {
		return false;
	}
	const jsize n = env->GetArrayLength(a);
	std::vector<uint8_t> b((size_t)n);
	env->GetByteArrayRegion(a, 0, n, (jbyte *)b.data());
	env->DeleteLocalRef(a);
	if (n < 8) {
		return false;
	}
	*w = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
	*h = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8) | b[7];
	if (*w == 0 || *h == 0 || (size_t)n < 8 + (size_t)*w * *h * 4) {
		return false;
	}
	rgba->assign(b.begin() + 8, b.begin() + 8 + (long)((size_t)*w * *h * 4));
	return true;
}

//! MainActivity.deleteUri(uri) (the app's own gallery rows need no consent).
bool
java_delete_uri(JNIEnv *env, const std::string &uri)
{
	if (env == nullptr || g_activity_class == nullptr || g_delete_uri == nullptr) {
		return false;
	}
	jstring u = env->NewStringUTF(uri.c_str());
	const jboolean ok = env->CallStaticBooleanMethod(g_activity_class, g_delete_uri, u);
	env->DeleteLocalRef(u);
	if (env->ExceptionCheck()) {
		env->ExceptionClear();
		return false;
	}
	return ok == JNI_TRUE;
}
struct WinRect
{
	int32_t x = 0, y = 0, w = 0, h = 0, pw = 0, ph = 0, id = 0;
};
std::mutex g_rect_mutex;
WinRect g_rect;
uint64_t g_rect_seq = 0;

// ============================================================================
// One run of the activity (one android_main): every piece of OpenXR, Vulkan,
// camera and UI state, created fresh, so a relaunch in the same process never
// sees the previous run's flags. android_main owns it.
// ============================================================================
struct Run
{
	~Run()
	{
		if (!camera_detached) {
			delete g_camera; // a detached camera worker still uses its object: leaked then
		}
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
	uint32_t g_atlas_classes = kClassLandscape; //!< screen classes the atlas was sized for
	int g_checked_class = -1;                  //!< the class the 3D check last logged
	int g_class_seen = -1;                     //!< the class the screen was in last frame
	bool g_wrong_3d = false;                   //!< 3D mode, but not woven for the screen as held
	Wrong3dGate g_wrong_3d_gate;               //!< g_wrong_3d over time (screen_layout.h)
	int64_t g_class_since_ns = 0;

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
	CameraStream *g_camera = new CameraStream(); //!< heap: leaked on purpose if its worker must be detached (tear_down)
	Nv12PairSource g_source;     //!< the runtime's rectified frames (v7 runtime, fallback)
	RawPairSource g_raw_source;  //!< RAW frames, rectified by the app on the GPU (spec v8)
	GpuPairSource g_gpu_source;  //!< RAW frames in hardware buffers, never copied (spec v9)
	AutoPairSource g_pairs;      //!< whichever the newest frame needs
	Convergence g_conv;
	// Focus (src/focus_controller.h): stepped by the convergence worker, set by
	// the UI's intents on the render thread.
	std::mutex g_focus_mutex;
	FocusController g_focus;     //!< g_focus_mutex
	ControlWish g_wish;          //!< g_focus_mutex: what the camera's controls should be
	uint64_t focus_generation = 0;
	bool gpu_focus_logged = false; //!< g_focus_mutex
	bool gpu_conv_logged = false;  //!< the convergence worker
	uint64_t focus_sharp_index = 0;
	int64_t focus_log_t = 0;
	std::string focus_prop_seen;
	TrailingLimiter ev_limit{0.25};    //!< g_focus_mutex: EV drag, <= 4 sends a second, the last one always
	bool metering_pending = false;     //!< g_focus_mutex: a tap's metering point waits for its subject's disparity
	float metering_u = 0, metering_v = 0;
	uint64_t metering_probe = 0;
	double metering_t = 0;
	CamuiOverlay g_cam_ui; //!< the camera UI (src/ui), drawn into both eyes at zero disparity
	ReviewHost g_review;   //!< the Review screen (src/review_host.h); open: the viewfinder is not drawn
	HostUiState g_host_ui; //!< render thread: the UI choices the host keeps (pro panel, grid, depth plane)
	#ifdef DXRCAM_DEBUG_HUD
	DebugHud g_hud; //!< debug readout over the UI (build with -PdxrcamDebugHud=1)
	#endif
	ConnectionGate g_gate; //!< camera calls that may block vs the frame loop (camera_stream.h)
	// Capture (src/still_capture.h, src/video_recorder.h).
	CaptureHost g_capture_host;
	StillCapture g_still;
	// The shutter blink (src/shutter_blink.h): the viewfinder closes at the press
	// and opens on the first new camera frame after the still. Render thread.
	ShutterBlink g_blink;
	uint64_t blink_frame_index = 0, blink_frame_gen = 0; //!< the camera frame last seen on screen
	uint32_t blink_settled_seen = 0;                     //!< StillCapture::settled_count() last seen
	bool blink_logged = true;
	// What was actually DRAWN of the running blink (a veil nobody presented is no blink).
	uint32_t blink_frames = 0, blink_dark_frames = 0; //!< frames drawn with a veil; with at least half the peak
	float blink_max_veil = 0;
	int64_t blink_last_ns = 0, blink_max_gap_ns = 0, blink_press_ns = 0, blink_first_dark_ns = 0;
	std::atomic<uint32_t> g_thumb_serial{0};             //!< one per new capture thumbnail (it pops in the rail)
	VideoRecorder g_video;
	VideoVulkanCaps g_video_caps;
	bool g_capture_ready = false;
	bool g_record_after_audio_answer = false; //!< the first video start waits for the RECORD_AUDIO answer
	//! A record press during the move to shared memory (Video mode on a GPU-buffer
	//! stream): started by the first CPU frame, never dropped (gpu_frames.h).
	PendingRecord g_record_pending;
	ConvergenceSnapshot g_frame_conv;          //!< this frame's convergence, of the shown stream
	uint32_t g_last_cuts = 0;
	uint64_t g_frame_conv_gen = 0;             //!< the stream g_frame_conv belongs to
	int64_t notice_until_ns = 0;
	// Capture waits for the two lenses (src/pair_sync.h): a source may publish
	// frames before it lined them up; a press in that time is carried out when
	// they are (or when the source turns out not to line them up).
	PairSync g_sync;
	bool shutter_deferred = false;
	int64_t shutter_deferred_ns = 0;
	uint64_t shutter_deferred_gen = 0;
	float idle_fps = 0, rec_fps_sum = 0;       //!< viewfinder rate before / while recording
	uint32_t rec_fps_n = 0;
	float rec_fps_before = 0;
	int64_t rec_cost_t0 = 0, rec_cost_ns = 0;
	uint32_t rec_cost_n = 0;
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
	std::atomic<uint32_t> g_reticle_serial{0};
	std::atomic<bool> g_viewer_tracked{false};
	std::mutex g_ui_mutex;
	UiInputs g_ui_inputs; //!< the frame's UI state (HUD text reads it)

	std::atomic<ANativeWindow *> g_window{nullptr};

	// ---- values from the UI thread ----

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
	// Per-run replacements for what used to be function statics.
	uint64_t geometry_seq_pushed = 0;
	float comfort_front = -1, comfort_behind = -1;
	int64_t comfort_last_push = 0;
	bool comfort_logged = false;
	uint64_t dump_frame = 0;
	int64_t fps_t0 = 0;
	int64_t prof_wait = 0, prof_fence = 0, prof_prepare = 0, prof_submit = 0, prof_end = 0; //!< ns, per 2 s
	/*
	 * Camera frame -> handed to the runtime, per 2 s (the viewfinder line): for
	 * each camera frame, at the first render frame that shows it, the time from
	 * its capture stamp (start of exposure, CLOCK_MONOTONIC) to the moment the
	 * render thread picked it up, and to the return of that frame's xrEndFrame.
	 */
	uint64_t lat_shown_index = 0;
	int64_t lat_pending_cap_ns = 0;
	std::vector<float> lat_pick_ms, lat_end_ms;
	uint32_t fps_frames = 0;
	int64_t facing_prop_checked = 0;
	std::string facing_prop_seen;
	// Frame loop health and recovery.
	std::atomic<uint64_t> g_frames_presented{0}; //!< the camera worker waits on it (connection_gate.h)
	uint32_t frame_failures = 0;
	bool g_loss = false;              //!< instance / session lost: rebuild with back-off
	uint32_t bringup_failures = 0;
	int64_t next_bringup_ns = 0;
	bool camera_detached = false;     //!< the camera worker was stuck in a runtime call at tear-down
	ANativeWindow *g_window_ref = nullptr; //!< our own reference to the window the session uses
	std::atomic<bool> g_finished{false};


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
		std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "DXR Camera");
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
		// Vulkan 1.1 where the runtime allows it: Review imports decoded clip
		// frames through a Y'CbCr conversion (core in 1.1).
		{
			uint32_t loader = VK_API_VERSION_1_0;
			vkEnumerateInstanceVersion(&loader);
			const XrVersion v11 = XR_MAKE_VERSION(1, 1, 0);
			if (g_vk_version < v11 && reqs.maxApiVersionSupported >= v11 && loader >= VK_API_VERSION_1_1) {
				g_vk_version = v11;
			}
		}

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
		app.pApplicationName = "DXR Camera";
		app.apiVersion = VK_MAKE_VERSION(XR_VERSION_MAJOR(g_vk_version), XR_VERSION_MINOR(g_vk_version), 0);
		VkInstanceCreateInfo vci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		vci.pApplicationInfo = &app;
		// The video encoder's input Surface is drawn with a Vulkan swapchain.
		std::vector<const char *> iexts;
		{
			uint32_t n = 0;
			vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
			std::vector<VkExtensionProperties> ip(n);
			vkEnumerateInstanceExtensionProperties(nullptr, &n, ip.data());
			bool surf = false, asurf = false;
			for (const auto &e : ip) {
				surf = surf || std::strcmp(e.extensionName, VK_KHR_SURFACE_EXTENSION_NAME) == 0;
				asurf = asurf || std::strcmp(e.extensionName, "VK_KHR_android_surface") == 0;
			}
			if (surf && asurf) {
				iexts = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_android_surface"};
				g_video_caps.surface = true;
			}
		}
		vci.enabledExtensionCount = (uint32_t)iexts.size();
		vci.ppEnabledExtensionNames = iexts.data();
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
		std::vector<const char *> dexts;
		{
			uint32_t n = 0;
			vkEnumerateDeviceExtensionProperties(g_vk.phys, nullptr, &n, nullptr);
			std::vector<VkExtensionProperties> dp(n);
			vkEnumerateDeviceExtensionProperties(g_vk.phys, nullptr, &n, dp.data());
			for (const auto &e : dp) {
				if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
					g_video_caps.swapchain = true;
				} else if (std::strcmp(e.extensionName, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME) == 0) {
					g_video_caps.display_timing = true;
				}
			}
			// Review's clips: the decoder's hardware buffers imported (no CPU copy).
			// Needs Vulkan 1.1 (Y'CbCr conversion), the AHB extension and the
			// foreign queue family; the CPU path otherwise.
			bool ahb = false, foreign = false;
			for (const auto &e : dp) {
				ahb = ahb || std::strcmp(e.extensionName, "VK_ANDROID_external_memory_android_hardware_buffer") == 0;
				foreign = foreign || std::strcmp(e.extensionName, "VK_EXT_queue_family_foreign") == 0;
			}
			VkPhysicalDeviceProperties pp;
			vkGetPhysicalDeviceProperties(g_vk.phys, &pp);
			if (ahb && foreign && pp.apiVersion >= VK_API_VERSION_1_1 && g_vk_version >= XR_MAKE_VERSION(1, 1, 0)) {
				VkPhysicalDeviceSamplerYcbcrConversionFeatures yf = {
				    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
				VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
				f2.pNext = &yf;
				vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
				if (yf.samplerYcbcrConversion) {
					dexts.push_back("VK_ANDROID_external_memory_android_hardware_buffer");
					dexts.push_back("VK_EXT_queue_family_foreign");
					g_vk.ahb_import = true;
				}
			}
			// Camera frames in hardware buffers (XR_DXR_stereo_camera v9): their
			// acquire / release fences are sync_files, waited and signalled on the GPU.
			bool sem_fd = false;
			for (const auto &e : dp) {
				sem_fd = sem_fd || std::strcmp(e.extensionName, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) == 0;
			}
			if (g_vk.ahb_import && sem_fd) {
				VkPhysicalDeviceExternalSemaphoreInfo si = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
				si.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
				VkExternalSemaphoreProperties sp = {VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
				vkGetPhysicalDeviceExternalSemaphoreProperties(g_vk.phys, &si, &sp);
				g_vk.sync_fd_import = (sp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT) != 0;
				g_vk.sync_fd_export = (sp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) != 0;
				if (g_vk.sync_fd_import || g_vk.sync_fd_export) {
					dexts.push_back(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
				}
			}
			if (g_video_caps.surface && g_video_caps.swapchain) {
				dexts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
				if (g_video_caps.display_timing) {
					dexts.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
				}
			} else {
				g_video_caps.display_timing = false;
			}
		}
		dci.enabledExtensionCount = (uint32_t)dexts.size();
		dci.ppEnabledExtensionNames = dexts.data();
		VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr_on = {
		    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
		ycbcr_on.samplerYcbcrConversion = VK_TRUE;
		if (g_vk.ahb_import) {
			dci.pNext = &ycbcr_on;
		}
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
		g_video_caps.instance = g_vk_instance;
		LOGW("vulkan: API %u.%u, clip frames %s; sync_file semaphores: import %s, export %s",
		     XR_VERSION_MAJOR(g_vk_version), XR_VERSION_MINOR(g_vk_version),
		     g_vk.ahb_import ? "imported as hardware buffers" : "copied (no hardware-buffer import)",
		     g_vk.sync_fd_import ? "yes" : "no", g_vk.sync_fd_export ? "yes" : "no");
		return true;
	}

	WinRect
	window_rect()
	{
		std::lock_guard<std::mutex> lk(g_rect_mutex);
		return g_rect;
	}

	/*!
	 * The screen topology rule for the open stream (view_math.h
	 * stereo_screen_class): the class in which its baseline is horizontal,
	 * published for the activity, which asks for that orientation.
	 */
	void
	publish_required_class(const CameraStats &cs)
	{
		if (!cs.open) {
			return; // keep the last one: no stream, nothing to turn for
		}
		const bool natural_portrait = g_natural_portrait.load();
		const uint32_t ew = cs.mode.w ? cs.mode.w : cs.camera.eye_w, eh = cs.mode.w ? cs.mode.h : cs.camera.eye_h;
		const int32_t so =
		    effective_frame_orientation(cs.camera.orientation_deg, ew, eh, cs.streaming_facing, natural_portrait);
		const int want = (int)stereo_screen_class(so, natural_portrait);
		if (g_required_class.exchange(want) != want) {
			LOGW("screen topology: %s camera, eye %ux%u, frame orientation %d (%s), natural %s: baseline along the "
			     "natural %s axis -> %s",
			     cs.streaming_facing == Facing::Front ? "front" : "rear", ew, eh, (int)so,
			     cs.camera.orientation_deg < 0 ? "unknown: the eye's long axis follows the device's" : "reported",
			     natural_portrait ? "portrait" : "landscape", (so == 0 || so == 180) ? "x" : "y",
			     want == (int)ScreenClass::Portrait ? "portrait" : "landscape");
		}
	}

	/*!
	 * Once per screen class the screen settles in: what the runtime reports
	 * there (modes, display, the located eyes), so the log says whether 3D is
	 * offered in that orientation and which way the eyes are apart.
	 */
	void
	check_3d_in_class(ScreenClass screen, const XrView *views, uint32_t located, const Mode &m)
	{
		const int64_t t = mono_ns();
		if ((int)screen != g_class_seen) {
			g_class_seen = (int)screen;
			g_class_since_ns = t;
		}
		// 3 s in the class: the rotation, the runtime's re-layout and the
		// tracker have settled.
		if ((int)screen == g_checked_class || t - g_class_since_ns < 3000000000LL) {
			return;
		}
		g_checked_class = (int)screen;
		enumerate_modes();
		const Mode &now = active_mode();
		float dx = 0, dy = 0, dz = 0;
		if (located >= 2) {
			dx = views[1].pose.position.x - views[0].pose.position.x;
			dy = views[1].pose.position.y - views[0].pose.position.y;
			dz = views[1].pose.position.z - views[0].pose.position.z;
		}
		LOGW("3D check in %s: mode %s (%u views, tiles %ux%u), %u located views, right - left eye %+.4f %+.4f %+.4f m, "
		     "fov L %.3f/%.3f R %.3f/%.3f, viewer %s, atlas for %s",
		     screen == ScreenClass::Portrait ? "portrait" : "landscape", now.name, now.views, now.cols, now.rows,
		     located, dx, dy, dz, located >= 1 ? views[0].fov.angleLeft : 0.0f,
		     located >= 1 ? views[0].fov.angleRight : 0.0f, located >= 2 ? views[1].fov.angleLeft : 0.0f,
		     located >= 2 ? views[1].fov.angleRight : 0.0f, g_viewer_tracked.load() ? "tracked" : "not tracked",
		     g_atlas_classes == (kClassLandscape | kClassPortrait)
		         ? "both"
		         : (g_atlas_classes == kClassPortrait ? "portrait" : "landscape"));
		(void)m;
	}

	//! The class the screen is in now: the window's panel extent (current
	//! rotation) when known, else the display rotation.
	ScreenClass
	screen_class_now(const WinRect &wr) const
	{
		if (wr.pw > 0 && wr.ph > 0) {
			return wr.ph > wr.pw ? ScreenClass::Portrait : ScreenClass::Landscape;
		}
		return screen_class_of((uint32_t)g_rotation.load(), g_natural_portrait.load());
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
		enumerate_modes();
		LOGW("display %ux%u px, %.3fx%.3f m; view config %d, max %u views", g_panel_w, g_panel_h, g_panel_w_m,
		     g_panel_h_m, (int)g_view_config, g_max_views);
	}

	//! The runtime's rendering modes (again after a rotation: a mode's view
	//! size may follow the orientation). Logs each one.
	void
	enumerate_modes()
	{
		if (g_enum_modes == nullptr) {
			return;
		}
		uint32_t mc = 0;
		if (XR_FAILED(g_enum_modes(g_session, 0, &mc, nullptr)) || mc == 0) {
			return;
		}
		mc = std::min(mc, kMaxViews);
		XrDisplayRenderingModeInfoDXR m[kMaxViews];
		for (auto &x : m) {
			x = {XR_TYPE_DISPLAY_RENDERING_MODE_INFO_DXR};
		}
		if (XR_FAILED(g_enum_modes(g_session, mc, &mc, m))) {
			return;
		}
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
			LOGW("mode [%u] %s views=%u tiles=%ux%u scale=%.2fx%.2f view %ux%u px, hardware 3D %d, active=%d",
			     m[i].modeIndex, g_modes[i].name, g_modes[i].views, g_modes[i].cols, g_modes[i].rows, g_modes[i].sx,
			     g_modes[i].sy, m[i].viewWidthPixels, m[i].viewHeightPixels, (int)m[i].hardwareDisplay3D,
			     (int)m[i].isActive);
		}
	}

	const Mode &
	active_mode()
	{
		static const Mode kDefault;
		const uint32_t i = g_mode.load();
		return (g_mode_count == 0 || i >= g_mode_count) ? kDefault : g_modes[i];
	}

	std::vector<ModeGrid> mode_grids() const
	{
		std::vector<ModeGrid> g;
		for (uint32_t i = 0; i < g_mode_count; i++) {
			g.push_back(ModeGrid{g_modes[i].cols, g_modes[i].rows, g_modes[i].sx, g_modes[i].sy});
		}
		return g;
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
		// The atlas holds every mode's tile grid in each screen class a listed
		// camera needs (screen_layout.h): never recreated on rotation.
		const bool natural_portrait = g_natural_portrait.load();
		const uint32_t now_class =
		    screen_class_of((uint32_t)g_rotation.load(), natural_portrait) == ScreenClass::Portrait ? kClassPortrait
		                                                                                           : kClassLandscape;
		const std::vector<ListedCamera> cams =
		    g_has_camera ? list_cameras_for_layout(g_instance, g_system) : std::vector<ListedCamera>();
		g_atlas_classes = needed_screen_classes(cams, natural_portrait, now_class);
		// Before any camera is open (and before a consent dialog): the class the
		// listed cameras all need, so a first launch does not start in the other
		// one and turn once the stream opens. The open stream still decides
		// (publish_required_class); cameras needing both classes leave it to it.
		if (g_required_class.load() < 0) {
			const int start = start_screen_class(needed_screen_classes(cams, natural_portrait, 0));
			if (start >= 0) {
				g_required_class = start;
				LOGW("screen topology: the listed camera(s) need %s: asking for it before a camera opens",
				     start == (int)ScreenClass::Portrait ? "portrait" : "landscape");
			}
		}
		const uint32_t big = std::max(g_panel_w, g_panel_h), small = std::min(g_panel_w, g_panel_h);
		const Extent ext = atlas_extent(mode_grids(), big, small, g_atlas_classes);
		const uint32_t aw = ext.w, ah = ext.h;
		LOGW("atlas for %s (%zu listed camera(s), natural %s)",
		     g_atlas_classes == (kClassLandscape | kClassPortrait)
		         ? "landscape and portrait"
		         : (g_atlas_classes == kClassPortrait ? "portrait" : "landscape"),
		     cams.size(), natural_portrait ? "portrait" : "landscape");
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
		uint64_t gen = 0;
		int64_t cost_sum = 0;
		uint32_t cost_n = 0;
		while (!g_conv_quit) {
			const int64_t t0 = mono_ns();
			LumaPair l = g_pairs.latest_luma();
			if (l.left != nullptr && l.stream_generation != gen) {
				// The first frame of a new stream (another camera, a reopen): the
				// rule starts over on THIS camera's pictures, never the last one's.
				gen = l.stream_generation;
				g_conv.reset(gen);
				last_index = 0;
			}
			const uint32_t rot = g_upright_rot.load();
			if (l.left != nullptr && l.frame_index != last_index &&
			    upright_grids(l.left, l.right, l.pitch, l.eye_w, l.eye_h, rot, gl.data(), gr.data())) {
				last_index = l.frame_index;
				if (!gpu_conv_logged && g_pairs.using_gpu()) {
					gpu_conv_logged = true;
					LOGW("convergence: measuring on the GPU luma (%ux%u per eye, frame %llu)", l.eye_w, l.eye_h,
					     (unsigned long long)l.frame_index);
				}
				g_conv.probe(gl.data(), gr.data(), (uint64_t)mono_ns());
				cost_sum += mono_ns() - t0;
				if (++cost_n == 50) {
					LOGI("convergence: probe cost %.2f ms (grids + estimate + meter's wide near search %.2f ms + filter)",
					     cost_sum / 50 / 1e6, g_conv.status().wide_ms);
					cost_sum = 0;
					cost_n = 0;
				}
			}
			focus_step();
			const int64_t spent = mono_ns() - t0;
			const int64_t period = 100000000LL;
			if (spent < period) {
				usleep((useconds_t)((period - spent) / 1000));
			}
		}
	}

	// ============================================================================
	// Focus: the stereo autofocus, ten steps a second on the convergence worker.
	// ============================================================================

	static LensState
	lens_state_of(uint32_t s)
	{
		switch (s) {
		case 1: return LensState::Searching;
		case 2: return LensState::Locked;
		case 3: return LensState::Fixed;
		case 4: return LensState::Failed;
		default: return LensState::Unknown;
		}
	}

	void
	focus_step()
	{
		const CameraStats cs = g_camera->stats();
		const double t = (double)mono_ns() / 1e9;
		std::lock_guard<std::mutex> lk(g_focus_mutex);
		if (cs.stream_generation != focus_generation) {
			// A new stream: the lens is at the camera's default; caps may differ.
			focus_generation = cs.stream_generation;
			FocusCaps fc;
			fc.can_focus = cs.caps.can_focus();
			fc.nearest_d = cs.caps.nearest_d;
			fc.default_d = cs.caps.default_d;
			fc.calibration = cs.caps.focus_calibration == 0   ? FocusCalibration::Uncalibrated
			                 : cs.caps.focus_calibration == 2 ? FocusCalibration::Calibrated
			                                                  : FocusCalibration::Approximate;
			g_focus.set_caps(fc);
			g_focus.reset(t);
			g_wish.focus = false; // the lens starts at the camera's default
			g_wish.metering = false;
			g_camera->set_controls(g_wish); // exposure compensation carries over
			focus_sharp_index = 0;
			LOGW("focus: %s camera: %s (nearest %.2f D, default %.3f D, calibration %u, controls 0x%llx, EV %s)",
			     cs.streaming_facing == Facing::Front ? "front" : "rear",
			     fc.can_focus ? "the app drives the lens (Linked / Lock / Manual)" : "fixed focus or no controls",
			     fc.nearest_d, fc.default_d, cs.caps.focus_calibration, (unsigned long long)cs.caps.controls,
			     cs.caps.has_ev() ? "yes" : "no");
		}
		if (!cs.caps.can_focus() || !cs.streaming) {
			if (g_conv.manual()) {
				g_conv.set_manual(false);
			}
			return;
		}
		FocusParams fp = g_focus.params();
		const bool refine = sysprop("debug.dxrcam.focus_refine") != "0"; // the switch, if it misbehaves
		if (fp.refine != refine) {
			fp.refine = refine;
			g_focus.set_params(fp);
			LOGW("focus: contrast refinement %s", refine ? "on" : "OFF (debug.dxrcam.focus_refine=0)");
		}

		FocusInput in;
		in.t = t;
		const ConvStatus st = g_conv.status();
		const bool conv_valid = g_conv_valid.load();
		const float c = g_applied_conv.load();
		// The subject: the tracked tap block's own disparity, else the filtered
		// convergence (the screen plane) while the rule has a confident estimate.
		float subject_disp = 0;
		if (st.mode == ConvMode::Tap) {
			subject_disp = st.screen_d;
			in.have_subject = true;
		} else if (st.mode == ConvMode::Auto && st.measured && conv_valid && !g_conv.manual()) {
			subject_disp = c;
			in.have_subject = true;
		}
		in.subject_d = dioptres_from_disparity(std::max(0.0f, subject_disp), cs.calib);
		in.have_lens = cs.result.has_focus_distance;
		in.lens_d = cs.result.focus_d;
		in.lens_state = cs.result.has_focus_state ? lens_state_of(cs.result.focus_state) : LensState::Unknown;

		// Sharpness: gradient energy on the frame's luma (RAW on the RAW path) of
		// both eyes, a window around the subject (eye width / 8 square), once per frame.
		auto f = g_camera->latest();
		if (f && f->gpu) {
			// GPU frames (spec v9): no CPU pixels. The luma pass reads the windows
			// around the subject (asked for here, read on a later frame); the
			// energy is the same gradient over the same RAW pixels.
			if (f->width >= 32) {
				const uint32_t ew = f->width / 2, eh = f->height;
				const float u = st.mode != ConvMode::Auto ? st.tap_u : 0.5f;
				const float v = st.mode != ConvMode::Auto ? st.tap_v : 0.5f;
				const SubjectPoints sp =
				    subject_points(u, v, g_upright_rot.load(), std::max(0.0f, subject_disp), ew, eh, f->rect.get());
				if (sp.valid) {
					g_gpu_source.request_focus(focus_window(sp.x[0], sp.y[0], ew, eh),
					                           focus_window(sp.x[1], sp.y[1], ew, eh), f->stream_generation);
				}
			}
			GpuFocusPatches fp;
			if (g_gpu_source.take_focus(&fp) && fp.data && fp.win[0].valid && fp.win[1].valid &&
			    fp.frame_index != focus_sharp_index && fp.stream_generation == f->stream_generation) {
				focus_sharp_index = fp.frame_index;
				float e = 0, m = 0;
				size_t off = 0;
				for (uint32_t k = 0; k < 2; k++) {
					const FocusWindow &w = fp.win[k];
					const uint32_t pw = (uint32_t)w.w + 1, ph = (uint32_t)w.h + 1;
					if (off + (size_t)pw * ph > fp.data->size()) {
						break;
					}
					float mk = 0;
					e += gradient_energy(fp.data->data() + off, pw, pw, ph, 0, 0, w.w, w.h, &mk);
					m += 0.5f * mk;
					off += (size_t)pw * ph;
				}
				if (!gpu_focus_logged) {
					gpu_focus_logged = true;
					LOGW("focus: sharpness from the GPU luma (frame %llu, windows %dx%d and %dx%d RAW pixels)",
					     (unsigned long long)fp.frame_index, fp.win[0].w, fp.win[0].h, fp.win[1].w, fp.win[1].h);
				}
				in.have_sharp = true;
				in.sharp_energy = e;
				in.sharp_mean = m;
				in.sharp_capture_t = fp.time.left_ns > 0 ? (double)fp.time.left_ns / 1e9 : t;
				in.sharp_has_lens = fp.result.has_focus_distance;
				in.sharp_lens_d = fp.result.focus_d;
				in.sharp_lens_state =
				    fp.result.has_focus_state ? lens_state_of(fp.result.focus_state) : LensState::Unknown;
			}
		} else if (f && f->time.frame_index != focus_sharp_index && f->width >= 32) {
			focus_sharp_index = f->time.frame_index;
			const uint32_t ew = f->width / 2, eh = f->height;
			const float u = st.mode != ConvMode::Auto ? st.tap_u : 0.5f;
			const float v = st.mode != ConvMode::Auto ? st.tap_v : 0.5f;
			const SubjectPoints sp =
			    subject_points(u, v, g_upright_rot.load(), std::max(0.0f, subject_disp), ew, eh, f->rect.get());
			if (sp.valid) {
				const int half = (int)(ew / 16);
				float e = 0, m = 0;
				for (uint32_t k = 0; k < 2; k++) {
					const int x0 = (int)sp.x[k] - half + (int)(k * ew), y0 = (int)sp.y[k] - half;
					// Clip to the eye's own half.
					const int xa = std::max(x0, (int)(k * ew));
					const int xb = std::min(x0 + 2 * half, (int)((k + 1) * ew) - 1);
					float mk = 0;
					e += gradient_energy(f->data.data(), f->y_pitch, f->width, f->height, xa, y0, xb - xa, 2 * half,
					                     &mk);
					m += 0.5f * mk;
				}
				in.have_sharp = true;
				in.sharp_energy = e;
				in.sharp_mean = m;
				in.sharp_capture_t = f->time.left_ns > 0 ? (double)f->time.left_ns / 1e9 : t;
				// THIS frame's own lens report (not the newest result's).
				in.sharp_has_lens = f->result.has_focus_distance;
				in.sharp_lens_d = f->result.focus_d;
				in.sharp_lens_state =
				    f->result.has_focus_state ? lens_state_of(f->result.focus_state) : LensState::Unknown;
			}
		}
		const FocusRequest r = g_focus.step(in);
		bool push = false;
		if (r.send) {
			g_wish.focus = true;
			g_wish.focus_d = r.dioptres;
			push = true;
		}
		// A tap's metering point, once its subject's own disparity is measured
		// (the tracked block: at a half turn the left eye's point depends on it),
		// or after 1 s on the current plane.
		if (metering_pending && f && cs.caps.has_metering()) {
			const bool measured = st.mode == ConvMode::Tap && st.probes > metering_probe;
			if (measured || t - metering_t > 1.0) {
				metering_pending = false;
				const float d = measured ? st.screen_d : c;
				const uint32_t ew = f->width / 2, eh = f->height;
				const SubjectPoints mp =
				    subject_points(metering_u, metering_v, g_upright_rot.load(), std::max(0.0f, d), ew, eh, f->rect.get());
				if (mp.valid && ew > 0) {
					g_wish.metering = true;
					g_wish.mx = std::min(1.0f, std::max(0.0f, (mp.x[0] + 0.5f) / (float)ew));
					g_wish.my = std::min(1.0f, std::max(0.0f, (mp.y[0] + 0.5f) / (float)eh));
					push = true;
				}
			}
		}
		if (push) {
			g_camera->set_controls(g_wish);
		}
		// Manual: the screen plane follows the focus distance (clamped to the
		// comfort bounds by Convergence; lens units of an UNCALIBRATED lens are
		// no distance: the rule keeps the plane then).
		if (g_focus.mode() == FocusMode::Manual && g_focus.stereo_usable()) {
			g_conv.set_manual(true, disparity_from_dioptres(g_focus.manual_d(), cs.calib));
		} else if (g_conv.manual()) {
			g_conv.set_manual(false);
		}
		const int64_t now = mono_ns();
		if (now - focus_log_t > 2000000000LL) {
			focus_log_t = now;
			const FocusStatus fs = g_focus.status();
			LOGI("focus: mode %u %s, subject %s%.3f D, commanded %.3f D, lens %.3f D (state %u), offset %+.3f D, "
			     "requests %u, sweeps %u kept %u aborted %u, sharpness %.3f, controls %u; exposure %.2f ms ISO %u",
			     (unsigned)fs.mode, focus_phase_name(fs.phase), in.have_subject ? "" : "none ", in.subject_d,
			     fs.commanded_d, in.lens_d, (unsigned)in.lens_state, fs.offset_d, fs.requests, fs.sweeps,
			     fs.sweeps_kept, fs.sweeps_aborted, normalized_sharpness(in.sharp_energy, in.sharp_mean),
			     (unsigned)cs.controls, cs.result.exposure_ns / 1e6, cs.result.iso);
		}
	}

	//! The UI's focus state (render thread).
	UiFocus
	ui_focus(const CameraStats &cs)
	{
		UiFocus u;
		u.camera_focuses = cs.caps.can_focus();
		u.held_elsewhere = cs.controls == ControlState::Held;
		std::lock_guard<std::mutex> lk(g_focus_mutex);
		u.mode = g_focus.mode();
		u.relative = !g_focus.stereo_usable(); // UNCALIBRATED: lens units, not distances
		const FocusStatus fs = g_focus.status();
		if (cs.result.has_focus_distance) {
			u.has_distance = true;
			u.distance_m = metres_from_dioptres(cs.result.focus_d);
		} else if (fs.have_commanded || cs.caps.default_d >= 0) {
			u.has_distance = true;
			u.distance_m = metres_from_dioptres(g_focus.target_d());
		}
		return u;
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
			const XrResult pr = xrPollEvent(g_instance, &ev);
			if (pr == XR_EVENT_UNAVAILABLE) {
				break;
			}
			if (pr != XR_SUCCESS) {
				// Not "no events": the instance is gone (or broken). Rebuild.
				LOGW("xrPollEvent -> %d: rebuilding the instance", (int)pr);
				g_loss = true;
				break;
			}
			g_camera->on_event(ev);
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
				} else if (e->state == XR_SESSION_STATE_EXITING) {
					g_exit = true; // the runtime asks the app to quit
				} else if (e->state == XR_SESSION_STATE_LOSS_PENDING) {
					g_loss = true; // recreate the session (and instance) with back-off, do not quit
				}
			} else if (ev.type == XR_TYPE_EVENT_DATA_RENDERING_MODE_CHANGED_DXR) {
				const auto *e = (const XrEventDataRenderingModeChangedDXR *)&ev;
				if (e->currentModeIndex < g_mode_count) {
					g_mode = e->currentModeIndex;
					LOGW("rendering mode -> %u (%s)", e->currentModeIndex, g_modes[e->currentModeIndex].name);
				}
			} else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
				g_loss = true;
			}
		}
		g_camera->set_gate(g_permission.load(), g_permission_denied.load(), session_visible());
	}

	void
	push_geometry()
	{
		if (g_set_geometry == nullptr) {
			return;
		}
		uint64_t &last = geometry_seq_pushed;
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
		float &front = comfort_front, &behind = comfort_behind;
		int64_t &last_push = comfort_last_push;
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
			bool &logged = comfort_logged;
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
#ifdef DXRCAM_DEBUG_TRIGGERS
		*dump_now = false;
		uint64_t &frame = dump_frame;
		if (++frame % 15 != 0 || g_files_dir.empty()) {
			return;
		}
		const std::string trig = g_files_dir + "/dump_trigger";
		if (access(trig.c_str(), F_OK) != 0) {
			return;
		}
		// A Review command written before the dump must show in it: while one is
		// waiting, or was applied in THIS frame (after this frame's picture was
		// set up), the dump waits for the next poll. (The one stale depth-plane
		// dump of the first tablet run: at 7 fps a poll came every 2 s, and the
		// dump was read before the slider write.)
		const bool review_pending = access((g_files_dir + "/review_trigger").c_str(), F_OK) == 0;
		if (review_pending || review_applied_frame == dump_frame_index) {
			return;
		}
		unlink(trig.c_str());
		*dump_now = true;
		*path = g_files_dir + "/viewfinder_dump.png";
		// RAW path: the whole rectified pair + the raw luma it came from.
		if (g_pairs.using_raw()) {
			g_raw_source.request_dump(g_files_dir);
		}
		// The source pair's luma (the runtime's rectified frame, or the RAW
		// path's small read-back), for comparison with the composed tiles.
		LumaPair l = g_pairs.cached_luma(); // never the worker's remap on the render thread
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
#else
		*dump_now = false; // release build: no dump trigger (compiled out)
		(void)path;
#endif
	}

	// The UI for this frame: touches go to camui FIRST, then its intents are
	// turned into commands (host_intents.h) and carried out here. Render thread.
	void
	run_ui(const UiInputs &inputs, const TileLayout &tl, const WinRect &wr)
	{
		// Always drain: stale input must never pile up or replay (bounded queue too).
		std::deque<camui::TouchEvent> q;
		{
			std::lock_guard<std::mutex> lk(g_touch_mutex);
			q.swap(g_touch_queue);
		}
		const bool reset = g_reset_input.exchange(false);
		if (!g_cam_ui.ready()) {
			return;
		}
		const uint32_t sw = wr.w > 0 ? (uint32_t)wr.w : tl.tile_w, sh = wr.h > 0 ? (uint32_t)wr.h : tl.tile_h;
		g_cam_ui.set_layout(tl.tile_w, tl.tile_h, sw, sh);
		if (reset) {
			g_cam_ui.reset_input();
			q.clear();
		}
		for (const camui::TouchEvent &e : q) {
			g_cam_ui.touch(e);
		}
		// The picture rect as canvas fractions (reticle placement, picture taps).
		float x0, y0, x1, y1;
		g_cam_ui.picture_to_canvas(0, 0, &x0, &y0);
		g_cam_ui.picture_to_canvas(1, 1, &x1, &y1);
		const PictureRect pic{x0, y0, x1 - x0, y1 - y0};
		g_host_ui.depth_plane = g_conv.held() ? camui::DepthPlaneMode::Hold : camui::DepthPlaneMode::FollowSubject;
		camui::State state = to_camui_state(inputs, g_host_ui, pic);
		const double now = (double)mono_ns() / 1e9;
		if (g_review_back.exchange(false) && g_review.is_open()) {
			g_review.back(); // the system back key
		}
		g_review.set_player_available(g_player_stills.load(), g_player_clips.load());
		{
			// The poster's reports, whether Review is open or not (a post outlives the screen).
			std::deque<PostReport> rs;
			{
				std::lock_guard<std::mutex> lk(g_post_mutex);
				rs.swap(g_post_reports);
			}
			for (const PostReport &r : rs) {
				if (r.active) {
					g_review.post_progress(r.label);
				} else {
					g_review.post_finished(r.notice, now);
				}
			}
		}
		if (g_review.is_open()) {
			const WallTime wt = wall_time_now();
			state.screen = camui::Screen::Review;
			state.review = g_review.ui_state(wt.unix_s * 1000, wt.utc_offset_min);
			g_review.on_intents(g_cam_ui.update(state, now), now);
			g_review_open = g_review.is_open();
			return;
		}
		const std::vector<camui::Intent> intents = g_cam_ui.update(state, now);
		if (intents.empty()) {
			return;
		}
		ViewParams vp;
		{
			std::lock_guard<std::mutex> lk(g_view_mutex);
			vp = g_view_params;
		}
		const HostCommands c = apply_intents(intents, vp, pic, &g_host_ui);
		for (const std::string &line : c.log) {
			LOGW("%s", line.c_str());
		}
		if (c.clear_hold) {
			g_conv.hold(false); // a held plane is in the old camera's units
		}
		if (c.flip) {
			g_camera->flip();
		}
		if (c.want_front) {
			g_camera->set_wanted(Facing::Front);
		}
		if (c.card_action) {
			switch (g_camera->card_action()) {
			case CardAction::RequestPermission: g_permission_request = true; break;
			case CardAction::OpenSettings: g_settings_request = true; break;
			default: break;
			}
		}
		if (c.converge_on_tap) {
			g_conv.tap(c.tap_u, c.tap_v);
			g_reticle_serial++;
		}
		apply_focus_commands(c);
		if (c.sizes_changed) {
			if (!save_settings(settings_path(), g_host_ui.sizes)) {
				LOGW("capture sizes: could not be saved to %s", settings_path().c_str());
			}
			g_camera->set_stream_size(g_host_ui.sizes.video);
		}
		if (c.shutter) {
			on_shutter();
		}
		if (c.pause_resume) {
			g_video.pause_resume(mono_ns());
		}
		if (c.open_review) {
			g_review.open(now);
			g_review_open = g_review.is_open();
		}
		if (c.automatic) {
			g_conv.automatic();
		}
		if (c.hold >= 0) {
			g_conv.hold(c.hold == 1);
			float cv = 0;
			if (c.hold == 1 && g_conv.value((uint64_t)mono_ns(), &cv)) {
				// The held plane as a distance: Z = f B / disparity; zero disparity is infinitely far.
				const CameraStats cs = g_camera->stats();
				const float dpx = cv * (float)(cs.calib.valid ? cs.calib.eye_w : cs.camera.eye_w);
				g_host_ui.depth_plane_m = (cs.calib.valid && dpx > 0.5f)
				                              ? cs.calib.fx * cs.calib.baseline_mm / 1000.0f / dpx
				                              : INFINITY;
			}
		}
	}

	//! The UI's focus / exposure commands -> the focus controller and the camera.
	void
	apply_focus_commands(const HostCommands &c)
	{
		const double t = (double)mono_ns() / 1e9;
		const CameraStats cs = g_camera->stats();
		std::lock_guard<std::mutex> lk(g_focus_mutex);
		bool push = false;
		if (c.focus_mode >= 0) {
			g_focus.set_mode((FocusMode)c.focus_mode, t);
			g_camera->retry_controls(); // the user acted: try again if they were held
		}
		if (c.focus_distance) {
			g_focus.set_manual(dioptres_from_metres(c.focus_m), t, c.focus_final);
		}
		if (c.exposure && cs.caps.has_ev()) {
			// A drag sends at most four values a second; the value it ends on
			// always goes out (trailing edge: flush_controls() every frame).
			g_wish.ev = true;
			g_wish.ev_value = c.ev;
			push = ev_limit.offer(t, c.exposure_final) || push;
		}
		if (c.focus_on_tap) {
			g_focus.tap(t);
			g_camera->retry_controls();
			// The metering point goes out from focus_step() once the tapped
			// subject's own disparity is measured (the convergence tracker).
			metering_pending = true;
			metering_u = c.tap_u;
			metering_v = c.tap_v;
			metering_probe = g_conv.status().probes;
			metering_t = t;
		}
		if (push) {
			g_camera->set_controls(g_wish);
		}
	}

	//! Trailing edge of the rate-limited controls (render thread, every frame).
	void
	flush_controls()
	{
		std::lock_guard<std::mutex> lk(g_focus_mutex);
		if (ev_limit.due((double)mono_ns() / 1e9)) {
			g_camera->set_controls(g_wish);
		}
	}

	// Around a camera switch: one line per frame while the frame shown and the
	// camera's state disagree (bounded), saying what is drawn and what the old
	// frame loop (geometry from the camera's state) would have drawn instead.
	uint64_t trace_gen = 0;
	uint32_t trace_lines = 0;
	uint32_t trace_new_frames = 0;

	// ---- the picture's brightness around a camera switch (render thread) ----
	// The frame loop never shows black between two cameras: the closed stream's
	// last frame stays, dimmed and flat (CameraStream::held()), and the new
	// camera's picture rises from that dim (or from black, at the app's start).
	static constexpr float kHeldGain = 0.38f;  //!< how bright a held frame is drawn
	static constexpr double kDimS = 0.12;      //!< live -> held
	static constexpr double kRiseS = 0.20;     //!< held (or black) -> live, a full 0 -> 1
	float picture_gain = 0.0f; //!< nothing was on screen yet: the first picture fades in
	int64_t picture_gain_ns = 0;
	bool held_logged = false;
	int64_t held_since_ns = 0;
	void
	picture_gain_step(bool have_pair, bool held)
	{
		const int64_t now = mono_ns();
		const double dt = picture_gain_ns != 0 ? std::min(0.1, (double)(now - picture_gain_ns) / 1e9) : 0.0;
		picture_gain_ns = now;
		if (!have_pair) {
			picture_gain = 0.0f; // nothing drawn: whatever comes next fades in
		} else if (held) {
			picture_gain = std::max(kHeldGain, picture_gain - (float)(dt / kDimS) * (1.0f - kHeldGain));
		} else {
			picture_gain = std::min(1.0f, picture_gain + (float)(dt / kRiseS));
		}
		// One WARN per switch: how long the held frame stood in for the camera.
		if (held && !held_logged) {
			held_logged = true;
			held_since_ns = now;
		} else if (!held && held_logged) {
			held_logged = false;
			LOGW("camera switch: the last frame was held for %.0f ms (dimmed, flat), then %s",
			     (double)(now - held_since_ns) / 1e6,
			     have_pair ? "the new camera's picture came in" : "nothing was left to show");
		}
	}
	void
	trace_flip(const RectifiedStereoPair &pair, const CameraStats &cs, bool conv_valid, float conv)
	{
		if (pair.id.generation != trace_gen) {
			trace_gen = pair.id.generation;
			trace_lines = 0;
			trace_new_frames = 0;
		}
		// The first frames of a stream: which convergence they get, and what the
		// old loop (the rule's value whatever stream it measured) would have used.
		if (trace_new_frames < 12) {
			trace_new_frames++;
			float old_c = 0.0f;
			const bool old_cv = g_conv.value((uint64_t)mono_ns(), &old_c);
			// One WARN as a stream's first frame shows, INFO after (CLAUDE.md: no per-frame WARN).
			__android_log_print(
			    trace_new_frames == 1 ? ANDROID_LOG_WARN : ANDROID_LOG_INFO, "displayxr_camera",
			    "flip trace: stream %llu (%s, %ux%u per eye, orientation %d) frame %llu: convergence %s %.4f | the "
			     "old loop would apply %.4f",
			     (unsigned long long)pair.id.generation, pair.id.facing == Facing::Front ? "front" : "rear",
			     pair.eye_w, pair.eye_h, (int)pair.id.orientation_deg, (unsigned long long)pair.time.frame_index,
			     conv_valid ? "measured" : "none yet", conv_valid ? conv : 0.0f, old_cv ? old_c : 0.0f);
		}
		const bool disagree = cs.facing != pair.id.facing || cs.stream_generation != pair.id.generation ||
		                      cs.camera.orientation_deg != pair.id.orientation_deg;
		if (!disagree || trace_lines >= 12) {
			return;
		}
		trace_lines++;
		float old_c = 0.0f;
		const bool old_cv = g_conv.value((uint64_t)mono_ns(), &old_c);
		const uint32_t rot = upright_rotation(pair.id.orientation_deg, (uint32_t)g_rotation.load(), pair.id.facing,
		                                      g_natural_portrait.load(), pair.eye_w, pair.eye_h);
		const uint32_t old_rot =
		    upright_rotation(cs.camera.orientation_deg, (uint32_t)g_rotation.load(), cs.facing, g_natural_portrait.load(),
		                     cs.mode.w ? cs.mode.w : cs.camera.eye_w, cs.mode.w ? cs.mode.h : cs.camera.eye_h);
		__android_log_print(trace_lines == 1 ? ANDROID_LOG_WARN : ANDROID_LOG_INFO, "displayxr_camera",
		     "flip trace: frame %llu of stream %llu (%s): drawn mirror %d turn %u conv %.4f | camera now wants %s "
		     "(stream %llu): the old loop would draw mirror %d turn %u conv %.4f",
		     (unsigned long long)pair.time.frame_index, (unsigned long long)pair.id.generation,
		     pair.id.facing == Facing::Front ? "front" : "rear", (int)(pair.id.facing == Facing::Front), rot,
		     conv_valid ? conv : 0.0f, cs.facing == Facing::Front ? "front" : "rear",
		     (unsigned long long)cs.stream_generation, (int)(cs.facing == Facing::Front), old_rot,
		     old_cv ? old_c : 0.0f);
	}

	// ============================================================================
	// Capture (stage 3): stills and video, src/still_capture.* src/video_recorder.*
	// ============================================================================

	//! The moment of the shutter, from the frame on screen's OWN stream.
	bool
	make_shot(ShotContext *ctx)
	{
		ctx->frame = g_camera->latest();
		if (!ctx->frame || !ctx->frame->id.valid) {
			return false;
		}
		ctx->cs = g_camera->stats();
		ctx->cs_matches = ctx->cs.stream_generation == ctx->frame->id.generation;
		if (g_frame_conv_gen == ctx->frame->id.generation) {
			ctx->conv = g_frame_conv;
		}
		ctx->rotation_cw = upright_rotation(ctx->frame->id.orientation_deg, (uint32_t)g_rotation.load(),
		                                    ctx->frame->id.facing, g_natural_portrait.load(), ctx->frame->width / 2,
		                                    ctx->frame->height);
		ctx->time = wall_time_now();
		ctx->t_ns = mono_ns();
		// What is stored is what the viewfinder framed (capture_settings.h): cut
		// to the screen's shape when the viewfinder fills it, else the whole picture.
		const bool photo_mode = g_host_ui.mode == camui::Mode::Photo;
		const float canvas_aspect =
		    g_host_ui.canvas_h > 0 ? (float)g_host_ui.canvas_w / (float)g_host_ui.canvas_h : 0.0f;
		ctx->crop_aspect = capture_crop_aspect(g_host_ui.sizes, photo_mode, canvas_aspect);
		return true;
	}

	void
	start_recording()
	{
		ShotContext ctx;
		std::string why;
		const bool have = make_shot(&ctx);
		if (!have || ctx.frame->gpu) {
			// Video mode moves a GPU-buffer stream to shared memory (recording reads
			// CPU frames); a press during that switch waits for its first frame.
			g_camera->set_cpu_frames_needed(true);
			if (!g_record_pending.pending()) {
				g_record_pending.press((double)mono_ns() / 1e9);
				g_feedback = (int)CaptureFeedback::RecordingStarted; // the press is taken (review #18)
				LOGW("video: the press waits for the stream (%s)",
				     have ? "moving from GPU buffers to shared memory" : "no camera picture yet");
			}
			return;
		} else {
			rec_fps_before = idle_fps;
			rec_fps_sum = 0;
			rec_fps_n = 0;
			// A clip always fills the screen, whatever the picture shape.
			ctx.crop_aspect = capture_crop_aspect(g_host_ui.sizes, false,
			                                      g_host_ui.canvas_h > 0
			                                          ? (float)g_host_ui.canvas_w / (float)g_host_ui.canvas_h
			                                          : 0.0f);
			if (g_video.start(ctx, ctx.frame->width / 2, ctx.frame->height, g_audio_granted.load(), &why)) {
				g_feedback = (int)CaptureFeedback::RecordingStarted; // at the press (review #18)
				return;
			}
		}
		LOGW("video: NOT started: %s", why.c_str());
		g_feedback = (int)CaptureFeedback::Failed;
	}

	void
	stop_recording(const char *why)
	{
		const VideoRecorder::State st = g_video.state();
		if (st != VideoRecorder::State::Recording && st != VideoRecorder::State::Paused &&
		    st != VideoRecorder::State::Starting) {
			return;
		}
		if (!g_video.stop(why)) {
			return; // already stopping (review 2 #6: once, not every tick)
		}
		LOGW("video: stop (%s); viewfinder %.1f fps before recording, %.1f fps while recording (mean of %u windows)",
		     why, rec_fps_before, rec_fps_n ? rec_fps_sum / rec_fps_n : 0.0f, rec_fps_n);
		g_feedback = (int)CaptureFeedback::RecordingStopped;
	}

	//! Every frame (render thread): the newest camera frame into g_sync, and a
	//! press that waited for the lenses is carried out once they are lined up.
	void
	sync_observe()
	{
		const int64_t now = mono_ns();
		auto lf = g_camera->latest();
		if (lf && lf->id.valid) {
			g_sync.on_frame(lf->id.generation, lf->time.frame_index, now, lf->result.has_eye_times,
			                lf->result.eye_ns[1] - lf->result.eye_ns[0]);
		}
		if (!shutter_deferred) {
			return;
		}
		if (g_sync.generation() != shutter_deferred_gen) {
			shutter_deferred = false; // another camera now: the press was for the one that is gone
			LOGW("capture: the press that waited for the lenses is dropped (the camera changed)");
			return;
		}
		if (!g_sync.settling(now)) {
			shutter_deferred = false;
			LOGW("capture: the press waited %.0f ms for the camera's two lenses (now %.3f ms apart)",
			     (double)(now - shutter_deferred_ns) / 1e6, (double)g_sync.gap_ns() / 1e6);
			on_shutter();
		}
	}

	void
	on_shutter()
	{
		if (!g_capture_ready) {
			LOGW("capture: not available (no storage directory or no GPU pass)");
			return;
		}
		// A press that starts a capture (a photo, a recording) while the camera's
		// two lenses are not lined up yet waits for them (sync_observe).
		const bool starts = g_host_ui.mode == camui::Mode::Photo || g_video.state() == VideoRecorder::State::Idle;
		if (starts && g_sync.settling(mono_ns())) {
			if (!shutter_deferred) {
				shutter_deferred = true;
				shutter_deferred_ns = mono_ns();
				shutter_deferred_gen = g_sync.generation();
				LOGW("capture: the camera's two lenses are not lined up yet (eyes exposed %.3f ms apart): the %s "
				     "waits for them",
				     (double)g_sync.gap_ns() / 1e6, g_host_ui.mode == camui::Mode::Photo ? "photo" : "recording");
				g_host_ui.notice = kLensSyncNotice;
				notice_until_ns = mono_ns() + 1500000000LL;
			}
			return;
		}
		if (g_host_ui.mode == camui::Mode::Photo) {
			if (!g_still.can_shoot()) {
				// kMaxPendingStills outstanding: say so, take nothing (still_logic.h).
				LOGW("still: %d photos outstanding: shutter refused", g_still.pending());
				g_host_ui.notice = kStillQueueFullNotice;
				notice_until_ns = mono_ns() + 2000000000LL;
				return;
			}
			ShotContext ctx;
			if (!make_shot(&ctx)) {
				LOGW("still: NOT taken: no camera picture yet");
				g_feedback = (int)CaptureFeedback::Failed;
				return;
			}
			{
				std::lock_guard<std::mutex> lk(g_ui_mutex);
				ctx.full_resolution = effective_photo_size(g_host_ui.sizes, g_ui_inputs.sizes) == PhotoSize::Full;
			}
			if (g_still.shoot(ctx)) {
				g_feedback = (int)CaptureFeedback::StillTaken; // sound + tap at the press (review #18)
				g_blink.press((double)mono_ns() / 1e9);        // and the viewfinder closes, drawn from the next frame
				blink_logged = false;
				blink_frames = blink_dark_frames = 0;
				blink_max_veil = 0;
				blink_max_gap_ns = blink_first_dark_ns = 0;
				blink_press_ns = blink_last_ns = mono_ns();
			}
			return;
		}
		switch (g_video.state()) {
		case VideoRecorder::State::Starting:
		case VideoRecorder::State::Recording:
		case VideoRecorder::State::Paused: stop_recording("the shutter"); break;
		case VideoRecorder::State::Finishing: LOGW("video: the previous clip is still being saved"); break;
		case VideoRecorder::State::Idle:
			if (g_record_pending.pending()) {
				// The shutter toggles: a second press while the first waits for the stream.
				g_record_pending.cancel();
				LOGW("video: the waiting press is cancelled (the shutter again)");
				g_feedback = (int)CaptureFeedback::RecordingStopped;
				break;
			}
			if (!g_audio_decided.load() && !g_audio_granted.load()) {
				// First video start: ask for the microphone; record once answered
				// (with sound if granted, silent if refused).
				g_audio_request = true;
				g_record_after_audio_answer = true;
				LOGW("video: asking for RECORD_AUDIO first");
			} else {
				start_recording();
			}
			break;
		}
	}

	//! Debug (no person at the device): `echo photo|video|pause|front|rear > files/capture_trigger`:
	//! photo / video press the shutter in that mode (video toggles start / stop), as a tap
	//! would; front / rear choose the camera, as the flip button does.
	uint32_t capture_trigger_frame = 0;
	void
	poll_capture_trigger()
	{
#ifdef DXRCAM_DEBUG_TRIGGERS
		// Debuggable builds only (review 2 #8): a release build ignores the file.
		if (!g_debuggable.load() || ++capture_trigger_frame % 15 != 0 || g_files_dir.empty()) {
			return;
		}
		const std::string trig = g_files_dir + "/capture_trigger";
		FILE *f = std::fopen(trig.c_str(), "rb");
		if (f == nullptr) {
			return;
		}
		char buf[32] = {0};
		const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
		std::fclose(f);
		unlink(trig.c_str());
		std::string cmd(buf, n);
		while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == ' ')) {
			cmd.pop_back();
		}
		LOGW("debug: capture trigger \"%s\"", cmd.c_str());
		const bool recording = g_video.state() != VideoRecorder::State::Idle;
		if (cmd == "pause") {
			g_video.pause_resume(mono_ns());
			return;
		}
		if ((cmd == "front" || cmd == "rear") && !recording) {
			const Facing f = cmd == "front" ? Facing::Front : Facing::Rear;
			// As the flip button (can_flip): a facing the runtime does not list is
			// not asked for, so the working camera is not closed for nothing.
			if (!g_camera->lists_facing(f)) {
				LOGW("debug: no %s camera is listed: ignored", cmd.c_str());
				return;
			}
			g_conv.hold(false); // as the flip button: a held plane is in the other camera's units
			g_camera->set_wanted(f);
			return;
		}
		if ((cmd == "photo" || cmd == "video") && !recording) {
			g_host_ui.mode = cmd == "video" ? camui::Mode::Video : camui::Mode::Photo;
		}
		on_shutter();
#else
		// Release build: the trigger file is not even looked at (compiled out).
#endif
	}

	//! The capture stage's state as the UI shows it (render thread, every frame).
	//! Debug (no person at the device): `echo <cmd> > files/review_trigger`, a
	//! ReviewHost::debug command (open, next, prev, play, pause, scrub 0.5,
	//! plane 0.6, 2d, 3d, player, post, delete, back). Debuggable builds only.
	uint32_t review_trigger_frame = 0;
	uint64_t dump_frame_index = 0;       //!< debug: the render loop's frame count
	uint64_t review_applied_frame = ~0ull; //!< debug: the frame a review trigger was applied in
	void
	poll_review_trigger()
	{
#ifdef DXRCAM_DEBUG_TRIGGERS
		if (!g_debuggable.load() || ++review_trigger_frame % 15 != 0 || g_files_dir.empty()) {
			return;
		}
		const std::string trig = g_files_dir + "/review_trigger";
		FILE *f = std::fopen(trig.c_str(), "rb");
		if (f == nullptr) {
			return;
		}
		char buf[64] = {0};
		const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
		std::fclose(f);
		unlink(trig.c_str());
		std::string cmd(buf, n);
		while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == ' ')) {
			cmd.pop_back();
		}
		if (cmd == "open" && g_video.state() != VideoRecorder::State::Idle) {
			LOGW("debug: review trigger: not while recording");
			return;
		}
		g_review.debug(cmd, (double)mono_ns() / 1e9);
		g_review_open = g_review.is_open();
		review_applied_frame = dump_frame_index;
#else
		// Release build: compiled out.
#endif
	}

	//! The shutter blink's view of this frame (render thread, every frame, right
	//! after the pair source's prepare): the capture stage settling first, so a
	//! camera frame new in the same frame counts as coming after it.
	void
	blink_observe(bool have_pair, const RectifiedStereoPair &pair)
	{
		const double now = (double)mono_ns() / 1e9;
		const uint32_t settled = g_still.settled_count();
		if (settled != blink_settled_seen) {
			blink_settled_seen = settled;
			g_blink.settled(now);
		}
		if (have_pair && (pair.time.frame_index != blink_frame_index || pair.id.generation != blink_frame_gen)) {
			blink_frame_index = pair.time.frame_index;
			blink_frame_gen = pair.id.generation;
			g_blink.new_frame(now);
		}
	}

	void
	update_capture_ui()
	{
		// The blink's opacity for this frame; one line per still says how long it held and why it opened.
		const int64_t bnow = mono_ns();
		g_host_ui.shutter_veil = g_blink.veil((double)bnow / 1e9);
		if (!blink_logged) {
			// Per frame of the blink: what this frame draws, and how long the loop took to get here.
			if (blink_last_ns != 0) {
				blink_max_gap_ns = std::max(blink_max_gap_ns, bnow - blink_last_ns);
			}
			blink_last_ns = bnow;
			if (g_host_ui.shutter_veil > 0.01f) {
				blink_frames++;
				blink_max_veil = std::max(blink_max_veil, g_host_ui.shutter_veil);
				if (g_host_ui.shutter_veil >= 0.5f * ShutterBlink::kPeak) {
					blink_dark_frames++;
					if (blink_first_dark_ns == 0) {
						blink_first_dark_ns = bnow;
					}
				}
			}
		}
		if (!blink_logged && !g_blink.active()) {
			blink_logged = true;
			const ShutterBlink::Opened o = g_blink.opened();
			LOGW("shutter blink: held %.0f ms, opened %s; DRAWN: %u frame(s) with the veil, %u of them dark (>= half "
			     "the peak), darkest %.0f %%, first dark frame %.0f ms after the press, longest gap between two frames "
			     "of the loop %.0f ms",
			     g_blink.held_s() * 1e3,
			     o == ShutterBlink::Opened::AfterStall     ? "on the first camera frame after the stream paused"
			     : o == ShutterBlink::Opened::AfterSettled ? "on the next camera frame (the stream did not pause)"
			                                               : "on the TIMEOUT (no new camera frame, or the still never settled)",
			     blink_frames, blink_dark_frames, blink_max_veil * 100.0f,
			     blink_first_dark_ns != 0 ? (double)(blink_first_dark_ns - blink_press_ns) / 1e6 : -1.0,
			     (double)blink_max_gap_ns / 1e6);
		}
		g_host_ui.thumbnail_serial = g_thumb_serial.load();
		poll_capture_trigger();
		poll_review_trigger();
		if (g_record_after_audio_answer && g_audio_decided.load()) {
			g_record_after_audio_answer = false;
			start_recording();
		}
		if (g_record_pending.pending()) {
			auto lf = g_camera->latest();
			const bool have = lf && lf->id.valid;
			switch (g_record_pending.step(have, have && lf->gpu, g_host_ui.mode == camui::Mode::Video,
			                              (double)mono_ns() / 1e9)) {
			case PendingRecord::Step::Start:
				LOGW("video: the waiting press starts the clip (the stream is on shared memory)");
				start_recording();
				break;
			case PendingRecord::Step::GiveUp:
				LOGW("video: NOT started: the stream did not come back on shared memory within %.0f s",
				     PendingRecord::kMaxWaitS);
				g_feedback = (int)CaptureFeedback::Failed;
				break;
			case PendingRecord::Step::Cancel: LOGW("video: the waiting press is dropped (left Video mode)"); break;
			default: break;
			}
		}
		const VideoRecorder::State st = g_video.state();
		g_host_ui.rec = (st == VideoRecorder::State::Recording || st == VideoRecorder::State::Starting ||
		                 g_record_pending.pending())
		                    ? camui::RecState::Recording
		                : st == VideoRecorder::State::Paused ? camui::RecState::Paused
		                                                     : camui::RecState::Idle;
		// Recording reads CPU frames (spec v9 stage 1: an app that records goes back to
		// shared memory): Video mode keeps the stream there, Photo mode may use GPU buffers.
		g_camera->set_cpu_frames_needed(g_host_ui.mode == camui::Mode::Video || g_host_ui.rec != camui::RecState::Idle);
		// A clip that stopped by itself says why (review #4), for 4 s.
		const std::string notice = g_video.take_stop_notice();
		if (!notice.empty()) {
			LOGW("capture: notice: %s", notice.c_str());
			g_host_ui.notice = notice;
			notice_until_ns = mono_ns() + 4000000000LL;
			g_feedback = (int)CaptureFeedback::RecordingStopped;
		} else if (notice_until_ns != 0 && mono_ns() < notice_until_ns) {
			// a timed notice (the shutter refused, a clip stopped) holds its time
		} else if (const std::string saving = g_still.saving_notice(mono_ns()); !saving.empty()) {
			// The shutter fired at the press; Full stills are still on their way
			// (still_logic.h: waited for, never a timeout to a stream frame).
			g_host_ui.notice = saving; // for as long as it holds
			notice_until_ns = 0;
		} else if (g_wrong_3d) {
			g_host_ui.notice = kNoStereoHere; // for as long as it holds
			notice_until_ns = 0;
		} else if (!g_host_ui.notice.empty() && mono_ns() > notice_until_ns) {
			g_host_ui.notice.clear();
		}
		g_host_ui.rec_elapsed_s = g_host_ui.rec != camui::RecState::Idle ? g_video.elapsed_s(mono_ns()) : 0.0;
		g_host_ui.clip_target_s = kGalleryClipSeconds;
		float aspect = 1.0f;
		g_host_ui.thumbnail = g_cam_ui.thumbnail(&aspect);
		g_host_ui.thumbnail_aspect = aspect;
	}

	void
	render_frame()
	{
		push_geometry();
		flush_controls();

		XrFrameState fs = {XR_TYPE_FRAME_STATE};
		XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO};
		const int64_t tw0 = mono_ns();
		XrResult fr = xrWaitFrame(g_session, &wi, &fs);
		prof_wait += mono_ns() - tw0;
		if (XR_SUCCEEDED(fr)) {
			XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
			fr = xrBeginFrame(g_session, &bi);
		}
		if (XR_FAILED(fr)) {
			if (fr == XR_ERROR_SESSION_LOST || fr == XR_ERROR_INSTANCE_LOST) {
				LOGW("frame loop: %s lost (%d): rebuilding", fr == XR_ERROR_SESSION_LOST ? "session" : "instance",
				     (int)fr);
				g_loss = true;
				return;
			}
			// Never spin: back off 10 ms .. 0.5 s while the runtime keeps refusing.
			if (frame_failures++ == 0) {
				LOGW("frame loop: xrWaitFrame/xrBeginFrame -> %d: backing off", (int)fr);
			}
			const uint32_t shift = std::min(frame_failures, 6u);
			std::this_thread::sleep_for(std::chrono::milliseconds(std::min(500u, 10u << shift)));
			return;
		}
		if (frame_failures != 0) {
			LOGW("frame loop: recovered after %u failed frames", frame_failures);
			frame_failures = 0;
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
				// Tile size: the panel in the class the screen is in now x the mode's
				// view scale (screen_layout.h).
				const WinRect wr = window_rect();
				const uint32_t big = std::max(g_panel_w, g_panel_h), small = std::min(g_panel_w, g_panel_h);
				const ScreenClass screen = screen_class_now(wr);
				const Extent te = tile_extent(ModeGrid{m.cols, m.rows, m.sx, m.sy}, big, small, screen,
				                              Extent{g_atlas.w, g_atlas.h});
				TileLayout tl;
				tl.view_count = submit;
				tl.cols = m.cols;
				tl.rows = m.rows;
				tl.tile_w = te.w;
				tl.tile_h = te.h;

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
				const CameraStats cs = g_camera->stats();
				publish_required_class(cs);
				check_3d_in_class(screen, views, located, m);
				// Wrong 3D is worse than 2D: a 3D mode whose eyes are not apart along
				// the screen's x (screen_layout.h) shows one eye to both and says so.
				const bool stereo_ok = runtime_stereo_matches_screen(
				    m.views, located, located >= 2 ? views[1].pose.position.x - views[0].pose.position.x : 0.0f,
				    located >= 2 ? views[1].pose.position.y - views[0].pose.position.y : 0.0f);
				// Over time, not per frame: the runtime's eye pair can disagree with
				// itself for a frame or two (screen_layout.h, Wrong3dGate).
				const bool wrong_3d = wrong_3d_gate_update(g_wrong_3d_gate, m.views >= 2 && !stereo_ok, mono_ns());
				if (wrong_3d != g_wrong_3d) {
					g_wrong_3d = wrong_3d;
					LOGW("3D %s in %s: %s", wrong_3d ? "NOT offered" : "offered again",
					     screen == ScreenClass::Portrait ? "portrait" : "landscape",
					     wrong_3d ? "the runtime's eyes are not apart along the screen's x; showing 2D"
					              : "showing 3D");
				}
				// Review open: its picture instead of the viewfinder's (the camera keeps streaming).
				const bool review = g_review.is_open();
				const Facing facing = cs.facing;
				ViewParams vp;
				RectifiedStereoPair pair;
				VkCommandBuffer cmd = VK_NULL_HANDLE;
				uint32_t slot = 0;
				bool have_pair = false;
				bool held_pair = false; //!< the picture is a camera switch's held frame, not a live one
				if (XR_SUCCEEDED(r)) {
					const int64_t tb0 = mono_ns();
					slot = g_renderer.begin_frame(&cmd);
					g_review.frame_begun(); // the slot's fence passed: Review's retired objects may go
					g_gpu_source.frame_begun(slot); // ... and the camera frames it read may be released
					if (g_capture_ready) {
						// This slot's previous work finished: the clip's guard, and the
						// encoder surface's release after a clip.
						g_video.tick(cs.streaming, mono_ns());
					}
					const int64_t tb1 = mono_ns();
					if (review) {
						g_gpu_source.drop(cmd); // not shown while Review is open: give it back
					}
					have_pair = review ? false : g_pairs.prepare(cmd, slot, &pair);
					blink_observe(have_pair, pair);
					held_pair = have_pair && pair.held;
					sync_observe();
					if (have_pair && pair.time.frame_index != lat_shown_index && pair.time.left_ns > 0) {
						lat_shown_index = pair.time.frame_index;
						lat_pending_cap_ns = pair.time.left_ns;
						lat_pick_ms.push_back((float)((double)(mono_ns() - pair.time.left_ns) / 1e6));
					}
					prof_fence += tb1 - tb0;
					prof_prepare += mono_ns() - tb1;
				}
				const float canvas_aspect = (wr.w > 0 && wr.h > 0) ? (float)wr.w / (float)wr.h
				                                                   : (small ? (float)big / (float)small : 16.0f / 10.0f);
				float c = 0.0f;
				bool cv = false;
				bool review_pair = false;
				if (review) {
					g_review.set_display_width(std::max(tl.tile_w, 1280u));
					ViewParams rvp;
					if (XR_SUCCEEDED(r)) {
						const int64_t trv = mono_ns();
						review_pair = g_review.frame(cmd, slot, canvas_aspect, (double)mono_ns() / 1e9, &pair, &rvp);
						prof_prepare += mono_ns() - trv;
					}
					if (review_pair) {
						vp = rvp;
					} else {
						vp.eye_w = 4;
						vp.eye_h = 3;
						vp.canvas_aspect = canvas_aspect;
						vp.fit = true;
					}
				} else if (have_pair && pair.id.valid) {
					// Everything about the picture from the stream that delivered it
					// (a flip changes facing, turn, size, calibration and the
					// convergence's stream; the camera's stats already describe the
					// next camera while the old one's frames are still shown).
					cv = g_conv.value_for_stream(pair.id.generation, (uint64_t)mono_ns(), &c);
					vp = view_for_stream(pair.id, pair.eye_w, pair.eye_h, (uint32_t)g_rotation.load(),
					                     g_natural_portrait.load(), canvas_aspect, cv ? c : 0.0f);
					trace_flip(pair, cs, cv, c);
				} else {
					// No picture this frame (switching cameras, paused): the view
					// only places the UI; the camera the user asked for.
					vp.eye_w = cs.mode.w ? cs.mode.w : cs.camera.eye_w;
					vp.eye_h = cs.mode.w ? cs.mode.h : cs.camera.eye_h;
					vp.rotation_cw = upright_rotation(cs.camera.orientation_deg, (uint32_t)g_rotation.load(), facing,
					                                  g_natural_portrait.load(), vp.eye_w, vp.eye_h);
					vp.canvas_aspect = canvas_aspect;
					vp.mirror = facing == Facing::Front;
					vp.convergence = 0.0f;
					vp.edge_crop = kViewfinderEdgeCrop; // the same geometry as a frame's (view_for_stream)
				}
				// The picture shape (capture_settings.h). Whole, in Photo mode: the
				// camera's whole picture inside the part of the canvas the rail leaves
				// free, the UI opaque around it. Else the picture fills the canvas (as
				// a clip is recorded, and as the Fill shape's photo is cut).
				g_host_ui.canvas_w = wr.w > 0 ? (uint32_t)wr.w : big;
				g_host_ui.canvas_h = wr.h > 0 ? (uint32_t)wr.h : small;
				g_host_ui.framed = false;
				if (!review && vp.eye_w > 0 && vp.eye_h > 0 &&
				    !viewfinder_fills(g_host_ui.sizes, g_host_ui.mode == camui::Mode::Photo)) {
					const bool quarter = vp.rotation_cw == 90 || vp.rotation_cw == 270;
					const float content = quarter ? (float)vp.eye_h / (float)vp.eye_w : (float)vp.eye_w / (float)vp.eye_h;
					float px0, py0, px1, py1;
					g_cam_ui.picture_to_canvas(0, 0, &px0, &py0);
					g_cam_ui.picture_to_canvas(1, 1, &px1, &py1);
					CanvasRect free_rect;
					free_rect.x = px0, free_rect.y = py0, free_rect.w = px1 - px0, free_rect.h = py1 - py0;
					const CanvasRect frame =
					    whole_picture_frame(free_rect, g_host_ui.canvas_w, g_host_ui.canvas_h, content,
					                        g_host_ui.canvas_h > g_host_ui.canvas_w);
					vp.fit = true;
					if (frame.w > 0.0f && frame.h > 0.0f) {
						vp.area = frame;
						g_host_ui.framed = true;
						g_host_ui.frame = frame;
					}
				}
				g_applied_conv = vp.convergence;
				g_conv_valid = cv;
				g_upright_rot = vp.rotation_cw;
				{
					// The convergence of the SHOWN stream, as the capture stage records it.
					const ConvStatus st = g_conv.status();
					ConvergenceSnapshot cs_now;
					cs_now.valid = cv;
					cs_now.c = cv ? c : 0.0f;
					cs_now.source = (g_conv.held() || g_conv.manual()) ? 2 : (st.mode != ConvMode::Auto ? 1 : 0);
					cs_now.range_valid = cv && st.measured;
					cs_now.near_d = st.near_d;
					cs_now.far_d = st.far_d;
					cs_now.scene_cut = cv && st.cuts != g_last_cuts;
					g_last_cuts = st.cuts;
					g_frame_conv = cs_now;
					g_frame_conv_gen = have_pair && pair.id.valid ? pair.id.generation : 0;
				}
				ViewMapping mapping = compute_view_mapping(vp);
				if (held_pair) {
					// A held frame is a still photograph of the camera that is gone:
					// one eye in both, at the screen, so nothing about it is 3D.
					mapping.eye[1] = mapping.eye[0];
				}
				if (!review) {
					picture_gain_step(have_pair, held_pair);
				}
				g_renderer.set_picture_gain(review ? 1.0f : picture_gain);
				if (g_wrong_3d && !review) {
					mapping.eye[1] = mapping.eye[0]; // flat: the displayed left eye in both
				}
				{
					std::lock_guard<std::mutex> lk(g_view_mutex);
					g_view_params = vp;
				}
				if (g_has_comfort && !review) { // Review's fit mapping is not the viewfinder's
					// Canvas width in metres: the window's share of the panel's
					// width in the class the screen is in.
					const float long_m = std::max(g_panel_w_m, g_panel_h_m), short_m = std::min(g_panel_w_m, g_panel_h_m);
					const float width_m = screen == ScreenClass::Portrait ? short_m : long_m;
					const float canvas_m = (wr.w > 0 && wr.pw > 0) ? width_m * (float)wr.w / (float)wr.pw : width_m;
					// A picture shown whole spans its frame, not the canvas.
					update_comfort(comfort, canvas_m * (g_host_ui.framed ? vp.area.w : 1.0f), mapping.visible_u);
				}

				// The frame's UI state (what camui will get; the debug HUD prints it).
				{
					UiSources src;
					src.camera = cs;
					src.conv = g_conv.status();
					src.applied_convergence = vp.convergence;
					src.convergence_valid = cv;
					src.viewer_tracked = g_viewer_tracked.load() && !g_wrong_3d;
					src.view = vp;
					src.reticle_serial = g_reticle_serial.load();
					src.focus = ui_focus(cs);
					if (have_pair && pair.id.valid) {
						// The chips name the camera whose picture is on screen.
						src.shown = pair.id;
						src.shown_w = pair.eye_w;
						src.shown_h = pair.eye_h;
					}
					UiInputs ui = build_ui_inputs(src);
					// The SCREEN distance: a new text at most every kScreenLabelMinIntervalS.
					static LabelThrottle screen_label;
					ui.meter.screen_label = screen_label.update(ui.meter.screen_label, (double)mono_ns() / 1e9);
					update_capture_ui();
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
				dump_frame_index++;

				if (XR_SUCCEEDED(r)) {
					if (g_capture_ready) {
						// The capture stage's GPU work goes into this frame's own command
						// buffer (the queue is the runtime's too: only this thread submits).
						const int64_t tc0 = mono_ns();
						g_still.submit(); // its own command buffer + fence, before the frame's
						CaptureResult res;
						if (have_pair && !held_pair) {
							auto lf = g_camera->latest();
							if (lf && lf->time.frame_index == pair.time.frame_index) {
								res = lf->result;
							}
						}
						VkSemaphore w = VK_NULL_HANDLE, sig = VK_NULL_HANDLE;
						g_video.frame(cmd, slot, have_pair && !held_pair ? &pair : nullptr, g_frame_conv, res, &w, &sig);
						if (w != VK_NULL_HANDLE) {
							g_renderer.add_submit_sync(w, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, sig);
							rec_cost_ns += mono_ns() - tc0;
							rec_cost_n++;
						}
					}
					const int64_t ts0 = mono_ns();
					g_gpu_source.add_submit_sync(&g_renderer, slot); // acquire fences in, release fence out
					const bool submitted = g_renderer.render_and_submit(
					    cmd, slot, g_atlas.images[idx].image, g_atlas.w, g_atlas.h, tl,
					    (have_pair || review_pair) ? &pair : nullptr,
					    mapping, dump ? dump_path.c_str() : nullptr);
					g_gpu_source.frame_submitted(slot, submitted);
					if (g_capture_ready) {
						g_video.present(submitted);
					}
					if (review && g_renderer.take_external_failure()) {
						g_review.external_failed((double)mono_ns() / 1e9);
					} else if (!review && have_pair && pair.kind == PixelKind::ExternalRaw &&
					           g_renderer.take_external_failure()) {
						// No pipeline for the camera buffers' conversion: shared memory instead.
						g_camera->gpu_unusable(g_camera->gpu_serial(), "no preview pipeline for its Y'CbCr conversion",
						                       true);
					}
					prof_submit += mono_ns() - ts0;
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
		const int64_t te0 = mono_ns();
		if (XR_SUCCEEDED(xrEndFrame(g_session, &ei))) {
			g_frames_presented++;
		}
		prof_end += mono_ns() - te0;
		if (lat_pending_cap_ns != 0) {
			if (rendered) {
				lat_end_ms.push_back((float)((double)(mono_ns() - lat_pending_cap_ns) / 1e6));
			}
			lat_pending_cap_ns = 0;
		}

		// Render rate, and one INFO line every two seconds for measurements.
		int64_t &t0 = fps_t0;
		uint32_t &frames = fps_frames;
		if (t0 == 0) {
			t0 = mono_ns();
		}
		frames++;
		const int64_t now = mono_ns();
		if (now - t0 >= 2000000000LL) {
			g_render_fps = frames / ((now - t0) / 1e9f);
			const CameraStats cs = g_camera->stats();
			const ConvStatus s = g_conv.status();
			const double fn = frames > 0 ? frames * 1e6 : 1;
			float gpu_ms = 0, ov_ms = 0, q_ms = 0;
			g_renderer.take_profile(&gpu_ms, &ov_ms, &q_ms, frames);
			LOGI("%s: render %.1f fps, camera %.1f fps (%s), conv %.4f (target %.4f, mode %u), near %.4f far "
			     "%.4f, meter near %.4f%s far %.4f (wide %.4f, %u blk), rot %u; per frame ms: xrWaitFrame %.2f, fence %.2f, source %.2f, record+submit %.2f "
			     "(overlay %.2f, vkQueueSubmit %.2f), GPU %.2f, xrEndFrame %.2f",
			     g_review.is_open() ? "review" : "viewfinder", g_render_fps.load(), cs.fps, cs.status.c_str(),
			     g_applied_conv.load(), s.target, (unsigned)s.mode, s.near_d, s.far_d, s.meter_near_d,
			     s.near_saturated ? " SAT" : "", s.meter_far_d, s.wide_near_d, s.wide_blocks, g_upright_rot.load(),
			     prof_wait / fn, prof_fence / fn, prof_prepare / fn, prof_submit / fn, ov_ms, q_ms, gpu_ms,
			     prof_end / fn);
			{
				auto mmm = [](std::vector<float> &v, float *lo, float *med, float *hi) {
					*lo = *med = *hi = 0;
					if (!v.empty()) {
						std::sort(v.begin(), v.end());
						*lo = v.front();
						*med = v[v.size() / 2];
						*hi = v.back();
					}
				};
				float a0, a1, a2, b0, b1, b2;
				const size_t n = lat_end_ms.size();
				mmm(lat_pick_ms, &a0, &a1, &a2);
				mmm(lat_end_ms, &b0, &b1, &b2);
				if (n != 0) {
					LOGI("viewfinder latency: %zu camera frames in 2 s; capture -> picked by the render thread min %.1f / "
					     "median %.1f / max %.1f ms; capture -> xrEndFrame returned %.1f / %.1f / %.1f ms",
					     n, a0, a1, a2, b0, b1, b2);
				}
				lat_pick_ms.clear();
				lat_end_ms.clear();
			}
			const VideoRecorder::State vst = g_video.state();
			if (vst == VideoRecorder::State::Recording || vst == VideoRecorder::State::Paused) {
				LOGI("recording: viewfinder %.1f fps while recording; encoder frame CPU cost %.2f ms (%u frames in 2 s)",
				     g_render_fps.load(), rec_cost_n ? rec_cost_ns / 1e6 / rec_cost_n : 0.0, rec_cost_n);
				rec_fps_sum += g_render_fps.load();
				rec_fps_n++;
			} else {
				idle_fps = g_render_fps.load();
			}
			rec_cost_ns = 0;
			rec_cost_n = 0;
			prof_wait = prof_fence = prof_prepare = prof_submit = prof_end = 0;
			t0 = now;
			frames = 0;
		}

		// Debug: `adb shell setprop debug.dxrcam.facing front|rear` asks for that
		// camera ONCE when the property changes (an edge, never a standing order
		// that would undo the user's Flip).
		if (now - facing_prop_checked > 1000000000LL) {
			facing_prop_checked = now;
			const std::string f = sysprop("debug.dxrcam.facing");
			if (f != facing_prop_seen) {
				facing_prop_seen = f;
				if (f == "front" || f == "rear") {
					const Facing want = f == "front" ? Facing::Front : Facing::Rear;
					if (!g_camera->lists_facing(want)) {
						LOGW("debug: debug.dxrcam.facing=%s, but no such camera is listed: ignored", f.c_str());
					} else {
						g_conv.hold(false);
						g_camera->set_wanted(want);
					}
				}
			}
			// Debug: `setprop debug.dxrcam.focus manual:2.0|linked|lock` sets the
			// focus mode ONCE per change (device checks without a lit scene).
			const std::string fo = sysprop("debug.dxrcam.focus");
			if (fo != focus_prop_seen) {
				focus_prop_seen = fo;
				HostCommands hc;
				if (fo.compare(0, 7, "manual:") == 0) {
					hc.focus_mode = (int)FocusMode::Manual;
					hc.focus_distance = true;
					hc.focus_m = metres_from_dioptres((float)std::atof(fo.c_str() + 7));
					hc.focus_final = true;
				} else if (fo == "linked") {
					hc.focus_mode = (int)FocusMode::Linked;
				} else if (fo == "lock") {
					hc.focus_mode = (int)FocusMode::Lock;
				}
				if (hc.focus_mode >= 0) {
					LOGW("debug: focus %s", fo.c_str());
					apply_focus_commands(hc);
				}
			}
		}
	}

	void
	init_review()
	{
		ReviewPlatform pf;
		pf.open_uri = [](const std::string &uri) { return java_open_for_read(uri); };
		pf.delete_uri = [](const std::string &uri) { return java_delete_uri(jni_env(), uri); };
		pf.list_gallery = [] { return java_list_captures(); };
		pf.thumbnail_for = [](const std::string &uri, bool video, std::vector<uint8_t> *px, uint32_t *w, uint32_t *h) {
			return java_thumbnail_for(uri, video, px, w, h);
		};
		pf.dequeue_publish = [](const std::string &path) {
			std::lock_guard<std::mutex> lk(g_publish_mutex);
			for (auto it = g_publish_queue.begin(); it != g_publish_queue.end();) {
				it = it->path == path ? g_publish_queue.erase(it) : it + 1;
			}
		};
		pf.open_player = [](const std::string &uri, const std::string &mime) {
			std::lock_guard<std::mutex> lk(g_player_mutex);
			g_player_requests.push_back(uri + "\n" + mime);
		};
		pf.post_to_gallery = [](const std::string &uri, const std::string &name, const std::string &mime) {
			std::lock_guard<std::mutex> lk(g_post_mutex);
			g_post_requests.push_back("post\n" + uri + "\n" + name + "\n" + mime);
		};
		pf.cancel_post = [] {
			std::lock_guard<std::mutex> lk(g_post_mutex);
			g_post_requests.push_back("cancel");
		};
		pf.set_thumbnail = [this](const std::vector<uint8_t> *px, uint32_t w, uint32_t h) {
			if (px != nullptr) {
				g_cam_ui.set_thumbnail(*px, w, h);
			} else {
				g_cam_ui.clear_thumbnail();
			}
		};
		g_review.init(g_vk, kFramesInFlight, &g_captures, pf);
	}

	void
	init_capture()
	{
		g_capture_ready = false;
		if (g_files_dir.empty()) {
			LOGW("capture: no app storage directory: capture is off");
			return;
		}
		g_capture_host.dir = g_files_dir + "/captures";
		mkdir(g_capture_host.dir.c_str(), 0755);
		// What a crash or a killed process left behind (review #2): once per process,
		// before any capture of this process writes there.
		// The directory's entries are taken HERE (one readdir), before any capture of
		// this process can start; the sweep then runs on its own thread over exactly
		// those (review 2 #10): it never sees a file a capture is writing, and the
		// render thread never waits for a finalisation.
		static std::once_flag swept;
		std::call_once(swept, [this] {
			const std::string dir = g_capture_host.dir;
			std::vector<std::string> snapshot = capture_dir_snapshot(dir);
			if (snapshot.empty()) {
				return;
			}
			std::thread([dir, snapshot = std::move(snapshot)]() {
				const SweepResult r = sweep_captures(dir, snapshot);
				for (const SweepItem &i : r.items) {
					LOGW("capture: start-up sweep: %s -> %s (%s)", i.name.c_str(), i.action.c_str(), i.why.c_str());
				}
				for (const SweepItem &i : r.to_publish()) {
					PublishRequest pr;
					pr.path = dir + "/" + i.name;
					pr.display_name = i.name;
					pr.mime = i.video ? "video/mp4" : "image/jpeg";
					pr.video = i.video;
					pr.date_taken_ms = i.mtime_ms;
					std::lock_guard<std::mutex> lk(g_publish_mutex);
					g_publish_queue.push_back(pr);
				}
			}).detach(); // process-lifetime data only (dir copy, the global queue)
		});
		{
			std::lock_guard<std::mutex> lk(g_device_mutex);
			g_capture_host.make = g_make;
			g_capture_host.model = g_model;
			g_capture_host.software = "DXR Camera " + g_app_version;
		}
		g_capture_host.publish = [](const PublishRequest &r) {
			g_captures.add(r.path, r.display_name, r.video, r.date_taken_ms); // the session's list (Review)
			std::lock_guard<std::mutex> lk(g_publish_mutex);
			g_publish_queue.push_back(r);
		};
		g_capture_host.thumbnail = [this](const std::string &path, std::vector<uint8_t> px, uint32_t w, uint32_t h) {
			g_captures.set_pending_thumbnail(path, px, w, h); // kept with ITS capture (a delete in Review brings it back)
			g_cam_ui.set_thumbnail(std::move(px), w, h);
			g_thumb_serial++; // a new capture: the rail's thumbnail pops once
		};
		g_capture_host.feedback = [](CaptureFeedback f) { g_feedback = (int)f; };
		const bool still_ok = g_still.init(g_vk, g_camera, &g_capture_host, kFramesInFlight);
		const bool video_ok = g_video.init(g_vk, g_video_caps, &g_capture_host, kFramesInFlight);
		g_capture_ready = true;
		LOGW("capture: ready (stills %s, video %s) into %s", still_ok ? "on" : "OFF", video_ok ? "on" : "OFF",
		     g_capture_host.dir.c_str());
	}

	bool
	bring_up(struct android_app *app)
	{
		g_state = XR_SESSION_STATE_UNKNOWN;
		g_running = false;
		g_exit = false;
		g_loss = false;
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
		if (camera_detached) {
			// The previous camera object still belongs to its stuck worker: leak it, start afresh.
			const Facing f = g_camera->stats().facing;
			g_camera = new CameraStream();
			g_camera->set_wanted(f);
			camera_detached = false;
		}
		g_source.init(g_vk, g_camera, kFramesInFlight);
		if (!g_raw_source.init(g_vk, g_camera, kFramesInFlight)) {
			LOGW("source: the RAW path's GPU pass could not be created: frames needing it are not shown");
		}
		// GPU-buffer frames (spec v9) only where they can be imported AND measured
		// (the luma pass feeds convergence and focus); shared memory otherwise.
		const bool gpu_frames = g_gpu_source.init(g_vk, g_camera, kFramesInFlight) && g_gpu_source.luma_ok();
		g_camera->set_gpu_import(gpu_frames);
		g_pairs.init(g_camera, &g_source, &g_raw_source, gpu_frames ? &g_gpu_source : nullptr);
		g_camera->set_connection_gate(&g_gate);
		g_camera->set_frame_counter(&g_frames_presented);
		g_camera->set_state_dir(g_files_dir); // what an earlier run learned (the runtime's consent)
		// Without the extension the camera reports "no 3D camera source" (a card
		// with no button), never a paused camera that cannot resume.
		g_camera->init(g_has_camera ? g_instance : XR_NULL_HANDLE, g_system, g_camera_spec);
		const int wf = g_want_front.exchange(-1); // the launch intent asks once
		Facing facing = wf == 1 ? Facing::Front : (wf == 0 ? Facing::Rear : g_camera->stats().facing);
		if (wf >= 0 && !g_camera->lists_facing(facing)) {
			// An earlier listing (same process) has no such camera: keep the one there is.
			LOGW("launch intent: no %s camera is listed: ignored", facing == Facing::Front ? "front" : "rear");
			facing = g_camera->stats().facing;
		}
		// The capture sizes the user chose, kept across launches (capture_settings.h).
		g_host_ui.sizes = load_settings(settings_path());
		LOGW("capture sizes: photo %s, video %s; picture shape %s",
		     g_host_ui.sizes.photo == PhotoSize::Full ? "Full" : "Fast",
		     g_host_ui.sizes.video == StreamSize::Smooth ? "Smooth" : "Full",
		     g_host_ui.sizes.shape == PictureShape::Fill ? "fills the screen" : "the camera's whole picture");
		g_camera->set_stream_size(g_host_ui.sizes.video);
		g_camera->start(facing);
		init_capture();
		init_review();
		if (!g_has_comfort) {
			LOGW("XR_DXR_stereo_comfort not offered: fixed comfort bounds (front %.3f, behind %.3f eye widths)",
			     g_conv.status().comfort_front, g_conv.status().comfort_behind);
		}
		g_conv_quit = false;
		g_conv_thread = std::thread(&Run::convergence_worker, this);
		g_pipeline_ready = true;
		return true;
	}

	//! Everything OpenXR / Vulkan of this run. Bounded: a camera worker stuck in
	//! a runtime call (the consent dialog) is detached after 1.5 s, not waited
	//! for. The window reference is kept (a rebuild reuses it).
	void
	tear_down()
	{
		g_pipeline_ready = false;
		g_conv_quit = true;
		if (g_conv_thread.joinable()) {
			g_conv_thread.join();
		}
		if (!g_camera->stop(1500)) {
			camera_detached = true; // its object is leaked; see CameraStream::stop
		}
		g_renderer.wait_idle();
		if (g_capture_ready) {
			stop_recording("tear-down");
			g_capture_ready = false;
			g_video.destroy(); // waits (bounded) for the clip to be completed
			g_still.destroy();
		}
		g_record_after_audio_answer = false;
		g_record_pending.cancel();
		g_review.destroy(); // after wait_idle: its images
		g_review_open = false;
		g_renderer.set_overlays({});
		g_cam_ui.destroy();
	#ifdef DXRCAM_DEBUG_HUD
		g_hud.destroy();
	#endif
		g_source.destroy();
		g_raw_source.destroy();
		g_gpu_source.destroy(); // after wait_idle: lets go of its frames (the camera stopped: reclaimed)
		g_camera->gpu_discard_releases();
		g_renderer.destroy();
		if (g_atlas.sc != XR_NULL_HANDLE) {
			xrDestroySwapchain(g_atlas.sc);
			g_atlas = Atlas();
		}
		if (g_space != XR_NULL_HANDLE) {
			xrDestroySpace(g_space);
			g_space = XR_NULL_HANDLE;
		}
		if (g_session != XR_NULL_HANDLE) {
			xrDestroySession(g_session);
			g_session = XR_NULL_HANDLE;
		}
		g_set_surface = nullptr;
		g_set_geometry = nullptr;
		g_enum_modes = nullptr;
		g_mode_count = 0;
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
		g_running = false;
		g_state = XR_SESSION_STATE_UNKNOWN;
		geometry_seq_pushed = 0;
	}

	//! Take the window android_main handed over (our own reference), publish it,
	//! and drop the reference to the one it replaces.
	void
	adopt_window(ANativeWindow *win)
	{
		ANativeWindow *old = g_window_ref;
		g_window_ref = win;
		g_window = win;
		if (g_session != XR_NULL_HANDLE) {
			publish_surface(win); // the runtime takes its own reference
		}
		if (old != nullptr) {
			ANativeWindow_release(old);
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
		bool waiting_logged = false; //!< one WARN per pause (connection_gate.h)
		ConnectionGate::clock::time_point paused_since{};
		while (!g_render_quit) {
			// Window changes from android_main (it hands over an acquired reference).
			ANativeWindow *win = nullptr;
			uint64_t seq = 0;
			bool window_changed = false;
			{
				std::lock_guard<std::mutex> lk(g_win_mutex);
				seq = g_window_seq;
				window_changed = seq != g_window_applied;
				if (window_changed) {
					win = g_pending_window; // ownership moves to the render thread
					g_pending_window = nullptr;
				}
			}

			// A camera consent-point call holds the connection (connection_gate.h).
			// One younger than 100 ms (a calibration re-read on a generation bump:
			// a round trip) is waited out here. An older one is a pause: make no
			// OpenXR call, nothing can be drawn meanwhile; the last frame presented
			// showed the waiting card when a dialog may come. One WARN per pause.
			const bool have_instance = g_instance != XR_NULL_HANDLE;
			if (have_instance &&
			    !g_gate.enter_frame(std::chrono::milliseconds(100), std::chrono::milliseconds(20))) {
				if (window_changed) {
					// Cannot tell the runtime now; keep the reference and retry next pass.
					std::lock_guard<std::mutex> lk(g_win_mutex);
					if (g_pending_window == nullptr && g_window_seq == seq) {
						g_pending_window = win;
					} else if (win != nullptr) {
						ANativeWindow_release(win);
					}
				}
				if (!waiting_logged) {
					const ConnectionGate::Holder h = g_gate.holder();
					if (h.active) {
						waiting_logged = true;
						paused_since = h.since;
						LOGW("%s", frame_pause_message(h).c_str());
					}
				}
				continue;
			}
			if (waiting_logged) {
				waiting_logged = false;
				const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
				                    ConnectionGate::clock::now() - paused_since)
				                    .count();
				LOGW("frame loop resumed (the camera call took %lld ms)", (long long)ms);
			}

			if (window_changed) {
				adopt_window(win);
				{
					std::lock_guard<std::mutex> lk(g_win_mutex);
					g_window_applied = seq;
				}
				g_win_cv.notify_all();
			}

			if (!have_instance) {
				// (Re)build when there is a window and the back-off allows it.
				if (g_window_ref != nullptr && mono_ns() >= next_bringup_ns) {
					if (bring_up(g_app)) {
						LOGW("bring-up complete");
						bringup_failures = 0;
					} else {
						tear_down();
						// Another run of this process may still hold the instance
						// (the loader allows one), or the runtime is not there yet.
						const uint32_t shift = std::min(bringup_failures++, 5u);
						const int64_t delay_ms = std::min<int64_t>(30000, 1000LL << shift);
						next_bringup_ns = mono_ns() + delay_ms * 1000000LL;
						LOGW("bring-up failed: retrying in %lld ms", (long long)delay_ms);
					}
					continue;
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
			if (g_loss) {
				g_gate.leave_frame();
				LOGW("session/instance lost: rebuilding with back-off");
				tear_down();
				const uint32_t shift = std::min(bringup_failures++, 5u);
				next_bringup_ns = mono_ns() + std::min<int64_t>(30000, 1000LL << shift) * 1000000LL;
				continue;
			}
			const bool have_window = g_window.load() != nullptr;
			const bool shown = have_window && g_running && session_visible();
			if (g_capture_ready && !shown) {
				stop_recording("the app is no longer visible"); // never a clip the user cannot see being made
				g_record_pending.cancel();
			}
			// Nor a clip that plays (and sounds) where nobody sees it: Home, another
			// app (Open in Player), the screen off.
			if (g_review_pause.exchange(false) || !shown) {
				g_review.pause_playback(!shown ? "the app is no longer visible" : "the activity paused");
			}
			if (have_window && g_running) {
				render_frame();
				g_gate.leave_frame();
			} else {
				g_gate.leave_frame();
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
		}
		tear_down();
		if (g_window_ref != nullptr) {
			ANativeWindow_release(g_window_ref);
			g_window_ref = nullptr;
		}
		{
			std::lock_guard<std::mutex> lk(g_win_mutex);
			if (g_pending_window != nullptr) {
				ANativeWindow_release(g_pending_window);
				g_pending_window = nullptr;
			}
		}
		g_finished = true;
	}

	void
	handle_cmd(struct android_app *app, int32_t cmd)
	{
		switch (cmd) {
		case APP_CMD_INIT_WINDOW:
		case APP_CMD_TERM_WINDOW: {
			std::unique_lock<std::mutex> lk(g_win_mutex);
			// Our own reference, so the window stays valid until the render
			// thread (and the session) no longer use it, whenever TERM comes.
			ANativeWindow *w = cmd == APP_CMD_INIT_WINDOW ? app->window : nullptr;
			if (w != nullptr) {
				ANativeWindow_acquire(w);
			}
			if (g_pending_window != nullptr) {
				ANativeWindow_release(g_pending_window); // superseded before the render thread took it
			}
			g_pending_window = w;
			const uint64_t seq = ++g_window_seq;
			g_win_cv.notify_all();
			if (cmd == APP_CMD_TERM_WINDOW) {
				// Give the render thread a moment to tell the runtime first, but never
				// block the looper long (during a consent wait it publishes later; the
				// runtime and we hold our own references meanwhile).
				g_win_cv.wait_for(lk, std::chrono::milliseconds(500), [this, seq] { return g_window_applied >= seq; });
			}
			break;
		}
		case APP_CMD_PAUSE:
		case APP_CMD_STOP: g_review_pause = true; break;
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
		const CameraStats cs = g_camera->stats();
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
			std::snprintf(l[6], sizeof(l[6]),
			              "meter (0 far..1 near): comfort %.2f-%.2f scene %.2f-%.2f screen %.2f | near %s%s (wide %s, %u blk)",
			              ui.meter.comfort_far, ui.meter.comfort_near, ui.meter.scene_far, ui.meter.scene_near,
			              ui.meter.screen, fmt_d(s.meter_near_d, ew).c_str(), s.near_saturated ? " SAT" : "",
			              fmt_d(s.wide_near_d, ew).c_str(), s.wide_blocks);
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


};

// The run the JNI getters may read (debug readout, XR readiness). Guarded: the
// UI thread can call while android_main replaces or frees a run.
std::mutex g_run_mutex;
Run *g_current_run = nullptr;

constexpr size_t kMaxQueuedTouches = 256;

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

//! The screen class the open stream needs: -1 none yet, 0 landscape, 1 portrait.
extern "C" JNIEXPORT jint JNICALL
Java_com_displayxr_camera_MainActivity_nativeRequiredScreenClass(JNIEnv *, jobject)
{
	return g_required_class.load();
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
//! for the render thread, where it goes to camui first. Bounded: on overflow the
//! oldest events go (camui recovers from a lost Up, see its README).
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
	e.t = (double)time_ns / 1e9; // uptime: CLOCK_MONOTONIC, the render loop's clock
	std::lock_guard<std::mutex> lk(g_touch_mutex);
	if (g_touch_queue.size() >= kMaxQueuedTouches) {
		g_touch_queue.pop_front();
	}
	g_touch_queue.push_back(e);
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetCameraPermission(JNIEnv *,
                                                                  jobject,
                                                                  jboolean granted,
                                                                  jboolean permanently_denied)
{
	g_permission = granted == JNI_TRUE;
	g_permission_denied = granted != JNI_TRUE && permanently_denied == JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetFacing(JNIEnv *, jobject, jboolean front)
{
	g_want_front = front == JNI_TRUE ? 1 : 0; // the next bring-up asks for it once
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeHudText(JNIEnv *env, jobject)
{
#ifdef DXRCAM_DEBUG_HUD
	std::lock_guard<std::mutex> lk(g_run_mutex);
	if (g_current_run == nullptr || !g_current_run->g_pipeline_ready) {
		return env->NewStringUTF("DXR Camera: starting");
	}
	return env->NewStringUTF(g_current_run->hud_text().c_str());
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
	std::lock_guard<std::mutex> lk(g_run_mutex);
	if (g_current_run != nullptr) {
		jbyte *p = env->GetByteArrayElements(rgba, nullptr);
		g_current_run->g_hud.set_pixels((const uint8_t *)p, (uint32_t)w, (uint32_t)h);
		env->ReleaseByteArrayElements(rgba, p, JNI_ABORT);
	}
#endif
}

//! Pause / focus loss: drop queued input, and camui drops any gesture in progress.
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeResetInput(JNIEnv *, jobject)
{
	{
		std::lock_guard<std::mutex> lk(g_touch_mutex);
		g_touch_queue.clear();
	}
	g_reset_input = true;
}

//! Polled by the activity: the camera card asked for the CAMERA permission.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakePermissionRequest(JNIEnv *, jobject)
{
	return g_permission_request.exchange(false) ? JNI_TRUE : JNI_FALSE;
}

//! Polled by the activity: the camera card asked for the app's settings page.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakeSettingsRequest(JNIEnv *, jobject)
{
	return g_settings_request.exchange(false) ? JNI_TRUE : JNI_FALSE;
}

// ---- capture (stage 3) ----

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetDebuggable(JNIEnv *, jobject, jboolean debuggable)
{
	g_debuggable = debuggable == JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetDeviceInfo(JNIEnv *env, jobject, jstring make, jstring model,
                                                           jstring version)
{
	auto str = [env](jstring s) {
		if (s == nullptr) {
			return std::string();
		}
		const char *c = env->GetStringUTFChars(s, nullptr);
		std::string r = c != nullptr ? c : "";
		env->ReleaseStringUTFChars(s, c);
		return r;
	};
	// The Review loader's Java calls (ContentResolver) run on its own thread:
	// the class and methods are looked up here, on the UI thread, where the
	// app's class loader is the current one.
	if (g_vm == nullptr) {
		env->GetJavaVM(&g_vm);
		jclass c = env->FindClass("com/displayxr/camera/MainActivity");
		if (c != nullptr) {
			g_activity_class = (jclass)env->NewGlobalRef(c);
			g_open_for_read = env->GetStaticMethodID(c, "openForRead", "(Ljava/lang/String;)I");
			g_delete_uri = env->GetStaticMethodID(c, "deleteUri", "(Ljava/lang/String;)Z");
			g_list_captures = env->GetStaticMethodID(c, "listOwnCaptures", "()Ljava/lang/String;");
			g_thumbnail_for = env->GetStaticMethodID(c, "thumbnailFor", "(Ljava/lang/String;Z)[B");
			env->DeleteLocalRef(c);
		}
		if (env->ExceptionCheck()) {
			env->ExceptionClear();
		}
	}
	std::lock_guard<std::mutex> lk(g_device_mutex);
	g_make = str(make);
	g_model = str(model);
	g_app_version = str(version);
}

//! Polled: the next finished file to publish, as "path\nname\nmime\nvideo(0|1)\ndate_ms", or null.
extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakePublishRequest(JNIEnv *env, jclass)
{
	PublishRequest r;
	for (;;) {
		{
			std::lock_guard<std::mutex> lk(g_publish_mutex);
			if (g_publish_queue.empty()) {
				return nullptr;
			}
			r = g_publish_queue.front();
			g_publish_queue.pop_front();
		}
		if (g_captures.publish_started(r.path)) {
			break;
		}
		// Deleted in Review a moment ago (its dequeue lost the race): never published.
		unlink(r.path.c_str());
		unlink((r.path + ".xmp").c_str());
		LOGW("capture: %s was deleted before it was published", r.display_name.c_str());
	}
	const std::string s = r.path + "\n" + r.display_name + "\n" + r.mime + "\n" + (r.video ? "1" : "0") + "\n" +
	                      std::to_string(r.date_taken_ms);
	return env->NewStringUTF(s.c_str());
}

//! The publisher's name for a file whose name is taken in the gallery (review #16):
//! "_<n>" before the suffix, keeping "_sbs.mp4" last (FORMAT.md naming).
extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeNameVariant(JNIEnv *env, jclass, jstring name, jint n)
{
	const char *c = env->GetStringUTFChars(name, nullptr);
	const std::string s = name_variant(c != nullptr ? c : "", (uint32_t)n);
	env->ReleaseStringUTFChars(name, c);
	return env->NewStringUTF(s.c_str());
}

//! The publisher's copy of a clip into MediaStore, made fast start (FORMAT.md 3.2):
//! moov before mdat, chunk offsets moved, mdat streamed. @p dst_fd is the MediaStore
//! file, writable and empty. False (logged) on any failure: the caller empties the
//! destination and falls back to a plain byte copy. The private file is never modified.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeCopyFastStart(JNIEnv *env, jclass, jstring src, jint dst_fd)
{
	const char *c = env->GetStringUTFChars(src, nullptr);
	const std::string path = c != nullptr ? c : "";
	env->ReleaseStringUTFChars(src, c);
	const int s = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (s < 0) {
		LOGW("capture: fast-start copy: cannot open %s", path.c_str());
		return JNI_FALSE;
	}
	dxrmedia::Mp4FastStartResult r;
	std::string err;
	const int64_t t0 = mono_ns();
	const bool ok = dxrmedia::mp4_copy_faststart_fd(s, dst_fd, &r, &err);
	close(s);
	if (ok) {
		LOGW("capture: fast-start copy of %s: %.2f MB in %.0f ms, moov %llu B in front%s%s", path.c_str(),
		     r.bytesWritten / 1048576.0, (mono_ns() - t0) / 1e6, (unsigned long long)r.moovBytes,
		     r.copiedAsIs ? " (already fast start: copied as is)" : "", r.co64Promoted ? ", stco promoted to co64" : "");
	} else {
		LOGW("capture: fast-start copy of %s FAILED (%s): the publisher falls back to a plain copy", path.c_str(),
		     err.c_str());
	}
	return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeOnPublished(JNIEnv *env, jclass, jstring path, jstring name, jstring uri,
                                                        jboolean ok)
{
	const char *n = name != nullptr ? env->GetStringUTFChars(name, nullptr) : nullptr;
	const char *u = uri != nullptr ? env->GetStringUTFChars(uri, nullptr) : nullptr;
	const char *p = path != nullptr ? env->GetStringUTFChars(path, nullptr) : nullptr;
	// The session's list follows the file into the gallery (Review reads it there).
	const PublishOutcome po = g_captures.published(p ? p : "", n ? n : "", u ? u : "", ok == JNI_TRUE);
	if (p != nullptr) {
		env->ReleaseStringUTFChars(path, p);
	}
	if (!po.delete_uri.empty()) {
		// Deleted in Review while it was being copied: its gallery row goes now.
		const bool del = java_delete_uri(env, po.delete_uri);
		LOGW("capture: %s was deleted while it was being published: gallery entry %s", n ? n : "?",
		     del ? "removed" : "NOT removed");
	}
	if (!po.unlink_path.empty()) {
		// ... and its copy failed: the private file the publisher kept goes too
		// (the start-up sweep would publish it again).
		unlink(po.unlink_path.c_str());
		unlink((po.unlink_path + ".xmp").c_str());
		LOGW("capture: %s was deleted while it was being published: its unpublished file removed", n ? n : "?");
	}
	if (!po.tombstone.empty()) {
		unlink(po.tombstone.c_str());
	}
	if (ok == JNI_TRUE) {
		LOGW("capture: %s published to the gallery: %s", n ? n : "?", u ? u : "?");
	} else {
		LOGW("capture: %s NOT published (kept in app storage): %s", n ? n : "?", u ? u : "?");
	}
	if (n != nullptr) {
		env->ReleaseStringUTFChars(name, n);
	}
	if (u != nullptr) {
		env->ReleaseStringUTFChars(uri, u);
	}
}

//! Polled: 0 = nothing, else a CaptureFeedback (sound + haptic in the activity).
extern "C" JNIEXPORT jint JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakeFeedback(JNIEnv *, jobject)
{
	return g_feedback.exchange(0);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakeAudioPermissionRequest(JNIEnv *, jobject)
{
	return g_audio_request.exchange(false) ? JNI_TRUE : JNI_FALSE;
}

//! @p decided: the user answered (now or on an earlier run): no need to ask on a video start.
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetAudioPermission(JNIEnv *, jobject, jboolean granted, jboolean decided)
{
	g_audio_granted = granted == JNI_TRUE;
	g_audio_decided = decided == JNI_TRUE || granted == JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeRuntimeUnavailable(JNIEnv *, jobject)
{
	return g_runtime_unavailable ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeXrReady(JNIEnv *, jobject)
{
	std::lock_guard<std::mutex> lk(g_run_mutex);
	return (g_current_run != nullptr && g_current_run->g_instance != XR_NULL_HANDLE) ? JNI_TRUE : JNI_FALSE;
}

extern "C" void
android_main(struct android_app *app)
{
	LOGW("DisplayXR Camera: android_main");
	// A fresh run: no flag of an earlier run in this process survives. The
	// bridge keeps only facts; its queues and one-shot requests start empty.
	{
		std::lock_guard<std::mutex> lk(g_touch_mutex);
		g_touch_queue.clear();
	}
	g_reset_input = false;
	g_permission_request = false;
	g_settings_request = false;
	g_runtime_unavailable = false;
	if (app->activity->externalDataPath != nullptr) {
		g_files_dir = app->activity->externalDataPath;
	}
	Run *run = new Run();
	run->g_app = app;
	{
		std::lock_guard<std::mutex> lk(g_run_mutex);
		g_current_run = run;
	}
	app->userData = run;
	app->onAppCmd = [](struct android_app *a, int32_t cmd) { static_cast<Run *>(a->userData)->handle_cmd(a, cmd); };
	run->g_render_thread = std::thread(&Run::render_thread_main, run);
	// This thread only serves the looper: lifecycle commands and input stay
	// responsive whatever the runtime is doing.
	while (true) {
		int events;
		struct android_poll_source *source;
		while (ALooper_pollAll(-1, nullptr, &events, (void **)&source) >= 0) {
			if (source != nullptr) {
				source->process(app, source);
			}
			if (app->destroyRequested == 0) {
				continue;
			}
			{
				std::lock_guard<std::mutex> lk(g_run_mutex);
				g_current_run = nullptr;
			}
			run->g_render_quit = true;
			run->g_win_cv.notify_all();
			// Bounded: the activity's onDestroy waits for this function on the
			// Java UI thread. A teardown held up by a runtime call (the consent
			// dialog keeps the connection) is left to finish on its own; its run
			// is leaked then, never freed under it.
			for (int i = 0; i < 200 && !run->g_finished; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			if (run->g_finished) {
				run->g_render_thread.join();
				delete run;
			} else {
				LOGW("teardown still waits for the runtime: detached (finishes in the background)");
				run->g_render_thread.detach();
			}
			return;
		}
	}
}

// ---- Review (stage 3) ----

//! The back key: true when Review is open (the activity then hands the key over).
extern "C" JNIEXPORT jboolean JNICALL
Java_com_displayxr_camera_MainActivity_nativeReviewOpen(JNIEnv *, jobject)
{
	return g_review_open.load() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeReviewBack(JNIEnv *, jobject)
{
	g_review_back = true; // the render thread closes Review
}

//! Polled: "uri\nmime" to open in the player app (ACTION_VIEW), or null.
extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakePlayerRequest(JNIEnv *env, jobject)
{
	std::lock_guard<std::mutex> lk(g_player_mutex);
	if (g_player_requests.empty()) {
		return nullptr;
	}
	const std::string r = g_player_requests.front();
	g_player_requests.pop_front();
	return env->NewStringUTF(r.c_str());
}

//! The activity resolved the player app for stills / clips (hides "Open in Player" when not).
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeSetPlayerAvailable(JNIEnv *, jobject, jboolean stills, jboolean clips)
{
	g_player_stills = stills == JNI_TRUE;
	g_player_clips = clips == JNI_TRUE;
}

// ---- Post to Gallery (stage 4, gallery/GalleryPoster.kt) ----

//! Polled: "post\nuri\nname\nmime" or "cancel" for the poster, or null.
extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeTakePostRequest(JNIEnv *env, jobject)
{
	std::lock_guard<std::mutex> lk(g_post_mutex);
	if (g_post_requests.empty()) {
		return nullptr;
	}
	const std::string r = g_post_requests.front();
	g_post_requests.pop_front();
	return env->NewStringUTF(r.c_str());
}

//! The poster's progress (@p active: the busy button's @p label) or its end (@p notice).
extern "C" JNIEXPORT void JNICALL
Java_com_displayxr_camera_MainActivity_nativeOnPostState(JNIEnv *env, jclass, jboolean active, jstring label,
                                                        jstring notice)
{
	auto str = [env](jstring s) {
		std::string o;
		if (s != nullptr) {
			const char *c = env->GetStringUTFChars(s, nullptr);
			o = c != nullptr ? c : "";
			env->ReleaseStringUTFChars(s, c);
		}
		return o;
	};
	PostReport r;
	r.active = active == JNI_TRUE;
	r.label = str(label);
	r.notice = str(notice);
	std::lock_guard<std::mutex> lk(g_post_mutex);
	g_post_reports.push_back(std::move(r));
}

/*!
 * The upload copy of a still (FORMAT.md 1.6, dxrmedia::make_upload_copy): the
 * gallery item open at @p src_fd (read only, not closed here) written to @p dst
 * as the rectified pair only, without dxr:Calibration, the raw lens images or
 * the disparity map. "" on success, else why. The gallery file is never modified.
 */
extern "C" JNIEXPORT jstring JNICALL
Java_com_displayxr_camera_MainActivity_nativeStripForUpload(JNIEnv *env, jclass, jint src_fd, jstring dst)
{
	const char *c = env->GetStringUTFChars(dst, nullptr);
	const std::string path = c != nullptr ? c : "";
	env->ReleaseStringUTFChars(dst, c);
	auto err = [env](const std::string &m) {
		LOGW("gallery post: strip: %s", m.c_str());
		return env->NewStringUTF(m.c_str());
	};
	struct stat st{};
	if (fstat(src_fd, &st) != 0 || st.st_size <= 0) {
		return err("cannot stat the capture");
	}
	if (st.st_size > 64ll * 1024 * 1024) {
		return err("the capture is too large to post");
	}
	std::vector<uint8_t> in((size_t)st.st_size);
	size_t got = 0;
	while (got < in.size()) {
		const ssize_t k = pread(src_fd, in.data() + got, in.size() - got, (off_t)got);
		if (k <= 0) {
			return err("cannot read the capture");
		}
		got += (size_t)k;
	}
	std::vector<uint8_t> out;
	std::string why;
	dxrmedia::UploadCopyReport rep;
	const int64_t t0 = mono_ns();
	if (!dxrmedia::make_upload_copy(dxrmedia::Bytes(in), out, &why, &rep)) {
		return err(why);
	}
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		return err("cannot write the copy");
	}
	size_t put = 0;
	while (put < out.size()) {
		const ssize_t k = write(fd, out.data() + put, out.size() - put);
		if (k <= 0) {
			close(fd);
			unlink(path.c_str());
			return err("cannot write the copy");
		}
		put += (size_t)k;
	}
	close(fd);
	LOGW("gallery post: shareable copy %.2f MB in %.0f ms (the pair only: %d image(s) dropped; %s)",
	     out.size() / 1048576.0, (mono_ns() - t0) / 1e6, rep.imagesDropped,
	     rep.removedCalibration ? "dxr:Calibration removed" : "no dxr:Calibration to remove");
	return env->NewStringUTF("");
}
