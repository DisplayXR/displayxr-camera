// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "review_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace dxrcam {

// ---- clip playback rules ------------------------------------------------------

int64_t
clip_seek_keep_from_us(double to_s, int64_t last_pts_us)
{
	int64_t to_us = (int64_t)std::llround(std::max(0.0, to_s) * 1e6);
	if (last_pts_us >= 0) {
		to_us = std::min(to_us, last_pts_us);
	}
	return to_us - 1000; // a millisecond of slack for rounded timestamps
}

int64_t
clip_picture_time_us(double clock_s, bool playing, bool audio_active, int64_t follow_us)
{
	return (int64_t)std::llround(clock_s * 1e6) + (playing && audio_active ? follow_us : 0);
}

int64_t
clip_follow_update(int64_t follow_us, double av_s)
{
	if (!(av_s < 0 && av_s > -0.5)) {
		return follow_us;
	}
	const double m = av_s * 1e6;
	return follow_us == 0 ? (int64_t)m : (int64_t)(0.7 * (double)follow_us + 0.3 * m);
}

double
clip_present_time_s(int64_t frames_written, int64_t frame_pos, int64_t frame_time_ns, int32_t rate)
{
	return (double)frame_time_ns / 1e9 + (rate > 0 ? (double)(frames_written - frame_pos) / rate : 0.0);
}

// ---- the depth plane slider ------------------------------------------------

namespace {
void
plane_range(float as_shot, float *lo, float *hi)
{
	*lo = std::min(kReviewPlaneLo, as_shot - 0.02f);
	*hi = std::max(kReviewPlaneHi, as_shot + 0.02f);
}
} // namespace

float
plane_to_slider(float c, float as_shot)
{
	float lo, hi;
	plane_range(as_shot, &lo, &hi);
	return std::min(1.0f, std::max(0.0f, (c - lo) / (hi - lo)));
}

float
slider_to_plane(float t, float as_shot)
{
	float lo, hi;
	plane_range(as_shot, &lo, &hi);
	t = std::min(1.0f, std::max(0.0f, t));
	return lo + t * (hi - lo);
}

float
plane_distance_m(float c, float focal_frac, float baseline_mm)
{
	if (!(focal_frac > 0) || !(baseline_mm > 0)) {
		return 0.0f;
	}
	if (!(c > 1e-5f)) {
		return INFINITY;
	}
	return focal_frac * baseline_mm / 1000.0f / c;
}

// ---- ClipTimeline ----------------------------------------------------------

void
ClipTimeline::add(int64_t t_us, const dxrmedia::FrameMeta &m)
{
	const bool valid = m.convergenceValid && std::isfinite(m.convergence);
	if (!t_.empty() && t_us < t_.back()) {
		sorted_ = false;
	}
	t_.push_back(t_us);
	c_.push_back(valid ? m.convergence : 0.0f);
	valid_.push_back(valid ? 1 : 0);
}

void
ClipTimeline::finish()
{
	if (sorted_) {
		return;
	}
	std::vector<size_t> idx(t_.size());
	std::iota(idx.begin(), idx.end(), 0);
	std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return t_[a] < t_[b]; });
	std::vector<int64_t> t;
	std::vector<float> c;
	std::vector<uint8_t> v;
	for (size_t i : idx) {
		t.push_back(t_[i]);
		c.push_back(c_[i]);
		v.push_back(valid_[i]);
	}
	t_.swap(t);
	c_.swap(c);
	valid_.swap(v);
	sorted_ = true;
}

bool
ClipTimeline::range(float *lo, float *hi) const
{
	bool any = false;
	for (size_t k = 0; k < c_.size(); k++) {
		if (!valid_[k]) {
			continue;
		}
		*lo = any ? std::min(*lo, c_[k]) : c_[k];
		*hi = any ? std::max(*hi, c_[k]) : c_[k];
		any = true;
	}
	if (!any && has_static_) {
		*lo = *hi = static_;
		any = true;
	}
	return any;
}

bool
ClipTimeline::at(int64_t t_us, float *c) const
{
	// The latest sample at or before t (the first one before the first sample).
	size_t i = (size_t)(std::upper_bound(t_.begin(), t_.end(), t_us) - t_.begin());
	i = i == 0 ? 0 : i - 1;
	for (size_t k = i + 1; k-- > 0;) {
		if (k < valid_.size() && valid_[k]) {
			*c = c_[k];
			return true;
		}
	}
	// Nothing valid at or before t: the first valid sample after it.
	for (size_t k = i; k < valid_.size(); k++) {
		if (valid_[k]) {
			*c = c_[k];
			return true;
		}
	}
	if (has_static_) {
		*c = static_;
		return true;
	}
	return false;
}

// ---- PlaybackClock ---------------------------------------------------------

double
PlaybackClock::position(double now) const
{
	const double p = playing_ ? pos0_ + (now - t0_) : pos0_;
	return std::min(duration_, std::max(0.0, p));
}

void
PlaybackClock::play(double now)
{
	if (playing_) {
		return;
	}
	if (duration_ > 0 && pos0_ >= duration_ - 1e-3) {
		pos0_ = 0; // at the end: play from the start
	}
	t0_ = now;
	playing_ = true;
}

void
PlaybackClock::pause(double now)
{
	if (!playing_) {
		return;
	}
	pos0_ = position(now);
	playing_ = false;
}

void
PlaybackClock::seek(double s, double now)
{
	pos0_ = std::min(duration_, std::max(0.0, s));
	t0_ = now;
}

bool
PlaybackClock::tick(double now)
{
	if (playing_ && duration_ > 0 && pos0_ + (now - t0_) >= duration_) {
		pos0_ = duration_;
		playing_ = false;
		return true;
	}
	return false;
}

// ---- formatting --------------------------------------------------------------

namespace {
// Days since 1970-01-01 -> civil date (Howard Hinnant's algorithm).
void
civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const unsigned doe = (unsigned)(z - era * 146097);
	const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t yy = (int64_t)yoe + era * 400;
	const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const unsigned mp = (5 * doy + 2) / 153;
	*d = doy - (153 * mp + 2) / 5 + 1;
	*m = mp < 10 ? mp + 3 : mp - 9;
	*y = (int)(yy + (*m <= 2));
}

int64_t
floor_div(int64_t a, int64_t b)
{
	return a / b - ((a % b != 0) && ((a < 0) != (b < 0)));
}
} // namespace

std::string
format_review_when(int64_t taken_ms, int64_t now_ms, int32_t utc_offset_min)
{
	const int64_t off_ms = (int64_t)utc_offset_min * 60000;
	const int64_t lt = taken_ms + off_ms, ln = now_ms + off_ms;
	const int64_t day_t = floor_div(lt, 86400000), day_n = floor_div(ln, 86400000);
	const int64_t ms_of_day = lt - day_t * 86400000;
	const int hh = (int)(ms_of_day / 3600000), mm = (int)(ms_of_day / 60000 % 60);
	char b[64];
	if (day_t == day_n) {
		std::snprintf(b, sizeof b, "Today, %d:%02d", hh, mm);
	} else if (day_t == day_n - 1) {
		std::snprintf(b, sizeof b, "Yesterday, %d:%02d", hh, mm);
	} else {
		static const char *kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
		int y, yn;
		unsigned m, d, mn, dn;
		civil_from_days(day_t, &y, &m, &d);
		civil_from_days(day_n, &yn, &mn, &dn);
		if (y == yn) {
			std::snprintf(b, sizeof b, "%u %s, %d:%02d", d, kMon[m - 1], hh, mm);
		} else {
			std::snprintf(b, sizeof b, "%u %s %d, %d:%02d", d, kMon[m - 1], y, hh, mm);
		}
	}
	return b;
}

std::string
format_review_info(const std::string &camera_label, uint32_t eye_w, uint32_t eye_h)
{
	std::string s = camera_label;
	if (eye_w > 0 && eye_h > 0) {
		char b[64];
		std::snprintf(b, sizeof b, "%u \xC3\x97 %u per eye", eye_w, eye_h);
		if (!s.empty()) {
			s += " \xC2\xB7 ";
		}
		s += b;
	}
	return s;
}

// ---- the screen --------------------------------------------------------------

int
ReviewModel::index_of(const std::vector<CaptureEntry> &list, uint64_t id) const
{
	for (size_t i = 0; i < list.size(); i++) {
		if (list[i].id == id) {
			return (int)i;
		}
	}
	return -1;
}

void
ReviewModel::notice(const std::string &text, double now)
{
	notice_for(text, now, kNoticeSeconds);
}

void
ReviewModel::notice_for(const std::string &text, double now, double seconds)
{
	notice_ = text;
	notice_until_ = now + seconds;
}

ReviewCommands
ReviewModel::show(uint64_t id)
{
	ReviewCommands c;
	if (current_ != 0 && current_ != id) {
		c.unload = true;
	}
	current_ = id;
	load_ = ReviewLoad::Loading;
	media_ = ReviewMedia();
	error_.clear();
	confirm_delete_ = false;
	playing_ = false;
	position_s_ = 0;
	c.load = id;
	return c;
}

ReviewCommands
ReviewModel::open(const std::vector<CaptureEntry> &list, double now)
{
	ReviewCommands c;
	open_ = true;
	show_2d_ = false;
	confirm_delete_ = false;
	notice_.clear();
	if (!post_pending_notice_.empty()) {
		notice_for(post_pending_notice_, now, kPostNoticeSeconds);
		post_pending_notice_.clear();
	}
	hint_now_ = !hint_shown_;
	hint_shown_ = true;
	current_ = 0;
	// The newest capture may still be being written (the thumbnail comes at the
	// shutter, the file a moment later): wait for one newer than what is listed.
	newest_at_open_ = list.empty() ? 0 : list.front().id;
	if (list.empty()) {
		load_ = ReviewLoad::Waiting;
		wait_since_ = now;
		c.log.push_back("review: open (waiting for the capture being saved)");
		return c;
	}
	c = show(list.front().id);
	c.log.push_back("review: open on " + list.front().name);
	return c;
}

void
ReviewModel::post_progress(const std::string &label)
{
	if (posting_id_ != 0 && !label.empty()) {
		post_label_ = label;
	}
}

void
ReviewModel::post_finished(const std::string &text, double now)
{
	posting_id_ = 0;
	post_label_.clear();
	if (text.empty()) {
		return;
	}
	if (open_) {
		notice_for(text, now, kPostNoticeSeconds);
	} else {
		post_pending_notice_ = text;
	}
}

ReviewCommands
ReviewModel::close()
{
	ReviewCommands c;
	if (!open_) {
		return c;
	}
	open_ = false;
	c.close = true;
	c.unload = current_ != 0;
	current_ = 0;
	load_ = ReviewLoad::Idle;
	confirm_delete_ = false;
	playing_ = false;
	c.log.push_back("review: back to the viewfinder");
	return c;
}

ReviewCommands
ReviewModel::tick(const std::vector<CaptureEntry> &list, double now)
{
	ReviewCommands c;
	if (!open_) {
		return c;
	}
	if (!notice_.empty() && now >= notice_until_) {
		notice_.clear();
	}
	if (load_ == ReviewLoad::Waiting) {
		if (!list.empty()) {
			c = show(list.front().id);
			c.log.push_back("review: the capture arrived: " + list.front().name);
		} else if (now - wait_since_ > kWaitSeconds) {
			c = close();
			c.log.push_back("review: no capture arrived: closed");
		}
		return c;
	}
	// The open capture vanished (deleted elsewhere): the next one, or close.
	if (current_ != 0 && index_of(list, current_) < 0) {
		if (list.empty()) {
			return close();
		}
		return show(list.front().id);
	}
	return c;
}

ReviewCommands
ReviewModel::step(int dir, const std::vector<CaptureEntry> &list)
{
	ReviewCommands c;
	const int i = index_of(list, current_);
	if (!open_ || i < 0 || confirm_delete_) {
		return c;
	}
	const int j = i + (dir > 0 ? 1 : -1);
	if (j < 0 || j >= (int)list.size()) {
		return c;
	}
	c = show(list[(size_t)j].id);
	c.log.push_back(std::string("review: ") + (dir > 0 ? "older" : "newer") + ": " + list[(size_t)j].name);
	return c;
}

float
ReviewModel::plane_offset() const
{
	auto it = offsets_.find(current_);
	return it == offsets_.end() ? 0.0f : it->second;
}

float
ReviewModel::display_convergence(float frame_conv, bool frame_valid) const
{
	if (show_2d_) {
		return 0.0f;
	}
	const float base = frame_valid ? frame_conv : (media_.has_convergence ? media_.as_shot : 0.0f);
	return base + plane_offset();
}

float
ReviewModel::display_edge_crop(float shown, const ClipTimeline *track) const
{
	if (show_2d_) {
		return 0.0f;
	}
	float lo = 0, hi = 0;
	if (track != nullptr && track->range(&lo, &hi)) {
		const float off = plane_offset();
		return edge_crop_for(std::max(std::fabs(lo + off), std::fabs(hi + off)));
	}
	return edge_crop_for(shown);
}

void
ReviewModel::loaded(uint64_t id, bool ok, const ReviewMedia &m, const std::string &error)
{
	if (id != current_ || !open_) {
		return; // an answer for a capture the user already left
	}
	if (!ok) {
		load_ = ReviewLoad::Failed;
		error_ = error.empty() ? kCannotOpen : error;
		return;
	}
	media_ = m;
	load_ = ReviewLoad::Ready;
}

void
ReviewModel::playback_failed(uint64_t id, const std::string &error)
{
	if (id != current_ || !open_) {
		return;
	}
	load_ = ReviewLoad::Failed;
	error_ = error.empty() ? kCannotPlay : error;
	playing_ = false;
}

ReviewCommands
ReviewModel::reload(const std::string &why)
{
	ReviewCommands c;
	if (!open_ || current_ == 0) {
		return c;
	}
	load_ = ReviewLoad::Loading;
	error_.clear();
	playing_ = false;
	c.load = current_;
	c.log.push_back(why);
	return c;
}

ReviewCommands
ReviewModel::on_intents(const std::vector<camui::Intent> &intents, const std::vector<CaptureEntry> &list, double now)
{
	ReviewCommands c;
	if (!open_) {
		return c;
	}
	auto merge = [&](ReviewCommands o) {
		c.close = c.close || o.close;
		if (o.load) {
			c.load = o.load;
		}
		c.unload = c.unload || o.unload;
		for (auto &l : o.log) {
			c.log.push_back(l);
		}
	};
	CaptureEntry cur;
	const int cur_i = index_of(list, current_);
	const bool have = cur_i >= 0;
	if (have) {
		cur = list[(size_t)cur_i];
	}
	const bool ready = load_ == ReviewLoad::Ready;
	for (const camui::Intent &in : intents) {
		using K = camui::IntentKind;
		// The confirmation card is modal: only its own answers (and Back) count.
		if (confirm_delete_ && in.kind != K::ConfirmDelete && in.kind != K::CancelDelete && in.kind != K::Back) {
			continue;
		}
		switch (in.kind) {
		case K::Back:
			if (confirm_delete_) {
				confirm_delete_ = false;
				c.log.push_back("review: delete cancelled");
			} else {
				merge(close());
				return c;
			}
			break;
		case K::Toggle2D:
			show_2d_ = in.value > 0.5f;
			c.log.push_back(std::string("review: ") + (show_2d_ ? "2D" : "3D"));
			break;
		case K::Delete:
			if (have) {
				confirm_delete_ = true;
				c.log.push_back("review: delete? " + cur.name);
			}
			break;
		case K::CancelDelete:
			confirm_delete_ = false;
			c.log.push_back("review: delete cancelled");
			break;
		case K::ConfirmDelete: {
			confirm_delete_ = false;
			if (!have) {
				break;
			}
			const uint64_t gone = current_;
			const uint64_t next = id_after_delete(list, gone);
			c.delete_id = gone;
			c.log.push_back("review: delete " + cur.name);
			offsets_.erase(gone);
			// The rail's thumbnail follows the newest capture.
			if (!list.empty() && list.front().id == gone) {
				c.thumbnail_from = list.size() > 1 ? list[1].id : 0;
				if (c.thumbnail_from == 0) {
					c.thumbnail_from = UINT64_MAX; // none left: clear it
				}
			}
			current_ = 0;
			if (next == 0) {
				merge(close());
				c.unload = true;
				return c;
			}
			merge(show(next));
			c.unload = true;
			break;
		}
		case K::ReviewPrev:
		case K::ReviewNext: merge(step(in.kind == K::ReviewNext ? 1 : -1, list)); break;
		case K::OpenInPlayer:
			if (!have) {
				break;
			}
			if (cur.where != CaptureWhere::Published || cur.uri.empty()) {
				notice(kNotPublished, now);
			} else if (!(cur.video ? player_clips_ : player_stills_)) {
				notice(kNoPlayer, now);
			} else {
				c.open_player = true;
				c.player_uri = cur.uri;
				c.player_mime = cur.mime();
				if (cur.video && playing_) {
					c.play = 0; // the player takes over: our clip must not keep sounding behind it
					playing_ = false;
				}
				c.log.push_back("review: open in the player " + cur.uri);
			}
			break;
		case K::PostToGallery:
			if (!have) {
				break;
			}
			if (posting_id_ != 0 && posting_id_ == cur.id) {
				c.cancel_post = true;
				c.log.push_back("review: post to gallery: cancel " + cur.name);
			} else if (posting_id_ != 0) {
				notice(kPostBusy, now);
			} else if (cur.video) {
				notice(kVideoComing, now); // v1 posts stills only (the gallery's video upload is off)
				c.log.push_back("review: post to gallery: a clip (video posting is coming)");
			} else if (cur.where != CaptureWhere::Published || cur.uri.empty()) {
				notice(kNotPublished, now);
			} else {
				c.post = true;
				c.post_uri = cur.uri;
				c.post_name = cur.name;
				c.post_mime = cur.mime();
				posting_id_ = cur.id;
				post_label_ = kPostStarting;
				c.log.push_back("review: post to gallery " + cur.name);
			}
			break;
		case K::SetReviewDepthPlane: {
			if (!ready) {
				break;
			}
			const float as_shot = media_.has_convergence ? media_.as_shot : 0.0f;
			if (in.phase == camui::Phase::Begin) {
				drag_from_ = plane_offset();
			}
			if (in.phase == camui::Phase::Cancel) {
				offsets_[current_] = drag_from_;
			} else {
				float off = slider_to_plane(in.value, as_shot) - as_shot;
				if (std::fabs(off) < 1e-6f) {
					off = 0; // the slider's "as shot" detent
				}
				offsets_[current_] = off;
			}
			if (in.phase == camui::Phase::End || in.phase == camui::Phase::Cancel) {
				char b[96];
				std::snprintf(b, sizeof b, "review: depth plane %+.4f from as shot (view only)", offsets_[current_]);
				c.log.push_back(b);
			}
			break;
		}
		case K::Scrub:
			if (!ready || !media_.video) {
				break;
			}
			c.seek = true;
			c.seek_s = (double)std::min(1.0f, std::max(0.0f, in.value)) * media_.duration_s;
			c.seek_exact = in.phase == camui::Phase::End || in.phase == camui::Phase::Cancel;
			if (c.seek_exact) {
				char b[64];
				std::snprintf(b, sizeof b, "review: scrub to %.2f s", c.seek_s);
				c.log.push_back(b);
			}
			if (in.phase == camui::Phase::Begin && playing_) {
				c.play = 0; // scrubbing pauses
				playing_ = false;
			}
			break;
		case K::PlayPause:
		case K::TapPicture:
			if (load_ == ReviewLoad::Failed && !confirm_delete_) {
				merge(reload("review: try again"));
				break;
			}
			if (ready && media_.video) {
				c.play = playing_ ? 0 : 1;
				playing_ = !playing_;
				c.log.push_back(playing_ ? "review: play" : "review: pause");
			}
			break;
		default: break;
		}
	}
	return c;
}

camui::ReviewState
ReviewModel::ui_state(const std::vector<CaptureEntry> &list, int64_t now_ms, int32_t utc_offset_min) const
{
	camui::ReviewState r;
	const int i = index_of(list, current_);
	CaptureEntry cur;
	if (i >= 0) {
		cur = list[(size_t)i];
	}
	const bool ready = load_ == ReviewLoad::Ready;
	r.is_video = ready ? media_.video : cur.video;
	r.has_depth_map = false; // background blur needs a depth map: not in this stage
	r.show_2d = show_2d_ || (ready && !media_.stereo);
	r.when = i >= 0 ? format_review_when(cur.taken_ms, now_ms, utc_offset_min) : std::string();
	r.info = ready ? format_review_info(media_.camera_label, media_.eye_w, media_.eye_h) : std::string();
	const float as_shot = media_.has_convergence ? media_.as_shot : 0.0f;
	const float shown = as_shot + plane_offset();
	r.depth_plane = plane_to_slider(shown, as_shot);
	r.depth_plane_as_shot = plane_to_slider(as_shot, as_shot);
	r.depth_plane_has_distance = ready && media_.has_scale;
	r.depth_plane_m = r.depth_plane_has_distance ? plane_distance_m(shown, media_.focal_frac, media_.baseline_mm) : 0.0f;
	r.duration_s = media_.duration_s;
	r.position = media_.duration_s > 0 ? (float)std::min(1.0, position_s_ / media_.duration_s) : 0.0f;
	r.playing = playing_;
	r.hint_visible = hint_now_ && ready;
	r.can_open_in_player = i >= 0 && (cur.video ? player_clips_ : player_stills_);
	r.post_available = !(i >= 0 && cur.video); // clips: dimmed, a tap says video posting is coming
	if (posting_id_ != 0 && i >= 0 && cur.id == posting_id_) {
		r.post_busy = true;
		r.post_label = post_label_;
	}
	r.has_prev = i > 0;
	r.has_next = i >= 0 && i + 1 < (int)list.size();
	r.confirm_delete = confirm_delete_;
	r.notice = notice_;
	r.loading = load_ == ReviewLoad::Loading || load_ == ReviewLoad::Waiting;
	r.error = load_ == ReviewLoad::Failed ? error_ : std::string();
	return r;
}

} // namespace dxrcam
