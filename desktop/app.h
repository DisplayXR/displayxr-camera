// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  DXR Camera on the desktop: one window, the live 3D picture, the
 *         camera UI (src/ui) driven by mouse and keyboard, photos into
 *         Pictures/DisplayXR.
 *
 * Threads: the main thread runs the window, the OpenXR frame loop and the UI;
 * the convergence worker measures ten times a second; the camera and the
 * capture stage have their own (desktop_camera.h, still_capture.h).
 *
 * The picture, the UI, the convergence and the still are the phone app's code
 * (src/): this file is to the desktop what android/src/main/cpp/main.cpp is to
 * the phone.
 */

#pragma once

#include "camera_fake.h"
#include "camera_usb.h"
#include "clip_session.h"
#include "desktop_settings.h"
#include "xr_app.h"

#include "camui_overlay.h"
#include "camui_state.h"
#include "convergence.h"
#include "host_intents.h"
#include "nv12_pair_source.h"
#include "preview_renderer.h"
#include "shutter_blink.h"
#include "still_capture.h"
#include "ui_inputs.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dxrcam {

struct AppOptions
{
	std::string camera;       //!< --camera: "" = remembered / first stereo camera, else a selector
	std::string pictures_dir; //!< --output: instead of Pictures/DisplayXR
	std::string commands;     //!< a debug build's command file (poll_commands)
	bool fullscreen = false;
};

class App
{
public:
	~App();
	//! false: error() says why (for the user).
	bool
	init(const AppOptions &options);
	void
	run();
	const std::string &
	error() const
	{
		return error_;
	}

private:
	// Window (main thread)
	bool
	create_window();
	void
	handle_event(const SDL_Event &e);
	static bool SDLCALL
	event_watch(void *self, SDL_Event *e);
	void
	key(const SDL_KeyboardEvent &k);
	void
	pointer(camui::TouchType type, float x, float y);

	// Frame
	void
	frame();
	void
	run_ui(const UiInputs &inputs, const TileLayout &tl);
	void
	carry_out(const HostCommands &c);
	void
	update_comfort(const XrStereoComfortDXR &c, float canvas_w_m, float visible_u);
	void
	update_capture_ui();
	void
	update_source_ui();
	void
	convergence_worker();

	// Cameras
	void
	refresh_devices(bool rescan);
	//! Open devices_[i]; @p chosen: by the user (remembered).
	void
	open_device(int i, bool chosen);
	//! The camera to have when none is open: @p name first, then the rule of default_camera().
	void
	open_default(const std::string &name);
	void
	retry_camera();
	void
	camera_step();
	void
	apply_prefs(const std::string &name);
	void
	card_action();

	// Capture
	void
	shutter();
	bool
	make_shot(ShotContext *ctx);
	void
	toggle_recording();
	//! The thumbnail shows, and opens, the clip at @p path.
	void
	show_clip(const std::string &path);
	void
	update_mic_ui();
	void
	notice(const std::string &text, double seconds);
	void
	open_last_file();
	void
	poll_commands();

	AppOptions opt_;
	std::string error_;
	SDL_Window *window_ = nullptr;
	SDL_MetalView metal_view_ = nullptr;
	uint32_t win_w_ = 0, win_h_ = 0; //!< pixels
	float px_per_unit_ = 1;          //!< window pixels per SDL coordinate
	bool quit_ = false, in_frame_ = false, watching_ = false;

	XrApp xr_;
	PreviewRenderer renderer_;
	Nv12PairSource source_;
	CamuiOverlay ui_;
	Convergence conv_;
	StillCapture still_;
	CaptureHost host_;
	bool capture_ready_ = false, asked_3d_ = false;

	FakeCamera fake_;
	UsbCamera usb_;
	DesktopCamera *camera_ = nullptr; //!< one of the two, for the whole run
	std::vector<CameraDevice> devices_;
	int open_index_ = -1;
	int64_t next_scan_ns_ = 0;
	DesktopSettings settings_;
	std::string settings_path_, sizes_path_;

	std::unique_ptr<ClipSession> clip_; //!< null: this build cannot record
	std::shared_ptr<const CpuStereoFrame> clip_frame_; //!< the clip's first, for its thumbnail
	std::vector<std::string> mics_;
	int64_t next_mics_ns_ = 0;
	std::mutex conv_snapshot_mutex_;
	ConvergenceSnapshot conv_snapshot_; //!< of the picture on screen
	uint64_t conv_generation_ = 0;

	HostUiState host_ui_;
	UiInputs inputs_;
	ViewParams view_;
	LabelThrottle screen_label_;
	ShutterBlink blink_;
	uint64_t seen_frame_ = 0, seen_generation_ = 0;
	uint32_t settled_seen_ = 0, last_cuts_ = 0, reticle_serial_ = 0;
	float picture_gain_ = 0;
	int64_t gain_ns_ = 0, notice_until_ns_ = 0;
	float comfort_front_ = -1, comfort_behind_ = -1;
	int64_t comfort_push_ns_ = 0;
	bool comfort_logged_ = false;

	std::mutex result_mutex_; //!< written by the capture stage's thread
	std::string last_file_;
	std::atomic<uint32_t> thumb_serial_{0};
	std::atomic<bool> capture_failed_{false};

	std::thread conv_thread_;
	std::atomic<bool> conv_quit_{false};
	int64_t next_command_ns_ = 0;
};

} // namespace dxrcam
