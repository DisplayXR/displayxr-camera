// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "clip_player.h"
#include "log.h"

#include "dxrmedia/video.h"

#include <aaudio/AAudio.h>
#include <android/hardware_buffer.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dxrcam {

namespace {

constexpr size_t kQueueFrames = 3;
// Hardware path: images the reader may hand out at once: the queue, the shown
// frame, the renderer's frames in flight (each keeps its frame), one arriving.
constexpr int32_t kReaderImages = 9;

//! The reader outlives every image taken from it (an image's last owner may be
//! the renderer, after the player closed).
struct Reader
{
	AImageReader *r = nullptr;
	~Reader()
	{
		if (r != nullptr) {
			AImageReader_delete(r);
		}
	}
};
constexpr int32_t kColorI420 = 19;      // COLOR_FormatYUV420Planar
// Everything else (21 NV12, 0x7F420888 flexible, vendor semi-planar layouts) is
// read as semi-planar NV12 with the format's stride and slice height.

bool
mime_of(AMediaExtractor *ex, size_t i, std::string *mime, AMediaFormat **fmt_out)
{
	AMediaFormat *fmt = AMediaExtractor_getTrackFormat(ex, i);
	if (fmt == nullptr) {
		return false;
	}
	const char *m = nullptr;
	const bool ok = AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &m) && m != nullptr;
	if (ok) {
		*mime = m;
	}
	if (fmt_out != nullptr && ok) {
		*fmt_out = fmt;
	} else {
		AMediaFormat_delete(fmt);
	}
	return ok;
}

//! A new extractor on its own duplicate of @p fd, with track @p prefix
//! ("video/", "audio/", or an exact MIME) selected. Returns its format.
AMediaExtractor *
open_track(int fd, int64_t length, const std::string &prefix, bool exact, AMediaFormat **fmt, int *track)
{
	AMediaExtractor *ex = AMediaExtractor_new();
	if (ex == nullptr) {
		return nullptr;
	}
	// Its OWN open file description: a dup() shares the file offset, and the
	// platform's file source seeks then reads, so the video and audio threads'
	// extractors raced on it (measured: a reopened clip read end-of-stream at
	// its first sample, intermittently). /proc/self/fd/N opens the file anew.
	char path[64];
	std::snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
	int d = ::open(path, O_RDONLY | O_CLOEXEC);
	if (d < 0) {
		d = dup(fd);
	}
	if (d < 0 || AMediaExtractor_setDataSourceFd(ex, d, 0, length) != AMEDIA_OK) {
		if (d >= 0) {
			close(d);
		}
		AMediaExtractor_delete(ex);
		return nullptr;
	}
	close(d); // the extractor keeps its own reference
	const size_t n = AMediaExtractor_getTrackCount(ex);
	for (size_t i = 0; i < n; i++) {
		std::string mime;
		AMediaFormat *f = nullptr;
		if (!mime_of(ex, i, &mime, &f)) {
			continue;
		}
		const bool hit = exact ? mime == prefix : mime.compare(0, prefix.size(), prefix) == 0;
		if (hit) {
			AMediaExtractor_selectTrack(ex, i);
			*fmt = f;
			if (track != nullptr) {
				*track = (int)i;
			}
			return ex;
		}
		AMediaFormat_delete(f);
	}
	AMediaExtractor_delete(ex);
	return nullptr;
}

struct OutLayout
{
	int32_t w = 0, h = 0, stride = 0, slice = 0, color = 21;
	int32_t crop_l = 0, crop_t = 0, crop_r = -1, crop_b = -1;
};

void
read_layout(AMediaFormat *f, OutLayout *o)
{
	AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &o->w);
	AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &o->h);
	if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_STRIDE, &o->stride) || o->stride <= 0) {
		o->stride = o->w;
	}
	if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &o->slice) || o->slice <= 0) {
		o->slice = o->h;
	}
	AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, &o->color);
	int32_t l, t, r, b;
	if (AMediaFormat_getRect(f, AMEDIAFORMAT_KEY_DISPLAY_CROP, &l, &t, &r, &b)) {
		o->crop_l = l;
		o->crop_t = t;
		o->crop_r = r;
		o->crop_b = b;
	}
}

//! The decoder's buffer -> a tight NV12 frame of the cropped picture.
bool
repack(const uint8_t *src, size_t size, const OutLayout &L, ClipFrame *out)
{
	const int32_t x0 = std::max(0, L.crop_l), y0 = std::max(0, L.crop_t);
	const int32_t x1 = L.crop_r >= 0 ? L.crop_r + 1 : L.w, y1 = L.crop_b >= 0 ? L.crop_b + 1 : L.h;
	const uint32_t w = (uint32_t)std::max(0, x1 - x0) & ~1u, h = (uint32_t)std::max(0, y1 - y0) & ~1u;
	if (w < 2 || h < 2 || L.stride < x1) {
		return false;
	}
	const size_t y_size = (size_t)L.stride * L.slice;
	const bool planar = L.color == kColorI420;
	const size_t need = planar ? y_size + 2 * ((size_t)(L.stride / 2) * (L.slice / 2)) : y_size + (size_t)L.stride * (L.slice / 2);
	if (size < need - (size_t)(L.stride - x1)) { // the last row may be short
		return false;
	}
	out->w = w;
	out->h = h;
	out->nv12.resize((size_t)w * h * 3 / 2);
	uint8_t *dy = out->nv12.data(), *duv = dy + (size_t)w * h;
	for (uint32_t r = 0; r < h; r++) {
		std::memcpy(dy + (size_t)r * w, src + (size_t)(y0 + r) * L.stride + x0, w);
	}
	if (!planar) {
		const uint8_t *uv = src + y_size;
		for (uint32_t r = 0; r < h / 2; r++) {
			std::memcpy(duv + (size_t)r * w, uv + (size_t)(y0 / 2 + r) * L.stride + (x0 & ~1), w);
		}
	} else {
		const size_t cs = (size_t)(L.stride / 2), cplane = cs * (L.slice / 2);
		const uint8_t *u = src + y_size, *v = u + cplane;
		for (uint32_t r = 0; r < h / 2; r++) {
			uint8_t *d = duv + (size_t)r * w;
			const uint8_t *ur = u + (size_t)(y0 / 2 + r) * cs + x0 / 2, *vr = v + (size_t)(y0 / 2 + r) * cs + x0 / 2;
			for (uint32_t c = 0; c < w / 2; c++) {
				d[2 * c] = ur[c];
				d[2 * c + 1] = vr[c];
			}
		}
	}
	return true;
}

// Closes in flight (ClipPlayer::close_async / wait_for_closes).
std::mutex g_close_mutex;
std::condition_variable g_close_cv;
int g_closing = 0;

} // namespace

void
ClipPlayer::close_async(std::unique_ptr<ClipPlayer> p)
{
	if (!p) {
		return;
	}
	{
		std::lock_guard<std::mutex> lk(g_close_mutex);
		g_closing++; // counted before the thread exists: a waiter cannot miss it
	}
	ClipPlayer *raw = p.release();
	std::thread([raw] {
		delete raw;
		std::lock_guard<std::mutex> lk(g_close_mutex);
		g_closing--;
		g_close_cv.notify_all();
	}).detach();
}

bool
ClipPlayer::wait_for_closes(int timeout_ms)
{
	std::unique_lock<std::mutex> lk(g_close_mutex);
	return g_close_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [] { return g_closing == 0; });
}

bool
ClipPlayer::failed(std::string *error) const
{
	if (codec_state_.load() >= 0) {
		return false;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	if (error != nullptr) {
		*error = codec_error_;
	}
	return true;
}

ClipPlayer::~ClipPlayer()
{
	close();
}

double
ClipPlayer::now_s() const
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

bool
ClipPlayer::open(int fd, bool has_static_conv, float static_conv, bool hardware, std::string *error)
{
	close();
	fd_ = fd;
	hardware_ = hardware;
	codec_state_ = 0;
	audio_active_ = false;
	struct stat st;
	if (fd_ < 0 || fstat(fd_, &st) != 0 || st.st_size <= 0) {
		if (error) {
			*error = "the clip cannot be read";
		}
		return false;
	}
	length_ = st.st_size;
	AMediaFormat *vf = nullptr;
	AMediaExtractor *probe = open_track(fd_, length_, "video/", false, &vf, nullptr);
	if (probe == nullptr) {
		if (error) {
			*error = "the clip has no video track";
		}
		return false;
	}
	int64_t dur_us = 0;
	int32_t w = 0, h = 0;
	AMediaFormat_getInt64(vf, AMEDIAFORMAT_KEY_DURATION, &dur_us);
	AMediaFormat_getInt32(vf, AMEDIAFORMAT_KEY_WIDTH, &w);
	AMediaFormat_getInt32(vf, AMEDIAFORMAT_KEY_HEIGHT, &h);
	AMediaFormat_delete(vf);
	// The last video sample's time: the container's duration is one frame past
	// it, so an exact seek to the very end would drop every frame (and leave
	// the key frame's preview on screen). The last GOP is enough to read.
	last_pts_us_ = -1;
	AMediaExtractor_seekTo(probe, std::max<int64_t>(0, dur_us), AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
	for (int guard = 0; guard < 100000; guard++) {
		const int64_t t = AMediaExtractor_getSampleTime(probe);
		if (t < 0) {
			break;
		}
		last_pts_us_ = std::max(last_pts_us_, t);
		if (!AMediaExtractor_advance(probe)) {
			break;
		}
	}
	// Sound?
	has_audio_ = false;
	const size_t n = AMediaExtractor_getTrackCount(probe);
	for (size_t i = 0; i < n; i++) {
		std::string mime;
		if (mime_of(probe, i, &mime, nullptr) && mime.compare(0, 6, "audio/") == 0) {
			has_audio_ = true;
		}
	}
	AMediaExtractor_delete(probe);
	duration_s_ = (double)dur_us / 1e6;
	frame_w_ = (uint32_t)std::max(0, w);
	frame_h_ = (uint32_t)std::max(0, h);
	timeline_ = ClipTimeline();
	if (has_static_conv) {
		timeline_.set_static(static_conv);
	}
	read_metadata(fd_);
	timeline_.finish();
	{
		std::lock_guard<std::mutex> lk(mutex_);
		clock_ = PlaybackClock();
		clock_.set_duration(duration_s_);
		queue_.clear();
		shown_.reset();
		seek_gen_++;
		seek_to_ = 0;
		seek_exact_ = true;
	}
	quit_ = false;
	video_thread_ = std::thread(&ClipPlayer::video_main, this);
	if (has_audio_) {
		audio_thread_ = std::thread(&ClipPlayer::audio_main, this);
	}
	LOGW("review: clip %ux%u, %.2f s, %s, %zu metadata samples, %s decode", frame_w_, frame_h_, duration_s_,
	     has_audio_ ? "with sound" : "silent", timeline_.samples(), hardware_ ? "hardware-buffer" : "CPU-frame");
	return true;
}

void
ClipPlayer::read_metadata(int fd)
{
	// The timed metadata track (FORMAT.md 3.1): one 32-byte sample per frame.
	AMediaFormat *mf = nullptr;
	AMediaExtractor *ex = open_track(fd, length_, dxrmedia::kMetadataMime, true, &mf, nullptr);
	if (ex != nullptr) {
		AMediaFormat_delete(mf);
		std::vector<uint8_t> buf(256);
		for (int guard = 0; guard < 1000000; guard++) {
			const ssize_t sz = AMediaExtractor_getSampleSize(ex);
			if (sz < 0) {
				break;
			}
			if ((size_t)sz > buf.size()) {
				buf.resize((size_t)sz);
			}
			const ssize_t got = AMediaExtractor_readSampleData(ex, buf.data(), buf.size());
			dxrmedia::FrameMeta m;
			if (got > 0 && dxrmedia::decode_frame_meta(buf.data(), (size_t)got, m)) {
				timeline_.add(AMediaExtractor_getSampleTime(ex), m);
			}
			if (!AMediaExtractor_advance(ex)) {
				break;
			}
		}
		AMediaExtractor_delete(ex);
		if (timeline_.samples() > 0) {
			return;
		}
	}
	// The platform's extractor did not expose the track: read its samples with
	// dxrmedia and pair them with the video frames' times (same timestamps, one
	// sample per frame, FORMAT.md 3.1).
	dxrmedia::Mp4Info info;
	if (!dxrmedia::mp4_probe_fd(fd, info) || info.metadataTrack < 0) {
		LOGW("review: the clip has no per-frame metadata: its static convergence is used");
		return;
	}
	std::vector<std::vector<uint8_t>> samples;
	if (!dxrmedia::mp4_read_samples_fd(fd, info.tracks[(size_t)info.metadataTrack].trackId, 1000000, samples)) {
		return;
	}
	AMediaFormat *vf = nullptr;
	AMediaExtractor *vx = open_track(fd, length_, "video/", false, &vf, nullptr);
	if (vx == nullptr) {
		return;
	}
	AMediaFormat_delete(vf);
	std::vector<int64_t> times;
	for (int guard = 0; guard < 1000000; guard++) {
		const int64_t t = AMediaExtractor_getSampleTime(vx);
		if (t < 0) {
			break;
		}
		times.push_back(t);
		if (!AMediaExtractor_advance(vx)) {
			break;
		}
	}
	AMediaExtractor_delete(vx);
	std::sort(times.begin(), times.end()); // decode order -> presentation order
	for (size_t i = 0; i < samples.size() && i < times.size(); i++) {
		dxrmedia::FrameMeta m;
		if (dxrmedia::decode_frame_meta(samples[i].data(), samples[i].size(), m)) {
			timeline_.add(times[i], m);
		}
	}
}

void
ClipPlayer::close()
{
	quit_ = true;
	cv_.notify_all();
	if (video_thread_.joinable()) {
		video_thread_.join();
	}
	if (audio_thread_.joinable()) {
		audio_thread_.join();
	}
	if (fd_ >= 0) {
		::close(fd_);
		fd_ = -1;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	queue_.clear();
	shown_.reset();
}

void
ClipPlayer::play()
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (clock_.playing()) {
		return;
	}
	const double now = now_s();
	const bool at_end = clock_.duration() > 0 && clock_.position(now) >= clock_.duration() - 1e-3;
	clock_.play(now);
	if (at_end) {
		// From the start again: the decoder seeks too.
		seek_to_ = 0;
		seek_exact_ = true;
		seek_gen_++;
	}
	audio_gen_++; // the sound starts from the clock's position
	cv_.notify_all();
}

void
ClipPlayer::pause()
{
	std::lock_guard<std::mutex> lk(mutex_);
	clock_.pause(now_s());
	cv_.notify_all();
}

void
ClipPlayer::seek(double s, bool exact)
{
	std::lock_guard<std::mutex> lk(mutex_);
	clock_.seek(s, now_s());
	seek_to_ = clock_.position(now_s());
	seek_exact_ = exact;
	seek_gen_++;
	audio_gen_++;
	seek_t_ = now_s();
	seek_logged_ = !exact; // the latency of the scrub's final (exact) frame
	cv_.notify_all();
}

double
ClipPlayer::position() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return clock_.position(now_s());
}

bool
ClipPlayer::playing() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return clock_.playing();
}

ClipPlayer::Stats
ClipPlayer::take_stats()
{
	std::lock_guard<std::mutex> lk(mutex_);
	Stats s = stats_;
	const float av = stats_.av_ms, res = stats_.residual_ms;
	stats_ = Stats();
	stats_.av_ms = av;
	stats_.residual_ms = res;
	return s;
}

std::shared_ptr<const ClipFrame>
ClipPlayer::frame()
{
	std::lock_guard<std::mutex> lk(mutex_);
	const double now = now_s();
	clock_.tick(now);
	// The picture follows the presented sound; without sound (no output, a
	// disconnect being handled, the start of playback) it runs on the wall clock.
	const int64_t pos_us = clip_picture_time_us(clock_.position(now), clock_.playing(), audio_active_, av_follow_us_);
	bool popped = false;
	// The first frame after a seek shows at once (the key frame while scrubbing,
	// the target frame after it); after that, every frame when it is due.
	if (!queue_.empty() && (!shown_ || queue_.front()->show_now)) {
		shown_ = queue_.front();
		queue_.pop_front();
		popped = true;
		if (!seek_logged_) {
			seek_logged_ = true;
			LOGW("review: seek -> first frame shown in %.0f ms (frame at %.3f s)", (now - seek_t_) * 1e3,
			     shown_->pts_us / 1e6);
		}
	}
	uint32_t taken = 0;
	while (!queue_.empty() && queue_.front()->pts_us <= pos_us) {
		shown_ = queue_.front();
		queue_.pop_front();
		popped = true;
		taken++;
	}
	if (taken > 0) {
		stats_.shown++;
		stats_.dropped += taken - 1; // due together: only the last is drawn
	}
	if (popped) {
		cv_.notify_all();
	}
	return shown_;
}

void
ClipPlayer::video_main()
{
	auto fail = [this](const char *why) {
		LOGW("review: %s", why);
		std::lock_guard<std::mutex> lk(mutex_);
		codec_error_ = why;
		codec_state_ = -1;
	};
	AMediaFormat *fmt = nullptr;
	AMediaExtractor *ex = open_track(fd_, length_, "video/", false, &fmt, nullptr);
	if (ex == nullptr) {
		fail("the clip's video track does not open");
		return;
	}
	const char *mime = nullptr;
	AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime);
	// Hardware path: the decoder renders into an image reader the GPU samples.
	std::shared_ptr<Reader> reader;
	ANativeWindow *window = nullptr;
	if (hardware_) {
		reader = std::make_shared<Reader>();
		if (AImageReader_newWithUsage((int32_t)frame_w_, (int32_t)frame_h_, AIMAGE_FORMAT_PRIVATE,
		                              AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, kReaderImages,
		                              &reader->r) != AMEDIA_OK ||
		    AImageReader_getWindow(reader->r, &window) != AMEDIA_OK) {
			LOGW("review: no image reader for the decoder: CPU frames");
			reader.reset();
			window = nullptr;
			hardware_ = false;
		}
	}
	// The decoder; a codec that will not render into the reader decodes to CPU
	// frames instead (the same codec, ByteBuffer output).
	AMediaCodec *codec = nullptr;
	for (int attempt = 0; attempt < 2 && codec == nullptr; attempt++) {
		codec = mime ? AMediaCodec_createDecoderByType(mime) : nullptr;
		if (codec == nullptr) {
			break;
		}
		if (AMediaCodec_configure(codec, fmt, window, nullptr, 0) == AMEDIA_OK && AMediaCodec_start(codec) == AMEDIA_OK) {
			break;
		}
		AMediaCodec_delete(codec);
		codec = nullptr;
		if (window == nullptr) {
			break;
		}
		LOGW("review: the decoder does not render into the image reader: CPU frames");
		reader.reset();
		window = nullptr;
		hardware_ = false;
	}
	if (codec == nullptr) {
		AMediaFormat_delete(fmt);
		AMediaExtractor_delete(ex);
		fail(mime ? "no decoder for this clip" : "the clip's video has no type");
		return;
	}
	codec_state_ = 1;
	OutLayout layout;
	read_layout(fmt, &layout);
	// The codec-specific data (HEVC VPS/SPS/PPS): a flush before the decoder's
	// first output format drops what configure() gave it, and it must be sent
	// again (MediaCodec's contract). Measured: flushing right after start made
	// the tablet's decoder reject every sample ("Unsupported input buffer")
	// and end the stream without a frame, intermittently.
	std::vector<std::vector<uint8_t>> csd;
	for (const char *key : {"csd-0", "csd-1", "csd-2"}) {
		void *data = nullptr;
		size_t size = 0;
		if (AMediaFormat_getBuffer(fmt, key, &data, &size) && data != nullptr && size > 0) {
			csd.emplace_back((const uint8_t *)data, (const uint8_t *)data + size);
		}
	}
	AMediaFormat_delete(fmt);
	bool queued_any = false, got_format = false;

	int dbg_warned = 0;
	uint64_t pictures = 0; //!< ever queued: none by the end of the stream = a decoder failure
	uint64_t gen = 0;
	int64_t drop_before = -1;
	bool in_eos = false, out_eos = false, first_after_seek = true;
	while (!quit_) {
		bool reseek = false;
		double to = 0;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			if (seek_gen_ != gen) {
				gen = seek_gen_;
				to = seek_to_;
				// An exact seek past the last frame's time lands ON the last frame.
				drop_before = seek_exact_ ? clip_seek_keep_from_us(to, last_pts_us_) : -1;
				reseek = true;
				queue_.clear();
			} else if (queue_.size() >= kQueueFrames || out_eos) {
				cv_.wait_for(lk, std::chrono::milliseconds(out_eos ? 50 : 10));
				continue;
			}
		}
		if (reseek) {
			if (queued_any) {
				AMediaCodec_flush(codec);
				if (!got_format) {
					// Before the first output format: the codec-specific data again.
					for (const auto &c : csd) {
						const ssize_t ib = AMediaCodec_dequeueInputBuffer(codec, 100000);
						size_t cap = 0;
						uint8_t *buf = ib >= 0 ? AMediaCodec_getInputBuffer(codec, (size_t)ib, &cap) : nullptr;
						if (buf != nullptr && cap >= c.size()) {
							std::memcpy(buf, c.data(), c.size());
							AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, c.size(), 0,
							                             AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
						}
					}
				}
			}
			AMediaExtractor_seekTo(ex, (int64_t)(to * 1e6), AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
			in_eos = out_eos = false;
			first_after_seek = true;
		}
		if (!in_eos) {
			const ssize_t ib = AMediaCodec_dequeueInputBuffer(codec, 2000);
			if (ib >= 0) {
				size_t cap = 0;
				uint8_t *buf = AMediaCodec_getInputBuffer(codec, (size_t)ib, &cap);
				const ssize_t sz = buf ? AMediaExtractor_readSampleData(ex, buf, cap) : -1;
				if (sz < 0) {
					AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
					in_eos = true;
				} else {
					AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, (size_t)sz,
					                             (uint64_t)std::max<int64_t>(0, AMediaExtractor_getSampleTime(ex)), 0);
					AMediaExtractor_advance(ex);
					queued_any = true;
				}
			}
		}
		AMediaCodecBufferInfo info;
		const ssize_t ob = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
		if (ob == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
			got_format = true;
			AMediaFormat *of = AMediaCodec_getOutputFormat(codec);
			if (of != nullptr) {
				read_layout(of, &layout);
				AMediaFormat_delete(of);
				LOGW("review: decoder output %dx%d stride %d slice %d colour format 0x%x", layout.w, layout.h,
				     layout.stride, layout.slice, (unsigned)layout.color);
			}
			continue;
		}
		if (ob < 0) {
			continue;
		}
		if (reader) {
			const bool keep = info.size > 0 && info.presentationTimeUs >= drop_before;
			bool stale;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				stale = seek_gen_ != gen;
			}
			AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, keep && !stale); // render = into the reader
			if (keep && !stale) {
				// The frame arrives in the reader shortly after the release.
				AImage *img = nullptr;
				media_status_t last = AMEDIA_OK;
				for (int k = 0; k < 200 && !quit_; k++) {
					const media_status_t s = AImageReader_acquireNextImage(reader->r, &img);
					last = s;
					if (s == AMEDIA_OK) {
						break;
					}
					img = nullptr;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				if (img == nullptr && dbg_warned++ < 3) {
					LOGW("review: the decoder's frame (%.3f s) did not reach the image reader (%d)", info.presentationTimeUs / 1e6, (int)last);
				}
				AHardwareBuffer *hb = nullptr;
				AImageCropRect crop = {0, 0, (int32_t)frame_w_, (int32_t)frame_h_};
				if (img != nullptr && AImage_getHardwareBuffer(img, &hb) == AMEDIA_OK && hb != nullptr) {
					AImage_getCropRect(img, &crop);
					auto f = std::make_shared<ClipFrame>();
					f->buffer = hb;
					// The image goes back to the decoder when its last user lets go;
					// the reader stays until then.
					f->hold = std::shared_ptr<void>(img, [reader](void *p) { AImage_delete((AImage *)p); });
					f->w = (uint32_t)std::max(0, crop.right - crop.left) & ~1u;
					f->h = (uint32_t)std::max(0, crop.bottom - crop.top) & ~1u;
					// The image's own time (the decoder stamps it with the frame's): a
					// frame the reader handed out late cannot take another's time.
					int64_t ts_ns = 0;
					f->pts_us = AImage_getTimestamp(img, &ts_ns) == AMEDIA_OK && ts_ns > 0 ? ts_ns / 1000
					                                                                       : info.presentationTimeUs;
					std::lock_guard<std::mutex> lk(mutex_);
					if (seek_gen_ == gen) {
						f->serial = ++serial_;
						f->show_now = first_after_seek;
						first_after_seek = false;
						queue_.push_back(std::move(f));
						stats_.decoded++;
						pictures++;
					}
				} else if (img != nullptr) {
					AImage_delete(img);
				}
			}
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
				out_eos = true;
				if (pictures == 0) {
					fail("the decoder ended the clip without a picture");
				}
			}
			continue;
		}
		if (info.size > 0 && info.presentationTimeUs >= drop_before) {
			size_t sz = 0;
			const uint8_t *data = AMediaCodec_getOutputBuffer(codec, (size_t)ob, &sz);
			auto f = std::make_shared<ClipFrame>();
			if (data != nullptr && repack(data + info.offset, (size_t)info.size, layout, f.get())) {
				f->pts_us = info.presentationTimeUs;
				std::lock_guard<std::mutex> lk(mutex_);
				if (seek_gen_ == gen) {
					f->serial = ++serial_;
					f->show_now = first_after_seek;
					first_after_seek = false;
					queue_.push_back(std::move(f));
					stats_.decoded++;
					pictures++;
				}
			}
		}
		if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
			out_eos = true;
			if (pictures == 0) {
				fail("the decoder ended the clip without a picture");
			}
		}
		AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, false);
	}
	AMediaCodec_stop(codec);
	AMediaCodec_delete(codec);
	AMediaExtractor_delete(ex);
}

void
ClipPlayer::audio_main()
{
	AMediaFormat *fmt = nullptr;
	AMediaExtractor *ex = open_track(fd_, length_, "audio/", false, &fmt, nullptr);
	if (ex == nullptr) {
		return;
	}
	const char *mime = nullptr;
	int32_t rate = 48000, channels = 2;
	AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime);
	AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
	AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &channels);
	AMediaCodec *codec = mime ? AMediaCodec_createDecoderByType(mime) : nullptr;
	if (codec == nullptr || AMediaCodec_configure(codec, fmt, nullptr, nullptr, 0) != AMEDIA_OK ||
	    AMediaCodec_start(codec) != AMEDIA_OK) {
		LOGW("review: no audio decoder for %s: the clip plays silent", mime ? mime : "?");
		if (codec != nullptr) {
			AMediaCodec_delete(codec);
		}
		AMediaFormat_delete(fmt);
		AMediaExtractor_delete(ex);
		return;
	}
	// As the video thread: a flush before the first output format needs the
	// codec-specific data (AudioSpecificConfig) again.
	std::vector<std::vector<uint8_t>> csd;
	{
		void *data = nullptr;
		size_t size = 0;
		if (AMediaFormat_getBuffer(fmt, "csd-0", &data, &size) && data != nullptr && size > 0) {
			csd.emplace_back((const uint8_t *)data, (const uint8_t *)data + size);
		}
	}
	AMediaFormat_delete(fmt);
	bool queued_any = false, got_format = false;
	auto open_stream = [&]() -> AAudioStream * {
		AAudioStreamBuilder *b = nullptr;
		AAudioStream *st = nullptr;
		if (AAudio_createStreamBuilder(&b) == AAUDIO_OK) {
			AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
			AAudioStreamBuilder_setChannelCount(b, channels);
			AAudioStreamBuilder_setSampleRate(b, rate);
			AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
			AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MOVIE);
			if (AAudioStreamBuilder_openStream(b, &st) != AAUDIO_OK) {
				st = nullptr;
			}
			AAudioStreamBuilder_delete(b);
		}
		return st;
	};
	// Stop the sound: a stopped stream is closed, and every play / seek opens a
	// fresh one. Measured on the tablet: a pause + flush leaves the stream's
	// counters disagreeing about the discarded frames, and the lip-sync
	// measure drifted by the flushed amount at every replay (-0.1 s, -0.6 s,
	// -1.4 s...); a stream that is only paused would replay stale sound.
	auto stop_sound = [&](AAudioStream *&st) {
		audio_active_ = false;
		if (st == nullptr) {
			return;
		}
		AAudioStream_requestStop(st);
		aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
		for (aaudio_stream_state_t cur = AAudioStream_getState(st);
		     cur == AAUDIO_STREAM_STATE_STOPPING || cur == AAUDIO_STREAM_STATE_STARTED || cur == AAUDIO_STREAM_STATE_STARTING;
		     cur = next) {
			if (AAudioStream_waitForStateChange(st, cur, &next, 200000000LL) != AAUDIO_OK) {
				break;
			}
		}
		AAudioStream_close(st);
		st = nullptr;
	};
	AAudioStream *stream = nullptr;
	bool warned_silent = false;

	uint64_t gen = 0;
	while (!quit_) {
		double start = 0;
		{
			std::unique_lock<std::mutex> lk(mutex_);
			// Wait for play (or a seek while playing).
			cv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return quit_ || (clock_.playing() && audio_gen_ != gen); });
			if (quit_ || !clock_.playing() || audio_gen_ == gen) {
				continue;
			}
			gen = audio_gen_;
			start = clock_.position(now_s());
		}
		if (queued_any) {
			AMediaCodec_flush(codec);
			if (!got_format) {
				for (const auto &c : csd) {
					const ssize_t ib = AMediaCodec_dequeueInputBuffer(codec, 100000);
					size_t cap = 0;
					uint8_t *buf = ib >= 0 ? AMediaCodec_getInputBuffer(codec, (size_t)ib, &cap) : nullptr;
					if (buf != nullptr && cap >= c.size()) {
						std::memcpy(buf, c.data(), c.size());
						AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, c.size(), 0, AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
					}
				}
			}
		}
		AMediaExtractor_seekTo(ex, (int64_t)(start * 1e6), AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
		stream = open_stream();
		if (stream == nullptr) {
			if (!warned_silent) {
				LOGW("review: no audio output: the clip plays silent (the picture runs on the wall clock)");
				warned_silent = true;
			}
			continue; // the next play tries again
		}
		AAudioStream_requestStart(stream);
		bool disconnected = false;
		const int64_t start_us = (int64_t)(start * 1e6);
		double written_end_media = -1; // media time just past the last PCM frame written
		bool in_eos = false;
		double av_t = 0;
		for (;;) {
			{
				std::lock_guard<std::mutex> lk(mutex_);
				if (quit_ || !clock_.playing() || audio_gen_ != gen) {
					break;
				}
			}
			if (!in_eos) {
				const ssize_t ib = AMediaCodec_dequeueInputBuffer(codec, 2000);
				if (ib >= 0) {
					size_t cap = 0;
					uint8_t *buf = AMediaCodec_getInputBuffer(codec, (size_t)ib, &cap);
					const ssize_t sz = buf ? AMediaExtractor_readSampleData(ex, buf, cap) : -1;
					if (sz < 0) {
						AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
						in_eos = true;
					} else {
						AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, (size_t)sz,
						                             (uint64_t)std::max<int64_t>(0, AMediaExtractor_getSampleTime(ex)), 0);
						AMediaExtractor_advance(ex);
						queued_any = true;
					}
				}
			}
			AMediaCodecBufferInfo info;
			const ssize_t ob = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
			if (ob == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
				got_format = true;
				continue;
			}
			if (ob < 0) {
				if (in_eos && ob == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				}
				continue;
			}
			size_t sz = 0;
			const uint8_t *data = AMediaCodec_getOutputBuffer(codec, (size_t)ob, &sz);
			if (data != nullptr && info.size > 0 && channels > 0) {
				const int16_t *pcm = (const int16_t *)(data + info.offset);
				int64_t frames = info.size / (2 * channels);
				// Drop what lies before the start (the sync sample came earlier).
				int64_t skip = 0;
				if (info.presentationTimeUs < start_us) {
					skip = std::min(frames, (start_us - info.presentationTimeUs) * rate / 1000000);
				}
				if (frames > skip) {
					const aaudio_result_t w =
					    AAudioStream_write(stream, pcm + skip * channels, (int32_t)(frames - skip), 200000000LL);
					if (w == AAUDIO_ERROR_DISCONNECTED) {
						disconnected = true; // a route change (headphones, BT): reopen below
					} else if (w > 0) {
						audio_active_ = true;
						written_end_media = (double)info.presentationTimeUs / 1e6 + (double)skip / rate + (double)w / rate;
					}
				}
			}
			// A/V: where the sound is (the device's presented frame) against the clock.
			if (now_s() - av_t > 1.0) {
				av_t = now_s();
				int64_t fpos = 0, tns = 0;
				// The frame written next (= just past written_end_media) is heard
				// at the device's timestamp plus what is queued before it. No
				// stream counter is anchored at the start: a flush (pause, seek)
				// discards frames the counters then disagree about.
				if (written_end_media >= 0 &&
				    AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &fpos, &tns) == AAUDIO_OK && fpos > 0) {
					const double heard_at = clip_present_time_s(AAudioStream_getFramesWritten(stream), fpos, tns, rate);
					std::lock_guard<std::mutex> lk(mutex_);
					const double av = written_end_media - clock_.position(heard_at);
					stats_.av_ms = (float)(av * 1e3);
					stats_.residual_ms = (float)((av - av_follow_us_ / 1e6) * 1e3);
					// The picture follows the presented sound (a lip-sync offset is
					// the output latency: constant; smoothed against timestamp jitter).
					av_follow_us_ = clip_follow_update(av_follow_us_, av);
				}
			}
			const bool eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
			AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, false);
			if (eos || disconnected) {
				break;
			}
		}
		if (disconnected) {
			// The output went away: a new stream on the new route, the sound
			// resumes where the (continuous) clock is now; until then the
			// picture runs on the wall clock.
			stop_sound(stream);
			LOGW("review: the audio output was disconnected: the sound resumes on the new route");
			{
				std::lock_guard<std::mutex> lk(mutex_);
				av_follow_us_ = 0; // the new route's latency is measured again
			}
			gen = 0; // restart from the clock's position while playing
			continue;
		}
		stop_sound(stream);
	}
	if (stream != nullptr) {
		AAudioStream_requestStop(stream);
		AAudioStream_close(stream);
	}
	AMediaCodec_stop(codec);
	AMediaCodec_delete(codec);
	AMediaExtractor_delete(ex);
}

} // namespace dxrcam
