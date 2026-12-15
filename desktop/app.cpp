// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  DXR Camera on the desktop, see app.h.
 */

#include "app.h"

#include "capture_settings.h"
#include "clip_frame.h"
#include "log.h"
#ifdef _WIN32
#include "microphone_wasapi.h"
#else
#include "microphone_sdl.h"
#endif
#include "mode_keys.h"
#include "mono_clock.h"
#include "thumbnail.h"
#include "view_math.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef DXRCAM_VERSION
#define DXRCAM_VERSION "0.0.0"
#endif

namespace dxrcam {

namespace {

constexpr uint32_t kFramesInFlight = 3;
constexpr int kMinW = 960, kMinH = 540;
constexpr int64_t kScanPeriodNs = 3000000000LL;

double
now_s()
{
	return (double)mono_now_ns() / 1e9;
}

std::string
file_url(const std::string &path)
{
	static const char kHex[] = "0123456789ABCDEF";
	std::string u = "file://";
	if (!path.empty() && path[0] != '/') {
		u += '/'; // C:/...
	}
	for (const char ch : path) {
		const unsigned char c = (unsigned char)ch;
		if (c == '\\') {
			u += '/';
		} else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		           std::strchr("/-_.~:", c) != nullptr) {
			u += (char)c;
		} else {
			u += '%';
			u += kHex[c >> 4];
			u += kHex[c & 15];
		}
	}
	return u;
}

} // namespace

App::~App()
{
	if (watching_) {
		SDL_RemoveEventWatch(&App::event_watch, this);
	}
	conv_quit_ = true;
	if (conv_thread_.joinable()) {
		conv_thread_.join();
	}
	if (camera_ != nullptr) {
		camera_->set_frame_sink(nullptr);
	}
	usb_.close();
	fake_.stop();
	clip_.reset(); // a clip still running is finished and saved; after the cameras, whose threads feed it
	if (xr_.vk().device != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(xr_.vk().device);
	}
	if (capture_ready_) {
		still_.destroy(); // a photo in progress is finished first
	}
	renderer_.set_overlays({});
	ui_.destroy();
	source_.destroy();
	renderer_.destroy();
	xr_.destroy();
	if (metal_view_ != nullptr) {
		SDL_Metal_DestroyView(metal_view_);
	}
	if (window_ != nullptr) {
		SDL_DestroyWindow(window_);
	}
}

// ---------------------------------------------------------------------------
// Start
// ---------------------------------------------------------------------------

bool
App::create_window()
{
	// On the 3D panel, before the session is bound to the window: the display
	// processor works from where the window is.
	const PanelInfo &p = xr_.panel();
	const SDL_Point at = {p.left + 8, p.top + 8};
	SDL_DisplayID disp = SDL_GetDisplayForPoint(&at);
	if (disp == 0) {
		disp = SDL_GetPrimaryDisplay();
	}
	SDL_Rect r = {0, 0, 1280, 800};
	SDL_GetDisplayUsableBounds(disp, &r);
	const int w = std::min(r.w, std::max(kMinW, (int)((float)r.w * 0.85f)));
	const int h = std::min(r.h, std::max(kMinH, std::min((int)((float)r.h * 0.85f), w * 10 / 16)));
	SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#if defined(__APPLE__)
	flags |= SDL_WINDOW_METAL;
#endif
	window_ = SDL_CreateWindow("DXR Camera", w, h, flags);
	if (window_ == nullptr) {
		error_ = std::string("The window could not be made: ") + SDL_GetError();
		return false;
	}
	SDL_SetWindowPosition(window_, r.x + (r.w - w) / 2, r.y + (r.h - h) / 2);
	SDL_SetWindowMinimumSize(window_, kMinW, kMinH);
	SDL_SetWindowAspectRatio(window_, 1.2f, 0.0f); // the UI is a landscape one
	SDL_SyncWindow(window_);
	return true;
}

bool
App::init(const AppOptions &options)
{
	opt_ = options;
	char *pref = SDL_GetPrefPath("DisplayXR", "DXR Camera");
	const std::string config = pref != nullptr ? pref : "";
	SDL_free(pref);
	settings_path_ = config + "desktop.txt";
	sizes_path_ = config + "capture.txt";
	settings_ = load_desktop_settings(settings_path_);

	if (!xr_.init_instance()) {
		error_ = xr_.error();
		return false;
	}
	if (!create_window()) {
		return false;
	}
	void *native = nullptr;
#if defined(_WIN32)
	native = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(__APPLE__)
	metal_view_ = SDL_Metal_CreateView(window_);
	native = metal_view_;
#endif
	if (!xr_.init_session(native)) {
		error_ = xr_.error();
		return false;
	}
	if (!renderer_.init(xr_.vk(), xr_.format(), xr_.mutable_format(), kFramesInFlight)) {
		error_ = "The graphics card could not be set up for the 3D picture.";
		return false;
	}
	if (ui_.init(xr_.vk(), renderer_.overlay_target())) {
		renderer_.set_overlays({&ui_});
	} else {
		LOGE("the camera controls could not be set up");
	}

	// The camera: a synthetic one for the whole run, or the USB cameras.
	FakeOptions fake;
	std::string why;
	const bool is_fake = parse_fake_selector(opt_.camera, &fake, &why);
	if (!is_fake && !why.empty()) {
		error_ = why;
		return false;
	}
	camera_ = is_fake ? (DesktopCamera *)&fake_ : &usb_;
	source_.init(xr_.vk(), camera_, kFramesInFlight);

	// Photos.
	host_.dir = opt_.pictures_dir;
	if (host_.dir.empty()) {
		const char *pics = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
		host_.dir = (pics != nullptr ? std::string(pics) : config) + "DisplayXR";
	}
	if (!SDL_CreateDirectory(host_.dir.c_str())) {
		LOGW("capture: %s cannot be made: %s", host_.dir.c_str(), SDL_GetError());
	}
	host_.software = "DXR Camera " DXRCAM_VERSION;
	host_.publish = [this](const PublishRequest &r) {
		// Written where it stays: nothing to copy, only to remember.
		std::lock_guard<std::mutex> lk(result_mutex_);
		last_file_ = r.path;
	};
	host_.thumbnail = [this](const std::string &, std::vector<uint8_t> px, uint32_t w, uint32_t h) {
		ui_.set_thumbnail(std::move(px), w, h);
		thumb_serial_++;
	};
	host_.feedback = [this](CaptureFeedback f) {
		if (f == CaptureFeedback::Failed) {
			capture_failed_ = true;
		}
	};
	capture_ready_ = still_.init(xr_.vk(), camera_, &host_, kFramesInFlight);
	LOGW("capture: %s into %s", capture_ready_ ? "photos" : "OFF:", host_.dir.c_str());
	if (std::unique_ptr<ClipRecorder> recorder = make_clip_recorder()) {
		// A synthetic camera goes with a synthetic microphone.
		std::unique_ptr<Microphone> mic;
		if (is_fake) {
			mic = std::make_unique<FakeMicrophone>(fake.mic);
		} else {
#ifdef _WIN32
			mic = std::make_unique<WasapiMicrophone>();
#else
			mic = std::make_unique<SdlMicrophone>();
#endif
		}
		clip_ = std::make_unique<ClipSession>(std::move(recorder), std::move(mic));
		clip_->repair_interrupted(host_.dir);
	}

	host_ui_.can_record = host_ui_.source.show_mic = clip_ != nullptr;
	host_ui_.can_pause = false;
	host_ui_.show_keep_originals = false;
	host_ui_.hide_exposure_without_ev = true;
	host_ui_.sizes = load_settings(sizes_path_);
	host_ui_.source.available = true;

	if (is_fake) {
		fake_.start(fake);
		apply_prefs(fake_.name());
		CameraDevice d;
		d.name = fake_.name();
		devices_.push_back(d);
		open_index_ = 0;
	} else {
		refresh_devices(false);
		if (opt_.camera.empty()) {
			open_default("");
		} else {
			const int i = select_camera(devices_, opt_.camera, settings_.last_camera);
			if (i >= 0) {
				open_device(i, false);
			} else {
				LOGW("camera: nothing matches \"%s\"", opt_.camera.c_str());
				usb_.set_state(devices_.empty() ? DesktopCameraState::NoCamera : DesktopCameraState::NotChosen);
			}
		}
	}
	if (clip_ != nullptr) {
		camera_->set_frame_sink([this](const std::shared_ptr<const CpuStereoFrame> &f) {
			ConvergenceSnapshot c;
			{
				std::lock_guard<std::mutex> lk(conv_snapshot_mutex_);
				c = conv_generation_ == f->stream_generation ? conv_snapshot_ : ConvergenceSnapshot();
			}
			clip_->push(f, c);
		});
	}
	conv_thread_ = std::thread(&App::convergence_worker, this);
	if (opt_.fullscreen) {
		SDL_SetWindowFullscreen(window_, true);
	}
	SDL_ShowWindow(window_);
	SDL_RaiseWindow(window_);
	watching_ = SDL_AddEventWatch(&App::event_watch, this);
	return true;
}

void
App::run()
{
	while (!quit_) {
		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			handle_event(e);
		}
		xr_.poll_events();
		if (xr_.exit_requested()) {
			error_ = xr_.error();
			break;
		}
		camera_step();
		poll_commands();
		if (!xr_.running()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			continue;
		}
		frame();
	}
}

// ---------------------------------------------------------------------------
// Window and input
// ---------------------------------------------------------------------------

bool SDLCALL
App::event_watch(void *self, SDL_Event *e)
{
	// While the user drags a window's edge the system holds the event loop (on
	// Windows and macOS): the picture keeps moving from here.
	App *a = (App *)self;
	if (e->type == SDL_EVENT_WINDOW_EXPOSED && SDL_IsMainThread() && !a->in_frame_ && a->xr_.running() && !a->quit_) {
		a->frame();
	}
	return true;
}

void
App::pointer(camui::TouchType type, float x, float y)
{
	camui::TouchEvent t;
	t.type = type;
	t.x = x * px_per_unit_;
	t.y = y * px_per_unit_;
	t.t = now_s();
	if (ui_.ready()) {
		ui_.touch(t);
	}
}

void
App::key(const SDL_KeyboardEvent &k)
{
	if (k.repeat) {
		return;
	}
	const int digit = k.scancode >= SDL_SCANCODE_1 && k.scancode <= SDL_SCANCODE_9 ? k.scancode - SDL_SCANCODE_1 + 1 : 0;
	switch (classify_mode_key(digit, (k.mod & SDL_KMOD_CTRL) != 0, (k.mod & SDL_KMOD_SHIFT) != 0,
	                          (k.mod & SDL_KMOD_ALT) != 0, (k.mod & SDL_KMOD_GUI) != 0)) {
	case ModeKey::Toggle: xr_.request_3d(!xr_.in_3d()); return;
	case ModeKey::Go2D: xr_.request_3d(false); return;
	case ModeKey::Go3D: xr_.request_3d(true); return;
	case ModeKey::Pass: break;
	}
	switch (k.key) {
	case SDLK_SPACE:
	case SDLK_RETURN:
	case SDLK_KP_ENTER: shutter(); return;
	case SDLK_ESCAPE:
		if (host_ui_.source.open || host_ui_.pro_open) {
			host_ui_.source.open = host_ui_.pro_open = false;
		} else if ((SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0) {
			SDL_SetWindowFullscreen(window_, false);
		}
		return;
	case SDLK_F:
	case SDLK_F11: SDL_SetWindowFullscreen(window_, (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) == 0); return;
	default: break;
	}
}

void
App::handle_event(const SDL_Event &e)
{
	switch (e.type) {
	case SDL_EVENT_QUIT:
	case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit_ = true; break;
	case SDL_EVENT_KEY_DOWN: key(e.key); break;
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
		if (e.button.button == SDL_BUTTON_LEFT) {
			SDL_CaptureMouse(true);
			pointer(camui::TouchType::Down, e.button.x, e.button.y);
		}
		break;
	case SDL_EVENT_MOUSE_BUTTON_UP:
		if (e.button.button == SDL_BUTTON_LEFT) {
			SDL_CaptureMouse(false);
			pointer(camui::TouchType::Up, e.button.x, e.button.y);
		}
		break;
	case SDL_EVENT_MOUSE_MOTION:
		if ((e.motion.state & SDL_BUTTON_LMASK) != 0) {
			pointer(camui::TouchType::Move, e.motion.x, e.motion.y);
		}
		break;
	case SDL_EVENT_WINDOW_FOCUS_LOST: ui_.reset_input(); break;
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
		if (camera_ == &usb_ && usb_.state() == DesktopCameraState::Denied) {
			retry_camera(); // back from the system's settings
		}
		break;
	case SDL_EVENT_CAMERA_DEVICE_ADDED:
		if (camera_ == &usb_) {
			refresh_devices(false);
			const DesktopCameraState s = usb_.state();
			if (s == DesktopCameraState::NoCamera || s == DesktopCameraState::NotChosen || s == DesktopCameraState::Lost) {
				open_default(usb_.name());
			}
		}
		break;
	case SDL_EVENT_CAMERA_DEVICE_REMOVED:
		if (camera_ == &usb_) {
			if (usb_.is_open() && usb_.device_id() == e.cdevice.which) {
				usb_.removed();
			}
			refresh_devices(false);
		}
		break;
	default: break;
	}
}

// ---------------------------------------------------------------------------
// Cameras
// ---------------------------------------------------------------------------

void
App::refresh_devices(bool rescan)
{
	const uint32_t open_id = usb_.device_id();
	const bool open = usb_.is_open();
	devices_ = UsbCamera::list(rescan);
	open_index_ = -1;
	for (size_t i = 0; open && i < devices_.size(); i++) {
		if (devices_[i].id == open_id) {
			open_index_ = (int)i;
		}
	}
}

void
App::apply_prefs(const std::string &name)
{
	const auto it = settings_.cameras.find(name);
	const CameraPrefs p = it != settings_.cameras.end() ? it->second : CameraPrefs();
	host_ui_.source.layout = (int)p.layout;
	host_ui_.source.swap_eyes = p.swap_eyes;
	camera_->set_layout(p.layout, p.swap_eyes);
}

void
App::open_device(int i, bool chosen)
{
	if (camera_ != &usb_ || i < 0 || i >= (int)devices_.size() || devices_[(size_t)i].denied) {
		return;
	}
	conv_.hold(false); // a held plane is in the other camera's units
	conv_.automatic();
	apply_prefs(devices_[(size_t)i].name);
	open_index_ = usb_.open(devices_[(size_t)i]) ? i : -1;
	if (chosen && settings_.last_camera != devices_[(size_t)i].name) {
		settings_.last_camera = devices_[(size_t)i].name;
		save_desktop_settings(settings_path_, settings_);
	}
}

void
App::open_default(const std::string &name)
{
	for (size_t i = 0; i < devices_.size() && !name.empty(); i++) {
		if (!devices_[i].denied && devices_[i].name == name) {
			open_device((int)i, false);
			return;
		}
	}
	const int i = default_camera(devices_, settings_.last_camera);
	if (i >= 0) {
		open_device(i, false);
		return;
	}
	if (!name.empty()) {
		usb_.set_state(DesktopCameraState::Lost);
		return;
	}
	const bool any = std::any_of(devices_.begin(), devices_.end(), [](const CameraDevice &d) { return !d.denied; });
	usb_.set_state(any ? DesktopCameraState::NotChosen : DesktopCameraState::NoCamera);
}

void
App::retry_camera()
{
	if (camera_ != &usb_) {
		return;
	}
	const std::string name = usb_.name();
	usb_.close();
	refresh_devices(true);
	open_default(name);
}

void
App::camera_step()
{
#if defined(_WIN32)
	// SDL's Windows driver lists the cameras once and hears of no new one:
	// look again every few seconds while there is nothing to lose by it.
	const int64_t now = mono_now_ns();
	if (camera_ != &usb_ || now < next_scan_ns_) {
		return;
	}
	next_scan_ns_ = now + kScanPeriodNs;
	const DesktopCameraState s = usb_.state();
	if (s == DesktopCameraState::NoCamera || s == DesktopCameraState::NotChosen || s == DesktopCameraState::Lost ||
	    s == DesktopCameraState::Stalled || s == DesktopCameraState::InUse) {
		const std::string name = usb_.name();
		const size_t before = devices_.size();
		usb_.close();
		refresh_devices(true);
		if (s != DesktopCameraState::NotChosen || devices_.size() != before) {
			open_default(name);
		}
	}
#else
	(void)next_scan_ns_;
	(void)kScanPeriodNs;
#endif
}

void
App::card_action()
{
	switch (desktop_card(camera_->state(), camera_->name()).action) {
	case DesktopCardAction::Rescan:
	case DesktopCardAction::Retry: retry_camera(); break;
	case DesktopCardAction::Choose: host_ui_.source.open = true; break;
	case DesktopCardAction::OpenSettings:
#if defined(__APPLE__)
		SDL_OpenURL("x-apple.systempreferences:com.apple.preference.security?Privacy_Camera");
#elif defined(_WIN32)
		SDL_OpenURL("ms-settings:privacy-webcam");
#endif
		break;
	case DesktopCardAction::None: break;
	}
}

void
App::update_source_ui()
{
	camui::SourceState &s = host_ui_.source;
	s.items.clear();
	for (const CameraDevice &d : devices_) {
		camui::SourceState::Item it;
		it.name = d.name;
		it.blocked = d.denied;
		CameraFormat f;
		if (d.denied) {
			it.detail = "Follows the viewer for the 3D display. Never used for pictures";
		} else if (camera_ == &fake_) {
			uint32_t w, h;
			float fps;
			fake_.frame_size(&w, &h, &fps);
			it.detail = stream_text(w, h, fps);
		} else if (choose_format(d, 0, &f)) {
			it.detail = stream_text((uint32_t)f.w, (uint32_t)f.h, (float)format_fps(f));
		} else {
			it.detail = "No format this app can use";
		}
		s.items.push_back(it);
	}
	s.selected = open_index_;
	uint32_t w = 0, h = 0;
	float fps = 0;
	camera_->frame_size(&w, &h, &fps);
	s.show_layout = open_index_ >= 0 && w != 0;
	s.layout_text = !s.show_layout                                  ? ""
	                : camera_->layout_in_force() == EyeLayout::Half ? "Half side by side"
	                                                                : "Full side by side";
}

// ---------------------------------------------------------------------------
// Convergence
// ---------------------------------------------------------------------------

void
App::convergence_worker()
{
	std::vector<float> gl(U_STEREO_AUTO_CELLS), gr(U_STEREO_AUTO_CELLS);
	uint64_t last_index = 0, generation = 0;
	while (!conv_quit_) {
		const int64_t t0 = mono_now_ns();
		const LumaPair l = source_.latest_luma();
		if (l.left != nullptr && l.stream_generation != generation) {
			generation = l.stream_generation;
			conv_.reset(generation);
			last_index = 0;
		}
		if (l.left != nullptr && l.frame_index != last_index &&
		    upright_grids(l.left, l.right, l.pitch, l.eye_w, l.eye_h, 0, gl.data(), gr.data())) {
			last_index = l.frame_index;
			conv_.probe(gl.data(), gr.data(), (uint64_t)mono_now_ns());
		}
		const int64_t left = 100000000LL - (mono_now_ns() - t0);
		if (left > 0) {
			std::this_thread::sleep_for(std::chrono::nanoseconds(left));
		}
	}
}

void
App::update_comfort(const XrStereoComfortDXR &c, float canvas_w_m, float visible_u)
{
	if (c.zone == XR_STEREO_COMFORT_ZONE_DEFAULT_DXR || canvas_w_m <= 0.0f) {
		return; // not filled
	}
	const float f = c.frontDisparityMeters / canvas_w_m * visible_u;
	const float b = std::isfinite(c.behindDisparityMeters) ? c.behindDisparityMeters / canvas_w_m * visible_u : 1e6f;
	comfort_front_ = comfort_front_ < 0 ? f : comfort_front_ + 0.1f * (f - comfort_front_);
	comfort_behind_ = comfort_behind_ < 0 || b > 1e5f ? b : comfort_behind_ + 0.1f * (b - comfort_behind_);
	const int64_t now = mono_now_ns();
	if (now - comfort_push_ns_ < 500000000LL) {
		return;
	}
	comfort_push_ns_ = now;
	if (!comfort_logged_) {
		comfort_logged_ = true;
		LOGW("comfort from the runtime: front %.4f / behind %.4f eye widths (viewer %.2f m, %s)", comfort_front_,
		     comfort_behind_, c.viewerDistanceMeters, c.viewerTracked ? "tracked" : "nominal");
	}
	conv_.set_comfort(comfort_front_, comfort_behind_, true);
}

// ---------------------------------------------------------------------------
// The frame
// ---------------------------------------------------------------------------

void
App::frame()
{
	in_frame_ = true;
	int pw = 0, ph = 0, lw = 0, lh = 0;
	SDL_GetWindowSizeInPixels(window_, &pw, &ph);
	SDL_GetWindowSize(window_, &lw, &lh);
	win_w_ = (uint32_t)std::max(pw, 0);
	win_h_ = (uint32_t)std::max(ph, 0);
	px_per_unit_ = lw > 0 ? (float)pw / (float)lw : 1.0f;

	XrApp::Frame f;
	if (!xr_.begin_frame(win_w_, win_h_, &f)) {
		in_frame_ = false;
		return;
	}
	if (!asked_3d_) {
		// A camera whose whole point is 3D starts in it.
		asked_3d_ = true;
		if (!xr_.in_3d()) {
			xr_.request_3d(true);
		}
	}
	bool drawn = false;
	if (f.render) {
		TileLayout tl;
		tl.view_count = f.submit;
		tl.cols = f.cols;
		tl.rows = f.rows;
		tl.tile_w = f.tile_w;
		tl.tile_h = f.tile_h;

		const CameraStats cs = camera_->stats();
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		const uint32_t slot = renderer_.begin_frame(&cmd);
		RectifiedStereoPair pair;
		const bool have = source_.prepare(cmd, slot, &pair);

		// The shutter blink opens on the first new picture after the still.
		const double t = now_s();
		const uint32_t settled = still_.settled_count();
		if (settled != settled_seen_) {
			settled_seen_ = settled;
			blink_.settled(t);
		}
		if (have && (pair.time.frame_index != seen_frame_ || pair.id.generation != seen_generation_)) {
			seen_frame_ = pair.time.frame_index;
			seen_generation_ = pair.id.generation;
			blink_.new_frame(t);
		}

		const float aspect = win_h_ > 0 ? (float)win_w_ / (float)win_h_ : 16.0f / 9.0f;
		float c = 0;
		bool cv = false;
		ViewParams vp;
		if (have) {
			cv = conv_.value_for_stream(pair.id.generation, (uint64_t)mono_now_ns(), &c);
			vp = view_for_stream(pair.id, pair.eye_w, pair.eye_h, 0, false, aspect, cv ? c : 0.0f);
		} else {
			vp.eye_w = cs.camera.eye_w ? cs.camera.eye_w : 16;
			vp.eye_h = cs.camera.eye_h ? cs.camera.eye_h : 9;
			vp.canvas_aspect = aspect;
			vp.edge_crop = kViewfinderEdgeCrop;
		}
		// The picture shape: whole beside the rail, or filling the window.
		host_ui_.canvas_w = win_w_;
		host_ui_.canvas_h = win_h_;
		host_ui_.framed = false;
		if (have && !viewfinder_fills(host_ui_.sizes, host_ui_.mode == camui::Mode::Photo)) {
			float x0, y0, x1, y1;
			ui_.picture_to_canvas(0, 0, &x0, &y0);
			ui_.picture_to_canvas(1, 1, &x1, &y1);
			CanvasRect free_rect;
			free_rect.x = x0, free_rect.y = y0, free_rect.w = x1 - x0, free_rect.h = y1 - y0;
			const CanvasRect fr = whole_picture_frame(free_rect, win_w_, win_h_, (float)vp.eye_w / (float)vp.eye_h, false);
			vp.fit = true;
			if (fr.w > 0.0f && fr.h > 0.0f) {
				vp.area = fr;
				host_ui_.framed = true;
				host_ui_.frame = fr;
			}
		}
		view_ = vp;
		const ViewMapping mapping = compute_view_mapping(vp);
		{
			const ConvStatus st = conv_.status();
			ConvergenceSnapshot s;
			s.valid = cv;
			s.c = cv ? c : 0.0f;
			s.source = (conv_.held() || conv_.manual()) ? 2 : (st.mode != ConvMode::Auto ? 1 : 0);
			s.range_valid = cv && st.measured;
			s.near_d = st.near_d;
			s.far_d = st.far_d;
			s.scene_cut = cv && st.cuts != last_cuts_;
			last_cuts_ = st.cuts;
			std::lock_guard<std::mutex> lk(conv_snapshot_mutex_);
			conv_snapshot_ = s;
			conv_generation_ = have ? pair.id.generation : 0;
		}
		// Whatever comes after nothing fades in.
		const int64_t ns = mono_now_ns();
		picture_gain_ = have ? std::min(1.0f, picture_gain_ + (float)((double)(ns - gain_ns_) / 0.2e9)) : 0.0f;
		gain_ns_ = ns;
		renderer_.set_picture_gain(picture_gain_);

		const PanelInfo &panel = xr_.panel();
		const float canvas_m = panel.w > 0 ? panel.width_m * (float)win_w_ / (float)panel.w : panel.width_m;
		if (xr_.has_comfort()) {
			update_comfort(f.comfort, canvas_m * (host_ui_.framed ? vp.area.w : 1.0f), mapping.visible_u);
		}

		UiSources src;
		src.camera = cs;
		src.conv = conv_.status();
		src.applied_convergence = vp.convergence;
		src.convergence_valid = cv;
		src.viewer_tracked = xr_.in_3d() && (f.viewer_tracked || !xr_.mode().tracks);
		src.view = vp;
		src.reticle_serial = reticle_serial_;
		if (have) {
			src.shown = pair.id;
			src.shown_w = pair.eye_w;
			src.shown_h = pair.eye_h;
		}
		UiInputs in = build_ui_inputs(src);
		in.meter.screen_label = screen_label_.update(in.meter.screen_label, t);
		in.camera_name = cs.camera.name.empty() ? "No camera" : cs.camera.name; // the name on the device
		if (!have) {
			in.capture_text.clear(); // no picture: no size to name
			in.sizes = SizeOffer();
		}
		// What the camera delivers, not what one eye becomes in square pixels.
		host_ui_.capture_text = have ? stream_text(cs.extent_w, cs.extent_h, shown_rate(cs.camera.max_rate, cs.fps)) : "";
		update_capture_ui();
		update_source_ui();
		update_mic_ui();
		inputs_ = in;
		run_ui(in, tl);

		still_.submit(); // its own command buffer, before the frame's
		drawn = renderer_.render_and_submit(cmd, slot, f.image, xr_.atlas_w(), xr_.atlas_h(), tl, have ? &pair : nullptr,
		                                    mapping, nullptr);
	}
	xr_.end_frame(f, drawn);
	in_frame_ = false;
}

void
App::run_ui(const UiInputs &inputs, const TileLayout &tl)
{
	if (!ui_.ready()) {
		return;
	}
	ui_.set_layout(tl.tile_w, tl.tile_h, win_w_, win_h_);
	float x0, y0, x1, y1;
	ui_.picture_to_canvas(0, 0, &x0, &y0);
	ui_.picture_to_canvas(1, 1, &x1, &y1);
	const PictureRect pic{x0, y0, x1 - x0, y1 - y0};
	host_ui_.depth_plane = conv_.held() ? camui::DepthPlaneMode::Hold : camui::DepthPlaneMode::FollowSubject;
	const camui::State state = to_camui_state(inputs, host_ui_, pic);
	const std::vector<camui::Intent> intents = ui_.update(state, now_s());
	if (!intents.empty()) {
		carry_out(apply_intents(intents, view_, pic, &host_ui_));
	}
}

void
App::carry_out(const HostCommands &c)
{
	for (const std::string &line : c.log) {
		LOGW("%s", line.c_str());
	}
	if (c.clear_hold) {
		conv_.hold(false);
	}
	if (c.card_action) {
		card_action();
	}
	if (c.converge_on_tap) {
		conv_.tap(c.tap_u, c.tap_v);
		reticle_serial_++;
	}
	if (c.sizes_changed && !save_settings(sizes_path_, host_ui_.sizes)) {
		LOGW("capture sizes: could not be saved to %s", sizes_path_.c_str());
	}
	if (c.shutter) {
		shutter();
	}
	if (c.open_review) {
		open_last_file();
	}
	if (c.automatic) {
		conv_.automatic();
	}
	if (c.hold >= 0) {
		conv_.hold(c.hold == 1);
		host_ui_.depth_plane_m = 0; // no calibration: no distance to show
	}
	if (c.rescan_sources) {
		// A camera that is streaming keeps streaming: SDL lists again only when none is open.
		if (camera_ == &usb_) {
			const DesktopCameraState s = usb_.state();
			if (s == DesktopCameraState::Streaming || s == DesktopCameraState::Opening) {
#if defined(_WIN32)
				retry_camera(); // the only way to see a new one there: a blink of the picture
#else
				refresh_devices(false);
#endif
			} else {
				retry_camera();
			}
		}
	}
	if (c.select_source >= 0) {
		if (c.select_source != open_index_ || camera_->state() != DesktopCameraState::Streaming) {
			open_device(c.select_source, true);
		}
	}
	if (c.select_mic >= 0 && c.select_mic < (int)host_ui_.source.mics.size()) {
		MicChoice m;
		if (c.select_mic == 1) {
			m.kind = MicChoice::Kind::Off;
		} else if (c.select_mic > 1) {
			m.kind = MicChoice::Kind::Named;
			m.name = host_ui_.source.mics[(size_t)c.select_mic].name;
		}
		settings_.mic = m;
		if (!save_desktop_settings(settings_path_, settings_)) {
			LOGW("settings: could not be saved to %s", settings_path_.c_str());
		}
	}
	if (c.source_layout >= 0 || c.swap_eyes >= 0) {
		if (c.source_layout >= 0) {
			host_ui_.source.layout = c.source_layout;
		}
		if (c.swap_eyes >= 0) {
			host_ui_.source.swap_eyes = c.swap_eyes != 0;
		}
		CameraPrefs p;
		p.layout = (EyeLayout)host_ui_.source.layout;
		p.swap_eyes = host_ui_.source.swap_eyes;
		camera_->set_layout(p.layout, p.swap_eyes);
		if (!camera_->name().empty()) {
			settings_.cameras[camera_->name()] = p;
			if (!save_desktop_settings(settings_path_, settings_)) {
				LOGW("settings: could not be saved to %s", settings_path_.c_str());
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------

void
App::notice(const std::string &text, double seconds)
{
	host_ui_.notice = text;
	notice_until_ns_ = mono_now_ns() + (int64_t)(seconds * 1e9);
}

bool
App::make_shot(ShotContext *ctx)
{
	ctx->frame = camera_->latest();
	if (!ctx->frame || !ctx->frame->id.valid) {
		return false;
	}
	ctx->cs = camera_->stats();
	ctx->cs_matches = ctx->cs.stream_generation == ctx->frame->id.generation;
	if (conv_generation_ == ctx->frame->id.generation) {
		ctx->conv = conv_snapshot_;
	}
	ctx->time = wall_time_now();
	ctx->t_ns = mono_now_ns();
	const float aspect = win_h_ > 0 ? (float)win_w_ / (float)win_h_ : 0.0f;
	ctx->crop_aspect = capture_crop_aspect(host_ui_.sizes, host_ui_.mode == camui::Mode::Photo, aspect);
	return true;
}

void
App::shutter()
{
	if (host_ui_.mode == camui::Mode::Video && clip_ != nullptr) {
		toggle_recording();
		return;
	}
	if (!capture_ready_) {
		notice("Photos cannot be saved on this computer", 3);
		return;
	}
	ShotContext ctx;
	if (!make_shot(&ctx)) {
		notice("No picture to save yet", 2);
		return;
	}
	if (!still_.shoot(ctx)) {
		notice("Still saving the last photos", 2);
		return;
	}
	blink_.press(now_s());
}

void
App::toggle_recording()
{
	if (clip_->phase() == ClipPhase::Recording || clip_->phase() == ClipPhase::WaitingMic) {
		clip_->stop();
		return;
	}
	ClipSetup c;
	c.folder = host_.dir;
	c.camera = camera_->name();
	c.software = host_.software;
	c.mic = settings_.mic;
	uint32_t w, h;
	float fps = 0;
	camera_->frame_size(&w, &h, &fps);
	const float measured = camera_->stats().fps;
	c.fps = fps > 0 ? fps : measured; // the format's: frames keep their own times, and fewer than these are said
	c.measured_fps = measured;
	const std::shared_ptr<const CpuStereoFrame> f = camera_->latest();
	std::string why;
	if (!f) {
		notice("No picture to record yet", 2);
	} else if (!clip_->start(c, f, &why)) {
		notice("Not recording: " + why, 4);
	} else {
		clip_frame_ = f;
		camera_->take_copy_ms();
	}
}

void
App::show_clip(const std::string &path)
{
	std::vector<uint8_t> buffer, px;
	Nv12Planes p;
	Nv12Image img;
	uint32_t h = 0;
	if (clip_frame_ && clip_planes(*clip_frame_, &buffer, &p)) {
		clip_eye_size(*clip_frame_, &img.eye_w, &img.eye_h);
		img.y = p.y;
		img.uv = p.uv;
		img.y_pitch = (uint32_t)p.y_pitch;
		img.uv_pitch = (uint32_t)p.uv_pitch;
		if (make_thumbnail(img, nullptr, false, 256, &px, &h)) {
			ui_.set_thumbnail(std::move(px), 256, h);
			thumb_serial_++;
		}
	}
	clip_frame_.reset();
	std::lock_guard<std::mutex> lk(result_mutex_);
	last_file_ = path;
}

void
App::update_mic_ui()
{
	camui::SourceState &s = host_ui_.source;
	if (clip_ == nullptr || !s.open) {
		s.mic_open = false;
		next_mics_ns_ = 0;
		return;
	}
	const int64_t now = mono_now_ns();
	if (now >= next_mics_ns_) { // listing them opens none
		next_mics_ns_ = now + 2000000000LL;
		mics_ = clip_->microphone().names();
	}
	const MicChoice &c = settings_.mic;
	const int used = choose_microphone(mics_, c, camera_->name());
	const std::string used_name = mics_.empty()        ? "No microphone found"
	                              : used == kMicSystem ? "The system's microphone"
	                                                   : mics_[(size_t)used];
	s.mics.clear();
	s.mics.push_back({"Automatic", "The camera's own, or the system's", false});
	s.mics.push_back({"Off", "Videos without sound", false});
	s.mic_selected = c.kind == MicChoice::Kind::Off ? 1 : 0;
	for (const std::string &name : mics_) {
		if (c.kind == MicChoice::Kind::Named && name == c.name) {
			s.mic_selected = (int)s.mics.size();
		}
		s.mics.push_back({name, "", false});
	}
	if (c.kind == MicChoice::Kind::Named && s.mic_selected == 0) {
		s.mic_selected = (int)s.mics.size();
		s.mics.push_back({c.name, "Not connected. Automatic until it is back", true});
	}
	s.mic_text = c.kind == MicChoice::Kind::Off ? "Off" : used_name;
	if (c.kind != MicChoice::Kind::Off && clip_->microphone().permission() == MicPermission::Denied) {
		s.mic_text = "Access is off in the system's settings";
	}
}

void
App::update_capture_ui()
{
	const int64_t now = mono_now_ns();
	host_ui_.shutter_veil = blink_.veil((double)now / 1e9);
	host_ui_.thumbnail_serial = thumb_serial_.load();
	float aspect = 1.0f;
	host_ui_.thumbnail = ui_.thumbnail(&aspect);
	host_ui_.thumbnail_aspect = aspect;
	if (clip_ != nullptr) {
		clip_->poll(camera_->state() == DesktopCameraState::Streaming);
		const ClipPhase phase = clip_->phase();
		host_ui_.rec = phase == ClipPhase::Recording ? camui::RecState::Recording : camui::RecState::Idle;
		host_ui_.rec_elapsed_s = clip_->elapsed_s();
		host_ui_.clip_target_s = kGalleryClipSeconds;
		std::string path;
		if (clip_->take_saved(&path)) {
			LOGW("video: the camera's frame copied in %.2f ms", camera_->take_copy_ms());
			show_clip(path);
		}
		ClipNotice n;
		if (clip_->take_notice(&n)) {
			notice(n.text, n.seconds);
		} else if (phase == ClipPhase::WaitingMic) {
			notice("The video starts when you have answered about the microphone", 0.5);
		} else if (phase == ClipPhase::Saving) {
			notice("Saving the video", 0.5);
		}
	}
	if (capture_failed_.exchange(false)) {
		notice("The photo could not be saved", 4);
	}
	if (now < notice_until_ns_) {
		return;
	}
	// For as long as it holds: 2D is the user's choice here, not a lost viewer.
	host_ui_.notice = xr_.in_3d() ? "" : "Showing 2D. Press Ctrl+Shift+3 for 3D";
}

void
App::open_last_file()
{
	std::string path;
	{
		std::lock_guard<std::mutex> lk(result_mutex_);
		path = last_file_;
	}
	if (path.empty()) {
		return;
	}
	LOGW("opening %s", path.c_str());
	if (!SDL_OpenURL(file_url(path).c_str())) {
		notice("No app opens this file", 3);
	}
}

//! Unattended checks (a build with DXRCAM_DEBUG_TRIGGERS): one command a line in
//! the file named by --commands, taken and deleted twice a second.
void
App::poll_commands()
{
#ifdef DXRCAM_DEBUG_TRIGGERS
	const int64_t now = mono_now_ns();
	if (opt_.commands.empty() || now < next_command_ns_) {
		return;
	}
	next_command_ns_ = now + 250000000LL;
	size_t n = 0;
	char *text = (char *)SDL_LoadFile(opt_.commands.c_str(), &n);
	if (text == nullptr) {
		return;
	}
	SDL_RemovePath(opt_.commands.c_str());
	for (char *line = std::strtok(text, "\r\n"); line != nullptr; line = std::strtok(nullptr, "\r\n")) {
		LOGW("command: %s", line);
		float x, y;
		int w, h;
		if (std::strcmp(line, "photo") == 0) {
			shutter();
		} else if (std::strcmp(line, "quit") == 0) {
			quit_ = true;
		} else if (std::strcmp(line, "2d") == 0 || std::strcmp(line, "3d") == 0) {
			xr_.request_3d(line[0] == '3');
		} else if (std::strcmp(line, "picker") == 0) {
			host_ui_.source.open = !host_ui_.source.open;
		} else if (std::strcmp(line, "video") == 0 && clip_ != nullptr) {
			host_ui_.mode = host_ui_.mode == camui::Mode::Video ? camui::Mode::Photo : camui::Mode::Video;
		} else if (std::sscanf(line, "click %f %f", &x, &y) == 2) { // fractions of the window
			const float u = (float)win_w_ / px_per_unit_, v = (float)win_h_ / px_per_unit_;
			pointer(camui::TouchType::Down, x * u, y * v);
			pointer(camui::TouchType::Up, x * u, y * v);
		} else if (std::sscanf(line, "size %d %d", &w, &h) == 2) {
			SDL_SetWindowSize(window_, w, h);
		}
	}
	SDL_free(text);
#endif
}

} // namespace dxrcam
