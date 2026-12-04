// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "review_host.h"
#include "clip_player.h"
#include "log.h"
#include "review_media.h"

#include <fcntl.h>
#include <cstdio>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>

namespace {
double
now_s()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
} // namespace

namespace dxrcam {

struct ReviewHost::Job
{
	enum class Kind { Load, Delete, Scan, Thumb } kind = Kind::Load;
	CaptureEntry entry;
	uint32_t max_w = 1920;
	bool hardware = false; //!< a clip: decode into hardware buffers
	uint64_t gen = 0;      //!< load_gen_ when asked: stale (cancelled) once it moved
	DeleteAction del;
};

struct ReviewHost::Result
{
	uint64_t id = 0;
	bool ok = false;
	ReviewMedia media;
	std::string error;
	std::shared_ptr<StillPixels> still;
	std::unique_ptr<ClipPlayer> clip;
};

ReviewHost::ReviewHost() = default;

ReviewHost::~ReviewHost()
{
	destroy();
}

bool
ReviewHost::init(const VkCtx &ctx, uint32_t slots, CaptureList *captures, ReviewPlatform platform)
{
	captures_ = captures;
	platform_ = std::move(platform);
	source_.init(ctx, slots);
	{
		std::lock_guard<std::mutex> lk(mutex_);
		quit_ = false;
	}
	thread_ = std::thread(&ReviewHost::worker, this);
	ready_ = true;
	// Earlier captures (the app's own gallery items): scanned once per process,
	// off the render thread; the rail then shows the newest capture's thumbnail.
	static std::atomic<bool> scanned{false};
	auto j = std::make_shared<Job>();
	j->kind = scanned.exchange(true) ? Job::Kind::Thumb : Job::Kind::Scan;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		jobs_.push_back(j);
	}
	cv_.notify_all();
	return true;
}

void
ReviewHost::destroy()
{
	if (!ready_) {
		return;
	}
	{
		std::lock_guard<std::mutex> lk(mutex_);
		quit_ = true;
		jobs_.clear();
	}
	cv_.notify_all();
	if (thread_.joinable()) {
		thread_.join();
	}
	drop_clip();
	cancel_loads(); // a loaded clip still in a result closes too
	model_.close();
	source_.destroy();
	ready_ = false;
}

void
ReviewHost::drop_clip()
{
	if (!clip_) {
		return;
	}
	// Closing joins the decoder threads (a few ms, bounded by a codec call):
	// off the render thread.
	const bool hw = clip_->hardware();
	ClipPlayer::close_async(std::move(clip_));
	clip_id_ = 0;
	if (hw) {
		source_.release_imports(); // its buffers (waits for the GPU once)
	}
}

void
ReviewHost::open(double now)
{
	if (!ready_ || model_.is_open()) {
		return;
	}
	run(model_.open(captures_->newest_first(), now), now);
}

void
ReviewHost::back()
{
	run(model_.close(), 0);
}

void
ReviewHost::run(const ReviewCommands &c, double now)
{
	(void)now;
	for (const std::string &l : c.log) {
		LOGW("%s", l.c_str());
	}
	if (c.unload || c.close || c.load) {
		source_.clear();
		drop_clip();
		cancel_loads(); // a load in flight is for something no longer asked for
	}
	if (c.delete_id) {
		auto j = std::make_shared<Job>();
		j->kind = Job::Kind::Delete;
		j->del = captures_->remove(c.delete_id);
		{
			std::lock_guard<std::mutex> lk(mutex_);
			jobs_.push_back(j);
		}
		cv_.notify_all();
	}
	if (c.thumbnail_from && platform_.set_thumbnail) {
		CaptureEntry e;
		if (c.thumbnail_from != UINT64_MAX && captures_->get(c.thumbnail_from, &e) && e.thumb) {
			platform_.set_thumbnail(e.thumb.get(), e.thumb_w, e.thumb_h);
		} else if (c.thumbnail_from != UINT64_MAX) {
			// Not loaded yet (an earlier capture): the loader fetches the newest one's.
			auto j = std::make_shared<Job>();
			j->kind = Job::Kind::Thumb;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				jobs_.push_back(j);
			}
			cv_.notify_all();
		} else {
			platform_.set_thumbnail(nullptr, 0, 0);
		}
	}
	if (c.load) {
		CaptureEntry e;
		if (captures_->get(c.load, &e)) {
			load_requested_ = now_s();
			first_logged_ = false;
			auto j = std::make_shared<Job>();
			j->kind = Job::Kind::Load;
			j->entry = e;
			j->max_w = display_w_;
			j->hardware = source_.hardware_frames() && !hw_disabled_;
			j->gen = load_gen_.load();
			{
				std::lock_guard<std::mutex> lk(mutex_);
				// Latest wins: a load still waiting is replaced (stepping fast).
				for (auto it = jobs_.begin(); it != jobs_.end();) {
					it = (*it)->kind == Job::Kind::Load ? jobs_.erase(it) : it + 1;
				}
				jobs_.push_back(j);
			}
			cv_.notify_all();
		}
	}
	if (c.post) {
		if (platform_.post_to_gallery) {
			platform_.post_to_gallery(c.post_uri, c.post_name, c.post_mime);
		} else {
			model_.post_finished("Posting is not available in this build.", now);
		}
	}
	if (c.cancel_post && platform_.cancel_post) {
		platform_.cancel_post();
	}
	if (c.open_player && platform_.open_player) {
		platform_.open_player(c.player_uri, c.player_mime);
	}
	if (clip_) {
		if (c.seek) {
			clip_->seek(c.seek_s, c.seek_exact);
		}
		if (c.play == 1) {
			clip_->play();
		} else if (c.play == 0) {
			clip_->pause();
		}
	}
}

void
ReviewHost::worker()
{
	for (;;) {
		std::shared_ptr<Job> j;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			cv_.wait(lk, [this] { return quit_ || !jobs_.empty(); });
			if (quit_) {
				return;
			}
			j = jobs_.front();
			jobs_.pop_front();
		}
		if (j->kind == Job::Kind::Scan || j->kind == Job::Kind::Thumb) {
			if (j->kind == Job::Kind::Scan && platform_.list_gallery) {
				const int64_t t0 = (int64_t)(now_s() * 1000);
				const std::string rows = platform_.list_gallery();
				size_t added = 0, start = 0;
				while (start < rows.size()) {
					size_t end = rows.find('\n', start);
					if (end == std::string::npos) {
						end = rows.size();
					}
					const std::string line = rows.substr(start, end - start);
					start = end + 1;
					size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1),
					       c = b == std::string::npos ? b : line.find('\t', b + 1);
					if (c == std::string::npos) {
						continue;
					}
					const std::string mime = line.substr(b + 1, c - b - 1);
					added += captures_->add_gallery(line.substr(0, a), line.substr(a + 1, b - a - 1),
					                                mime.compare(0, 6, "video/") == 0,
					                                std::atoll(line.c_str() + c + 1)) != 0;
				}
				LOGW("review: %zu earlier captures in the gallery (scan %lld ms)", added,
				     (long long)((int64_t)(now_s() * 1000) - t0));
			}
			// The rail shows the newest capture: fetch its thumbnail if it has none.
			const auto list = captures_->newest_first();
			if (!list.empty() && platform_.set_thumbnail) {
				CaptureEntry e = list.front();
				if (!e.thumb && e.where == CaptureWhere::Published && platform_.thumbnail_for) {
					std::vector<uint8_t> px;
					uint32_t w = 0, h = 0;
					if (platform_.thumbnail_for(e.uri, e.video, &px, &w, &h)) {
						captures_->set_thumbnail(e.id, px, w, h);
						e.thumb = std::make_shared<const std::vector<uint8_t>>(std::move(px));
						e.thumb_w = w;
						e.thumb_h = h;
					}
				}
				if (e.thumb) {
					platform_.set_thumbnail(e.thumb.get(), e.thumb_w, e.thumb_h);
				}
			}
			continue;
		}
		if (j->kind == Job::Kind::Delete) {
			const DeleteAction &a = j->del;
			if (a.dequeue && platform_.dequeue_publish) {
				platform_.dequeue_publish(a.unlink_path);
			}
			if (!a.tombstone.empty()) {
				// Being published: the publisher's report finishes the delete; until
				// then this marker keeps the start-up sweep from publishing it.
				if (FILE *f = std::fopen(a.tombstone.c_str(), "wb")) {
					std::fclose(f);
				}
			}
			if (!a.unlink_path.empty()) {
				unlink(a.unlink_path.c_str());
				unlink((a.unlink_path + ".xmp").c_str());
			}
			bool ok = true;
			if (!a.delete_uri.empty() && platform_.delete_uri) {
				ok = platform_.delete_uri(a.delete_uri);
			}
			LOGW("review: deleted%s%s%s%s", a.unlink_path.empty() ? "" : " the private file",
			     a.delete_uri.empty() ? "" : (ok ? " the gallery entry" : " (the gallery entry REFUSED the delete)"),
			     a.after_publish ? " (being published: its gallery entry goes when the copy ends)" : "",
			     a.found ? "" : " nothing (unknown capture)");
			continue;
		}
		// Load.
		const double t_load = now_s();
		double t_read = 0, t_decode = 0;
		auto r = std::make_shared<Result>();
		r->id = j->entry.id;
		const CaptureEntry &e = j->entry;
		int fd = -1;
		if (e.where == CaptureWhere::Published && platform_.open_uri) {
			fd = platform_.open_uri(e.uri);
		}
		if (fd < 0 && !e.path.empty()) {
			fd = ::open(e.path.c_str(), O_RDONLY | O_CLOEXEC);
		}
		if (fd < 0) {
			r->error = "This capture cannot be read.";
		} else if (!e.video) {
			std::vector<uint8_t> bytes;
			ReviewStill s;
			std::string err;
			const bool read_ok = read_fd_fully(fd, &bytes, (size_t)512 << 20);
			t_read = now_s() - t_load;
			if (read_ok && load_review_still(bytes, j->max_w, &s, &err)) {
				t_decode = now_s() - t_load - t_read;
				LOGW("review: still %s: %u x %u per eye -> %u x %u shown; read %.0f ms (%.1f MB), decode + scale %.0f ms",
				     e.name.c_str(), s.media.eye_w, s.media.eye_h, s.w, s.h, t_read * 1e3, bytes.size() / 1048576.0,
				     t_decode * 1e3);
				auto px = std::make_shared<StillPixels>();
				px->w = s.w;
				px->h = s.h;
				px->left = std::move(s.left);
				px->right = std::move(s.right);
				r->still = px;
				r->media = s.media;
				r->ok = true;
			} else {
				LOGW("review: %s: %s", e.name.c_str(), err.c_str());
			}
			::close(fd);
		} else {
			std::string err;
			ReviewMedia m;
			load_review_clip_meta(fd, &m, &err);
			// The last clip's decoder must be gone first (closing on its own
			// thread): two 3840x1440 decoders at once can starve the new one.
			if (!ClipPlayer::wait_for_closes(3000)) {
				LOGW("review: the previous clip is still closing after 3 s: opening anyway");
			}
			if (j->gen != load_gen_.load()) {
				::close(fd); // cancelled while it waited (Back, another capture)
				continue;
			}
			auto p = std::make_unique<ClipPlayer>();
			if (p->open(fd, m.has_convergence, m.as_shot, j->hardware, &err)) { // the player takes the fd
				m.video = true;
				m.duration_s = p->duration();
				if (m.eye_w == 0) {
					m.eye_w = p->eye_w();
					m.eye_h = p->eye_h();
				}
				r->media = m;
				r->clip = std::move(p);
				r->ok = true;
			} else {
				LOGW("review: %s: %s", e.name.c_str(), err.c_str());
			}
		}
		std::unique_lock<std::mutex> lk(mutex_);
		if (j->gen != load_gen_.load() || quit_) {
			// Cancelled (Review closed, or another capture asked for): nothing of
			// it may stay alive behind the viewfinder (a started decoder, its
			// threads, its fd, its reader's buffers).
			lk.unlock();
			ClipPlayer::close_async(std::move(r->clip));
			continue;
		}
		results_.push_back(r);
	}
}

void
ReviewHost::cancel_loads()
{
	load_gen_++;
	std::deque<std::shared_ptr<Result>> rs;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		for (auto it = jobs_.begin(); it != jobs_.end();) {
			it = (*it)->kind == Job::Kind::Load ? jobs_.erase(it) : it + 1;
		}
		rs.swap(results_);
	}
	for (auto &r : rs) {
		ClipPlayer::close_async(std::move(r->clip));
	}
}

bool
ReviewHost::frame(VkCommandBuffer cmd, uint32_t slot, float canvas_aspect, double now, RectifiedStereoPair *pair,
                  ViewParams *vp)
{
	// The loader's answers (only the open capture's count).
	std::deque<std::shared_ptr<Result>> rs;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		rs.swap(results_);
	}
	for (auto &r : rs) {
		if (r->id != model_.current()) {
			if (r->clip) {
				ClipPlayer::close_async(std::move(r->clip));
			}
			continue;
		}
		model_.loaded(r->id, r->ok, r->media, r->error);
		if (r->still) {
			source_.set_still(r->still);
		}
		if (r->clip) {
			drop_clip();
			clip_ = std::move(r->clip);
			clip_id_ = r->id;
		}
	}
	run(model_.tick(captures_->newest_first(), now), now);

	// A decoder that never came up (or ended without a picture): say so, with a
	// retry, instead of a black picture.
	std::string clip_error;
	if (clip_ && clip_->failed(&clip_error)) {
		LOGW("review: the clip (capture %llu) cannot be played: %s", (unsigned long long)clip_id_, clip_error.c_str());
		model_.playback_failed(clip_id_, ReviewModel::kCannotPlay);
		drop_clip();
		source_.clear();
	}

	float frame_conv = 0;
	bool frame_valid = false;
	if (clip_) {
		auto f = clip_->frame();
		if (f) {
			source_.set_frame(f);
			frame_valid = clip_->timeline().at(f->pts_us, &frame_conv);
		}
		model_.set_playback(clip_->playing(), clip_->position());
	}
	if (!source_.prepare(cmd, slot, model_.show_2d(), pair)) {
		if (source_.take_hardware_failure() && clip_) {
			// The device cannot sample the decoder's buffers: this clip and
			// the next ones on the CPU path.
			hw_disabled_ = true;
			run(model_.reload("review: reloading the clip on the CPU path"), now);
		}
		return false;
	}
	if (!first_logged_) {
		first_logged_ = true;
		LOGW("review: first picture %.0f ms after the request (%s)", (now - load_requested_) * 1e3,
		     clip_ ? "clip" : "still");
	}
	if (clip_ && clip_->playing()) {
		float cc = 0;
		if (clip_->timeline().at((int64_t)(clip_->position() * 1e6), &cc)) {
			conv_lo_ = std::min(conv_lo_, cc);
			conv_hi_ = std::max(conv_hi_, cc);
		}
		if (now - clip_log_t_ >= 2.0) {
			if (clip_log_t_ > 0) {
				const ClipPlayer::Stats st = clip_->take_stats();
				LOGI("review: clip playback (%s): %.1f fps shown, %u decoded, %u dropped, sound %+.1f ms from the "
				     "clock, %+.1f ms from the picture, convergence %.4f..%.4f (track), position %.2f s",
				     clip_->hardware() ? "hardware" : "CPU", st.shown / (now - clip_log_t_), st.decoded, st.dropped,
				     st.av_ms, st.residual_ms, conv_lo_, conv_hi_, clip_->position());
			} else {
				clip_->take_stats();
			}
			clip_log_t_ = now;
			conv_lo_ = 1e9f;
			conv_hi_ = -1e9f;
		}
	} else {
		clip_log_t_ = 0;
	}
	vp->eye_w = pair->eye_w;
	vp->eye_h = pair->eye_h;
	vp->rotation_cw = 0;         // file pixels are upright
	vp->mirror = false;          // and never mirrored (FORMAT.md §0)
	vp->canvas_aspect = canvas_aspect;
	vp->fit = true;              // the whole capture, letterboxed
	vp->convergence = model_.display_convergence(frame_conv, frame_valid);
	// The common window: no strip seen by one eye at the picture's sides.
	vp->edge_crop = model_.display_edge_crop(vp->convergence, clip_ ? &clip_->timeline() : nullptr);
	return true;
}

void
ReviewHost::frame_begun()
{
	if (ready_) {
		source_.frame_begun();
	}
}

void
ReviewHost::external_failed(double now)
{
	if (hw_disabled_ || !clip_) {
		return;
	}
	hw_disabled_ = true;
	run(model_.reload("review: the imported frames cannot be drawn: reloading the clip on the CPU path"), now);
}

void
ReviewHost::pause_playback(const char *why)
{
	if (!clip_ || !clip_->playing()) {
		return;
	}
	clip_->pause();
	model_.set_playback(false, clip_->position());
	LOGW("review: playback paused (%s)", why);
}

camui::ReviewState
ReviewHost::ui_state(int64_t now_ms, int32_t utc_offset_min) const
{
	return model_.ui_state(captures_->newest_first(), now_ms, utc_offset_min);
}

void
ReviewHost::on_intents(const std::vector<camui::Intent> &intents, double now)
{
	if (intents.empty() || !model_.is_open()) {
		return;
	}
	run(model_.on_intents(intents, captures_->newest_first(), now), now);
}

void
ReviewHost::debug(const std::string &cmd, double now)
{
#ifdef DXRCAM_DEBUG_TRIGGERS
	LOGW("debug: review trigger \"%s\"", cmd.c_str());
	using K = camui::IntentKind;
	auto intent = [](K k, float v = 0, camui::Phase ph = camui::Phase::None) {
		camui::Intent i{};
		i.kind = k;
		i.value = v;
		i.phase = ph;
		return i;
	};
	const std::string arg = cmd.find(' ') != std::string::npos ? cmd.substr(cmd.find(' ') + 1) : std::string();
	const float v = arg.empty() ? 0.0f : (float)std::atof(arg.c_str());
	if (cmd == "open") {
		open(now);
	} else if (cmd == "back") {
		back();
	} else if (cmd == "next") {
		on_intents({intent(K::ReviewNext)}, now);
	} else if (cmd == "prev") {
		on_intents({intent(K::ReviewPrev)}, now);
	} else if (cmd == "play" || cmd == "pause") {
		if ((cmd == "play") != model_.ui_state(captures_->newest_first(), 0, 0).playing) {
			on_intents({intent(K::PlayPause)}, now);
		}
	} else if (cmd.compare(0, 5, "scrub") == 0) {
		on_intents({intent(K::Scrub, v, camui::Phase::Begin), intent(K::Scrub, v, camui::Phase::End)}, now);
	} else if (cmd.compare(0, 5, "plane") == 0) {
		on_intents({intent(K::SetReviewDepthPlane, v, camui::Phase::Begin),
		            intent(K::SetReviewDepthPlane, v, camui::Phase::End)},
		           now);
	} else if (cmd == "2d" || cmd == "3d") {
		on_intents({intent(K::Toggle2D, cmd == "2d" ? 1.0f : 0.0f)}, now);
	} else if (cmd == "delete") {
		on_intents({intent(K::Delete), intent(K::ConfirmDelete)}, now);
	} else if (cmd == "player") {
		on_intents({intent(K::OpenInPlayer)}, now);
	} else if (cmd == "post") {
		on_intents({intent(K::PostToGallery)}, now);
	} else {
		LOGW("debug: review trigger: unknown command");
	}
#else
	(void)cmd; // release build: compiled out
	(void)now;
#endif
	}

} // namespace dxrcam
