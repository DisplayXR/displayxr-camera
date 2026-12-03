// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The Review and share screen (docs/UI.md "Review and share"), as pure
 *         logic: which capture is open, what the user's intents do, the depth
 *         plane slider's mapping, a clip's per-frame convergence and its play
 *         clock, and the camui::ReviewState the screen draws. The host
 *         (main.cpp) carries out the commands (load, delete, open the player,
 *         play / pause / seek) and reports back. Host-tested.
 *
 * Convergence is in the file sign throughout (docs/FORMAT.md §0: d = x_left -
 * x_right, fraction of one eye's width). The files store it in that sign and
 * the preview (view_math.h) shows it in that sign, so nothing here converts;
 * the one runtime <-> file conversion stays in convergence.cpp.
 *
 * The depth plane is VIEW-ONLY in this stage: moving the slider changes the
 * convergence the screen shows, never the file (pixels or XMP). The value is
 * kept per capture for the session, so stepping away and back keeps it.
 */
#pragma once

#include "capture_list.h"
#include "view_math.h"

#include "camui/camui.h"
#include "dxrmedia/video.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dxrcam {

// ---- the depth plane slider ------------------------------------------------

//! The slider spans the viewfinder's convergence range (convergence.h kConvMin
//! .. kConvMax), widened to keep the as-shot value inside with a margin.
constexpr float kReviewPlaneLo = -0.05f;
constexpr float kReviewPlaneHi = 0.30f;

//! Convergence @p c (file sign) -> slider position 0..1, for a capture shot at @p as_shot.
float
plane_to_slider(float c, float as_shot);
//! The inverse.
float
slider_to_plane(float t, float as_shot);
//! The plane's distance from the camera, metres: Z = f B / d with f = focal
//! fraction x eye width and d = c x eye width (the widths cancel). INFINITY at
//! or behind infinity (c <= 0); 0 when the scale is unknown.
float
plane_distance_m(float c, float focal_frac, float baseline_mm);

// ---- a clip's convergence over time (FORMAT.md 3.3) ----------------------

class ClipTimeline
{
public:
	//! One metadata sample at presentation time @p t_us.
	void
	add(int64_t t_us, const dxrmedia::FrameMeta &m);
	//! The clip's static convergence (its XMP, the median): the fallback.
	void
	set_static(float c)
	{
		static_ = c;
		has_static_ = true;
	}
	//! Samples sorted by time (call once after the last add()).
	void
	finish();
	/*!
	 * The convergence to show at @p t_us: the latest sample at or before it
	 * whose convergence is valid (the values are already the viewfinder's
	 * filtered ones: no further smoothing), else the static value. False when
	 * the clip has neither.
	 */
	bool
	at(int64_t t_us, float *c) const;
	//! The smallest and largest convergence at() can return over the whole
	//! clip (its valid samples, else the static value). False when it has none.
	bool
	range(float *lo, float *hi) const;
	size_t
	samples() const
	{
		return t_.size();
	}

private:
	std::vector<int64_t> t_;
	std::vector<float> c_;
	std::vector<uint8_t> valid_;
	float static_ = 0;
	bool has_static_ = false;
	bool sorted_ = true;
};

// ---- a clip's play clock ---------------------------------------------------

//! Media time from the wall clock: anchored at play / seek, frozen while paused,
//! stopping at the end. Audio is started from the same anchor (clip_player.h).
class PlaybackClock
{
public:
	void
	set_duration(double s)
	{
		duration_ = s > 0 ? s : 0;
	}
	double
	duration() const
	{
		return duration_;
	}
	//! Play from the current position; at the end, from the start.
	void
	play(double now);
	void
	pause(double now);
	void
	seek(double s, double now);
	double
	position(double now) const;
	bool
	playing() const
	{
		return playing_;
	}
	//! Call every frame: stops at the end. True on the frame it ended.
	bool
	tick(double now);

private:
	double duration_ = 0;
	double pos0_ = 0, t0_ = 0;
	bool playing_ = false;
};

// ---- formatting --------------------------------------------------------------

//! "Today, 10:42", "Yesterday, 10:42", "24 Nov, 10:42", "24 Nov 2025, 10:42"
//! for a capture at @p taken_ms seen at @p now_ms, both in local time at
//! @p utc_offset_min.
std::string
format_review_when(int64_t taken_ms, int64_t now_ms, int32_t utc_offset_min);
//! "Rear camera · 4096 × 3072 per eye"
std::string
format_review_info(const std::string &camera_label, uint32_t eye_w, uint32_t eye_h);

// ---- the screen --------------------------------------------------------------

//! What the loader learned about the open capture.
struct ReviewMedia
{
	bool video = false;
	bool stereo = true;          //!< false: no second view (shown in 2D)
	uint32_t eye_w = 0, eye_h = 0;
	bool has_convergence = false;
	float as_shot = 0;           //!< the file's suggested convergence (clips: the static XMP value)
	bool has_scale = false;      //!< focal fraction and baseline known (distances shown)
	float focal_frac = 0, baseline_mm = 0;
	std::string camera_label;    //!< dxr:CameraName, else "Rear camera" / "Front camera"
	double duration_s = 0;
};

// ---- clip playback rules (ClipPlayer applies them; pure, host-tested) ------

/*!
 * An exact seek to @p to_s: decoded frames before the returned time are dropped.
 * Clamped to the last video sample (@p last_pts_us, < 0 unknown): a container's
 * duration is one frame past it, and a seek to the very end must land ON the
 * last frame, not drop every frame and leave the key frame's preview shown.
 */
int64_t
clip_seek_keep_from_us(double to_s, int64_t last_pts_us);

/*!
 * The media time whose frame the picture shows: the clock, moved by the
 * measured lip-sync offset (@p follow_us <= 0: the sound's output latency)
 * only while sound is actually presented; with no sound (no output, a route
 * change being handled) the picture runs on the wall clock alone.
 */
int64_t
clip_picture_time_us(double clock_s, bool playing, bool audio_active, int64_t follow_us);

/*!
 * The lip-sync offset after one measurement @p av_s (sound minus clock, s):
 * smoothed; implausible values (sound ahead, or half a second late) ignored.
 */
int64_t
clip_follow_update(int64_t follow_us, double av_s);

/*!
 * When the frame written next to an audio stream will be heard (monotonic s):
 * the device presented frame @p frame_pos at @p frame_time_ns, and
 * @p frames_written - @p frame_pos frames are queued before the next one.
 */
double
clip_present_time_s(int64_t frames_written, int64_t frame_pos, int64_t frame_time_ns, int32_t rate);

enum class ReviewLoad : uint32_t
{
	Idle = 0,
	Waiting = 1, //!< opened before the newest capture was finished: shown when it arrives
	Loading = 2,
	Ready = 3,
	Failed = 4,
};

//! What the host must do after a call.
struct ReviewCommands
{
	bool close = false;            //!< back to the viewfinder
	uint64_t load = 0;             //!< open this capture (loader thread)
	bool unload = false;           //!< drop the loaded capture (stop a clip)
	uint64_t delete_id = 0;        //!< delete this capture (CaptureList::remove + its actions)
	bool open_player = false;      //!< ACTION_VIEW player_uri (player_mime)
	std::string player_uri, player_mime;
	int play = -1;                 //!< clips: 1 play, 0 pause, -1 unchanged
	bool seek = false;             //!< clips: seek to seek_s
	double seek_s = 0;
	bool seek_exact = false;       //!< the scrub ended: decode to the exact frame (else the nearest key frame)
	uint64_t thumbnail_from = 0;   //!< the newest capture changed (a delete): show this one's thumbnail (0 = none)
	bool post = false;             //!< Post to Gallery: start posting post_uri (a published still)
	std::string post_uri, post_name, post_mime;
	bool cancel_post = false;      //!< stop the post in progress (the user tapped the busy button)
	std::vector<std::string> log;  //!< one line per user action (WARN)
};

class ReviewModel
{
public:
	//! The thumbnail was tapped: open the newest capture (or wait for it).
	ReviewCommands
	open(const std::vector<CaptureEntry> &newest_first, double now);
	bool
	is_open() const
	{
		return open_;
	}
	//! Back (the screen's button or the system back): to the viewfinder.
	ReviewCommands
	close();
	//! Every frame while open: a waited-for capture arrives, notices expire.
	/*!
	 * The open clip's decoder failed (never came up, or ended without a
	 * picture): the error state, which a tap on the picture or Play retries.
	 */
	void
	playback_failed(uint64_t id, const std::string &error);
	//! Load the open capture again (a retry, or the CPU path after a hardware
	//! failure): Loading, and not playing until the new player says so.
	ReviewCommands
	reload(const std::string &why);

	ReviewCommands
	tick(const std::vector<CaptureEntry> &newest_first, double now);
	//! The user's intents (camui) while open.
	ReviewCommands
	on_intents(const std::vector<camui::Intent> &intents, const std::vector<CaptureEntry> &newest_first, double now);
	//! Debug trigger: step through the list (+1 older, -1 newer).
	ReviewCommands
	step(int dir, const std::vector<CaptureEntry> &newest_first);

	//! The loader's answer for @p id.
	void
	loaded(uint64_t id, bool ok, const ReviewMedia &m, const std::string &error);
	//! A clip's play state, from the player (every frame).
	void
	set_playback(bool playing, double position_s)
	{
		playing_ = playing;
		position_s_ = position_s;
	}
	//! Whether the player app takes each kind (resolved by the activity).
	void
	set_player_available(bool stills, bool clips)
	{
		player_stills_ = stills;
		player_clips_ = clips;
	}

	uint64_t
	current() const
	{
		return current_;
	}
	ReviewLoad
	load_state() const
	{
		return load_;
	}
	const ReviewMedia &
	media() const
	{
		return media_;
	}
	bool
	show_2d() const
	{
		return show_2d_;
	}
	//! The convergence the screen shows: the file's (or the frame's, for a
	//! clip: @p frame_conv when @p frame_valid) plus the user's adjustment.
	float
	display_convergence(float frame_conv, bool frame_valid) const;
	/*!
	 * The common window's edge crop for the picture on screen (view_math.h
	 * edge_crop_for; docs/DESIGN.md "Review's common window"), for
	 * ViewParams::edge_crop. Display only: no file changes.
	 *
	 * A still: from the convergence shown (@p shown, display_convergence()),
	 * so it follows the depth plane slider as it moves (one value per slider
	 * position, nothing to settle after the finger lifts).
	 * A clip (@p track given, with samples): from the LARGEST |convergence|
	 * of the whole clip plus the user's adjustment, one value for the whole
	 * clip, so the picture's size does not follow the per-frame convergence
	 * while it plays. 2D: 0 (no shift, the whole picture).
	 */
	float
	display_edge_crop(float shown, const ClipTimeline *track) const;
	//! The user's adjustment of the open capture (0 = as shot).
	float
	plane_offset() const;

	/*!
	 * Post to Gallery (the activity's poster, src GalleryPoster.kt, runs it off
	 * the render thread and outlives the screen). While a post runs, the posted
	 * capture's button reads @p label ("Uploading… 42 %") and a tap cancels it.
	 */
	void
	post_progress(const std::string &label);
	//! The post ended (done, failed or cancelled): @p notice (may be empty) is
	//! shown now, or the next time the screen opens when it is closed.
	void
	post_finished(const std::string &notice, double now);
	bool
	posting() const
	{
		return posting_id_ != 0;
	}

	//! What camui draws. @p now_ms / @p utc_offset_min: the wall clock for the date.
	camui::ReviewState
	ui_state(const std::vector<CaptureEntry> &newest_first, int64_t now_ms, int32_t utc_offset_min) const;

	// Notices (one line, a few seconds).
	static constexpr const char *kVideoComing = "Video posting is coming.";
	static constexpr const char *kPostBusy = "One post at a time: wait for this one to finish.";
	static constexpr const char *kPostStarting = "Preparing\xE2\x80\xA6";
	static constexpr const char *kNotPublished = "Still saving to the gallery. Try again in a moment.";
	static constexpr const char *kNoPlayer = "Install DXR Media Player to open captures in it.";
	static constexpr const char *kCannotOpen = "This capture cannot be opened.";
	static constexpr const char *kCannotPlay = "This clip could not be played. Tap to try again.";
	static constexpr double kNoticeSeconds = 3.0;
	static constexpr double kPostNoticeSeconds = 5.0; //!< a post's outcome says what to do: longer
	static constexpr double kWaitSeconds = 10.0; //!< longest wait for a capture still being saved

private:
	ReviewCommands
	show(uint64_t id);
	void
	notice(const std::string &text, double now);
	int
	index_of(const std::vector<CaptureEntry> &list, uint64_t id) const;

	bool open_ = false;
	uint64_t current_ = 0;
	ReviewLoad load_ = ReviewLoad::Idle;
	ReviewMedia media_;
	std::string error_;
	bool show_2d_ = false;
	bool confirm_delete_ = false;
	bool playing_ = false;
	double position_s_ = 0;
	bool player_stills_ = false, player_clips_ = false;
	double wait_since_ = 0;
	uint64_t newest_at_open_ = 0;
	std::string notice_;
	double notice_until_ = 0;
	bool hint_shown_ = false;   //!< the "adjustable" hint: once per process
	bool hint_now_ = false;
	std::map<uint64_t, float> offsets_; //!< per capture: the user's depth plane adjustment
	float drag_from_ = 0;               //!< the offset before a slider drag (Cancel restores it)
	uint64_t posting_id_ = 0;           //!< the capture being posted (0 = none)
	std::string post_label_;
	std::string post_pending_notice_;   //!< a post ended while the screen was closed
	void
	notice_for(const std::string &text, double now, double seconds);
};

} // namespace dxrcam
