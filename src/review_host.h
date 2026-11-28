// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The Review screen on the device: ReviewModel's decisions carried
 *         out. A loader thread reads captures (the private file, or the
 *         gallery copy through the activity's ContentResolver) and decodes
 *         stills; clips play through ClipPlayer; deletes run off the render
 *         thread; the picture goes out as a RectifiedStereoPair through the
 *         viewfinder's own stereo submit (ReviewSource + view_math, fit, the
 *         file's convergence plus the user's view-only adjustment).
 *
 * Camera policy while Review is open (DESIGN.md is silent): the camera session
 * and its stream keep running (returning to the viewfinder is instant and the
 * runtime keeps eye tracking going); the viewfinder is not drawn and nothing
 * is captured.
 *
 * Render thread only, except the platform callbacks (loader thread).
 */
#pragma once

#include "capture_list.h"
#include "review_model.h"
#include "review_source.h"
#include "view_math.h"

#include "camui/camui.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace dxrcam {

class ClipPlayer;

//! What the screen needs from the activity and the capture stage.
struct ReviewPlatform
{
	//! A readable fd of a gallery item (ContentResolver), or -1. Loader thread.
	std::function<int(const std::string &uri)> open_uri;
	//! Delete a gallery item. Loader thread.
	std::function<bool(const std::string &uri)> delete_uri;
	//! Take a private file off the publish queue (it was not taken yet). Loader thread.
	std::function<void(const std::string &path)> dequeue_publish;
	//! ACTION_VIEW in the player app. Render thread.
	std::function<void(const std::string &uri, const std::string &mime)> open_player;
	//! Post to Gallery: hand a published still to the activity's poster
	//! (GalleryPoster.kt, its own thread). Render thread.
	std::function<void(const std::string &uri, const std::string &name, const std::string &mime)> post_to_gallery;
	//! Stop the post in progress. Render thread.
	std::function<void()> cancel_post;
	//! The app's own items in DCIM/DisplayXR, newest first: one per line,
	//! "uri\tname\tmime\tdate_taken_ms". Loader thread.
	std::function<std::string()> list_gallery;
	//! A gallery item's thumbnail (the LEFT eye, ~256 wide, RGBA8). Loader thread.
	std::function<bool(const std::string &uri, bool video, std::vector<uint8_t> *rgba, uint32_t *w, uint32_t *h)>
	    thumbnail_for;
	//! The rail's last-capture thumbnail (null: none left). Render or loader thread.
	std::function<void(const std::vector<uint8_t> *rgba, uint32_t w, uint32_t h)> set_thumbnail;
};

class ReviewHost
{
public:
	ReviewHost();
	~ReviewHost();

	bool
	init(const VkCtx &ctx, uint32_t slots, CaptureList *captures, ReviewPlatform platform);
	//! The device must be idle (the source's images).
	void
	destroy();

	bool
	is_open() const
	{
		return model_.is_open();
	}
	//! The thumbnail was tapped.
	void
	open(double now);
	//! System back / the debug trigger.
	void
	back();
	//! The player app takes stills / clips (the activity resolves it).
	//! Stop the clip's playback (picture and sound) because the app went out of
	//! sight; it stays paused where it was. Render thread.
	void
	pause_playback(const char *why);
	//! Every rendered frame, right after the slot's fence was waited for (Review
	//! open or not): releases what the frames in flight no longer use.
	void
	frame_begun();
	//! The renderer could not draw the imported frames: the clip again, CPU path.
	void
	external_failed(double now);
	void
	set_player_available(bool stills, bool clips)
	{
		model_.set_player_available(stills, clips);
	}
	//! The poster's progress / outcome (render thread; polled from the activity's reports).
	void
	post_progress(const std::string &label)
	{
		model_.post_progress(label);
	}
	void
	post_finished(const std::string &notice, double now)
	{
		model_.post_finished(notice, now);
	}
	//! Decode stills at most this wide per eye (the tile's width).
	void
	set_display_width(uint32_t w)
	{
		display_w_ = w;
	}

	/*!
	 * Render thread, every frame while open, OUTSIDE the render pass: loader
	 * results, the clip's frame, uploads. Fills @p pair and the view (fit,
	 * convergence) when there is a picture.
	 */
	bool
	frame(VkCommandBuffer cmd, uint32_t slot, float canvas_aspect, double now, RectifiedStereoPair *pair,
	      ViewParams *vp);
	//! What camui draws.
	camui::ReviewState
	ui_state(int64_t now_ms, int32_t utc_offset_min) const;
	//! The user's intents (camui) while open.
	void
	on_intents(const std::vector<camui::Intent> &intents, double now);
	//! Debug trigger (debuggable builds): open | next | prev | play | pause |
	//! scrub <0..1> | plane <0..1> | 2d | 3d | delete | back.
	void
	debug(const std::string &cmd, double now);

private:
	struct Job;
	struct Result;
	void
	run(const ReviewCommands &c, double now);
	void
	worker();
	void
	drop_clip();

	ReviewModel model_;
	ReviewSource source_;
	CaptureList *captures_ = nullptr;
	ReviewPlatform platform_;
	uint32_t display_w_ = 1920;
	std::unique_ptr<ClipPlayer> clip_;
	uint64_t clip_id_ = 0;
	std::mutex mutex_;
	std::condition_variable cv_;
	std::deque<std::shared_ptr<Job>> jobs_;      //!< mutex_
	std::deque<std::shared_ptr<Result>> results_; //!< mutex_
	bool quit_ = false;                          //!< mutex_
	std::thread thread_;
	bool ready_ = false;
	bool hw_disabled_ = false;
	std::atomic<uint64_t> load_gen_{1}; //!< bumps on every load / close: older loads are cancelled
	//! Cancel queued loads, close any loaded-but-unconsumed result (any thread may hold none of mutex_).
	void
	cancel_loads(); //!< a hardware frame failed to import: CPU frames from then on
	// measurements (log lines)
	double load_requested_ = 0;   //!< when the open capture's load was asked for
	bool first_logged_ = true;
	double clip_log_t_ = 0;
	float conv_lo_ = 1e9f, conv_hi_ = -1e9f;
};

} // namespace dxrcam
