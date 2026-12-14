// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The recorder, see recorder.h. push_video() makes the encoder's picture
 *         (prepare.h) on the caller's thread and a few more. Two threads a clip: the
 *         worker (encoders, sound, fragments) and the disk (writes and flushes one
 *         fragment a second), so that a slow disk holds up neither the caller
 *         nor, for some seconds, the encoder.
 */

#include "recorder.h"

#include "audio_align.h"
#include "clip_cadence.h"
#include "complete.h"
#include "encoder.h"
#include "mp4_file.h"
#include "prepare.h"
#include "recorder_test_hooks.h"
#include "recording.h"

#include "dxrmedia/xmp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <tuple>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#endif

namespace dxrcam {
namespace desktop {

namespace {

constexpr size_t kAudioWaiting = 48000 * 30; // samples push_audio() may be ahead of the worker
constexpr double kQueueSeconds = 0.75;        // a busy GPU can hold up the encoder this long
constexpr size_t kQueueBytes = 320u << 20;
constexpr size_t kSpare = 4;                 // pictures kept for the next frames, not given back
constexpr size_t kDiskWaiting = 128u << 20;  // bytes the disk may be behind

//! Sums up one step.
struct Step
{
	int64_t sum = 0, max = 0, n = 0;
	void
	add(int64_t ns)
	{
		sum += ns;
		max = std::max(max, ns);
		n++;
	}
	StepTime
	time() const
	{
		return {n > 0 ? (double)sum / 1e6 / (double)n : 0.0, (double)max / 1e6};
	}
};

int64_t
now_ns()
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
	    .count();
}

//! A little before the threads that draw, for the encoding thread: it mostly waits,
//! and late it loses pictures. Back to normal for completing the file.
void
set_urgent(bool on)
{
#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), on ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL);
#else
	(void)on; // macOS: the GPU's frameworks set it
#endif
}

//! The caller's thread while it prepares a frame: as urgent as those that help it.
struct UrgentScope
{
#ifdef _WIN32
	const int before = GetThreadPriority(GetCurrentThread());
	const bool raise = before == THREAD_PRIORITY_NORMAL || before == THREAD_PRIORITY_BELOW_NORMAL;
	UrgentScope()
	{
		if (raise) {
			set_urgent(true);
		}
	}
	~UrgentScope()
	{
		if (raise) {
			SetThreadPriority(GetCurrentThread(), before);
		}
	}
#else
	~UrgentScope() {}
#endif
};

//! Media Foundation wants COM on the threads that use it.
struct ComScope
{
#ifdef _WIN32
	const bool ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
	~ComScope()
	{
		if (ok) {
			CoUninitialize();
		}
	}
#else
	~ComScope() {}
#endif
};

// The encoder that worked last for a size and rate.
std::mutex g_known_mutex;
std::vector<std::pair<std::tuple<uint32_t, uint32_t, int>, size_t>> g_known;

std::tuple<uint32_t, uint32_t, int>
key_of(const VideoParams &v)
{
	return std::make_tuple(v.width, v.height, (int)std::lround(v.fps));
}

int
known(const VideoParams &v)
{
	std::lock_guard<std::mutex> lk(g_known_mutex);
	for (const auto &k : g_known) {
		if (k.first == key_of(v)) {
			return (int)k.second;
		}
	}
	return -1;
}

void
remember(const VideoParams &v, int index) //!< -1: forget
{
	std::lock_guard<std::mutex> lk(g_known_mutex);
	g_known.erase(std::remove_if(g_known.begin(), g_known.end(), [&](const auto &k) { return k.first == key_of(v); }),
	              g_known.end());
	if (index >= 0) {
		g_known.push_back({key_of(v), (size_t)index});
	}
}

bool
refused(size_t index, std::string *why)
{
	if (index < test_hooks().refuse_encoders) {
		*why = "refused by the test";
		return true;
	}
	return false;
}

class Disk
{
public:
	void
	start(RecFile *f, const std::string &path, uint64_t min_free)
	{
		f_ = f;
		path_ = path;
		min_free_ = min_free;
		thread_ = std::thread(&Disk::run, this);
	}
	//! Waits while the disk is far behind. false: it has failed.
	bool
	write(std::vector<uint8_t> data)
	{
		std::unique_lock<std::mutex> lk(m_);
		cv_.wait(lk, [&] { return waiting_ < kDiskWaiting || failed_; });
		if (failed_) {
			return false;
		}
		waiting_ += data.size();
		q_.push_back(std::move(data));
		cv_.notify_all();
		return true;
	}
	void
	finish()
	{
		{
			std::lock_guard<std::mutex> lk(m_);
			end_ = true;
		}
		cv_.notify_all();
		if (thread_.joinable()) {
			thread_.join();
		}
	}
	//! Not empty: the clip has to end, and why.
	std::string
	trouble() const
	{
		std::lock_guard<std::mutex> lk(m_);
		return trouble_;
	}
	//! After finish().
	StepTime
	time() const
	{
		return step_.time();
	}
	uint64_t
	written() const
	{
		return at_;
	}

private:
	void
	run()
	{
		for (;;) {
			std::vector<uint8_t> d;
			{
				std::unique_lock<std::mutex> lk(m_);
				cv_.wait(lk, [&] { return !q_.empty() || end_; });
				if (q_.empty()) {
					return;
				}
				d = std::move(q_.front());
				q_.pop_front();
			}
			std::string why;
			const int64_t t0 = now_ns();
			std::this_thread::sleep_for(std::chrono::milliseconds(test_hooks().disk_delay_ms.load()));
			const bool ok = f_->write_at(at_, d.data(), d.size(), &why) && (f_->sync(), true);
			step_.add(now_ns() - t0);
			const bool low = ok && rec_free_space(path_) < min_free_;
			std::lock_guard<std::mutex> lk(m_);
			waiting_ -= d.size();
			if (ok) {
				at_ += d.size();
			}
			if (!ok || low) {
				trouble_ = low ? "the disk is almost full" : why;
			}
			if (!ok) {
				failed_ = true;
				q_.clear();
				cv_.notify_all();
				return;
			}
			cv_.notify_all();
		}
	}

	RecFile *f_ = nullptr;
	std::string path_;
	uint64_t min_free_ = 0;
	Step step_;
	std::thread thread_;
	mutable std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::vector<uint8_t>> q_;
	size_t waiting_ = 0;
	bool end_ = false, failed_ = false;
	std::string trouble_;
	std::atomic<uint64_t> at_{0};
};

struct Picture
{
	std::shared_ptr<ReadyPicture> picture;
	int64_t t = 0;
	dxrmedia::FrameMeta meta;
};

struct Sound
{
	std::vector<float> pcm; //!< interleaved stereo
	uint32_t rate = 0;
	int64_t t = 0;
};

float
sample_at(const AudioChunk &c, size_t i)
{
	return c.format == SampleFormat::S16 ? (float)((const int16_t *)c.data)[i] / 32768.0f : ((const float *)c.data)[i];
}

int64_t
ticks(int64_t ns) //!< 1/90000 s
{
	return (ns * 9 + 50000) / 100000;
}

} // namespace

// ---------------------------------------------------------------------------

struct Recorder::Impl
{
	std::mutex control; //!< start() and stop(), one at a time

	mutable std::mutex m; //!< everything below, up to the worker's own
	std::condition_variable cv;
	RecorderConfig cfg;
	RecorderState state = RecorderState::Idle;
	RecorderStats st;
	bool stopping = false, taking_sound = false;
	std::deque<Picture> pictures;
	std::vector<std::shared_ptr<ReadyPicture>> pool; //!< those in use too: here, in the queue, in the encoder
	Step prepare;
	int64_t prepare_cpu = 0;
	std::deque<Sound> sounds;
	size_t sound_waiting = 0;
	RecorderTimings timings;
	int64_t first_t = 0, last_t = 0;
	ClipCadence cadence;
	RecorderResult result;
	std::thread thread;

	std::mutex pushing; //!< push_video(), one at a time: what prepares the frames
	std::unique_ptr<Bands> bands;

	// The worker's.
	std::string recording;
	RecFile file;
	VideoEncoder video;
	AudioEncoder audio;
	EncoderChoice choice{};

	std::shared_ptr<ReadyPicture>
	take_picture(); //!< under m; null: none is free
	void
	trim_pool(); //!< under m
	void
	run();
	void
	work(std::string *problem, AudioAlign *align);
	bool
	open_encoder(std::string *problem);
	void
	set_state(RecorderState s)
	{
		std::lock_guard<std::mutex> lk(m);
		state = s;
	}
	bool
	asked_to_stop()
	{
		std::lock_guard<std::mutex> lk(m);
		return stopping;
	}
};

std::shared_ptr<ReadyPicture>
Recorder::Impl::take_picture()
{
	for (const std::shared_ptr<ReadyPicture> &p : pool) {
		if (p.use_count() == 1) {
			std::atomic_thread_fence(std::memory_order_acquire); // the encoder's last look came before
			return p;
		}
	}
	return nullptr;
}

void
Recorder::Impl::trim_pool()
{
	size_t free = 0;
	pool.erase(std::remove_if(pool.begin(), pool.end(),
	                          [&](const std::shared_ptr<ReadyPicture> &p) { return p.use_count() == 1 && ++free > kSpare; }),
	           pool.end());
}

bool
Recorder::Impl::open_encoder(std::string *problem)
{
	const std::vector<EncoderChoice> &all = encoder_choices();
	VideoParams v;
	v.width = cfg.eye_width * 2;
	v.height = cfg.eye_height;
	v.fps = cfg.fps;
	v.bitrate = cfg.video_bitrate;
	v.options = cfg.encoder_options;
	std::this_thread::sleep_for(std::chrono::milliseconds(test_hooks().open_delay_ms.load()));
	std::string why;
	const auto use = [&](size_t i) {
		if (refused(i, &why) || !video.open(all[i], v, &why)) {
			return false;
		}
		choice = all[i];
		std::lock_guard<std::mutex> lk(m);
		st.encoder = encoder_label(choice);
		return true;
	};
	const bool usual = cfg.encoder.empty() && cfg.encoder_options.empty();
	if (usual) {
		const int i = known(v);
		if (i >= 0 && use((size_t)i)) {
			return true;
		}
		remember(v, -1);
	}
	std::string last = "this system has none";
	for (size_t i = 0; i < all.size() && !asked_to_stop(); i++) {
		if (!cfg.encoder.empty() && cfg.encoder != all[i].name && cfg.encoder != encoder_label(all[i])) {
			continue;
		}
		if (!refused(i, &why) && try_encoder(all[i], v, &why) && use(i)) {
			if (usual) {
				remember(v, (int)i);
			}
			return true;
		}
		last = encoder_label(all[i]) + ": " + why;
	}
	if (!asked_to_stop()) {
		*problem = "no video encoder works here (" + last + ")";
	}
	return false;
}

void
Recorder::Impl::work(std::string *problem, AudioAlign *align)
{
	std::string why;
	if (cfg.audio && !audio.open(cfg.audio_bitrate, &why)) {
		*problem = "the sound cannot be encoded: " + why;
		return;
	}
	if (!open_encoder(problem)) {
		return;
	}
	Disk disk;
	disk.start(&file, recording, cfg.min_free_bytes);
	set_state(RecorderState::Recording);

	Mp4Setup setup;
	Mp4Fragmenter fragmenter;
	Mp4Fragment part;
	std::vector<uint8_t> head; // written together with the first fragment
	bool have_setup = false, broken = false;
	std::vector<std::vector<uint8_t>> sets;
	const std::vector<uint8_t> h = video.header();
	collect_parameter_sets(choice.codec, h.data(), h.size(), &sets);
	const uint32_t nominal = (uint32_t)std::lround(90000 / cfg.fps);

	FrameMetaQueue metas(0);
	Mp4Sample held, held_meta; // the newest picture: its length is known with the next one
	bool have_held = false;
	int64_t held_pts = 0, part_pts = 0, fed_pts = 0;
	uint64_t sound_fed = 0;
	std::vector<std::vector<uint8_t>> blocks;
	std::vector<float> pcm;
	Step encode, hand;
	int64_t encode_cpu = 0;

	const auto take_blocks = [&] {
		for (std::vector<uint8_t> &b : blocks) {
			Mp4Sample s;
			s.data = std::move(b);
			s.duration = audio.block();
			part.tracks[kAudioTrack].push_back(std::move(s));
		}
		blocks.clear();
	};
	const auto encode_sound = [&](uint64_t until) {
		const uint32_t n = audio.block();
		while (align->ready() >= n && sound_fed + n <= until) {
			pcm.resize((size_t)n * 2);
			align->take(pcm.data(), n);
			sound_fed += n;
			audio.encode(pcm.data(), &blocks);
		}
		take_blocks();
	};
	const auto write_part = [&] {
		if (part.tracks[kVideoTrack].empty() && part.tracks[kAudioTrack].empty()) {
			return;
		}
		std::vector<uint8_t> d = fragmenter.fragment(part);
		if (!head.empty()) {
			d.insert(d.begin(), head.begin(), head.end());
			head.clear();
		}
		part = Mp4Fragment();
		const int64_t t0 = now_ns();
		if (!disk.write(std::move(d))) {
			broken = true;
		}
		hand.add(now_ns() - t0);
	};
	const auto close_held = [&](uint32_t duration) {
		held.duration = held_meta.duration = duration;
		part.tracks[kVideoTrack].push_back(std::move(held));
		part.tracks[kMetaTrack].push_back(std::move(held_meta));
		have_held = false;
	};
	const auto take_frames = [&](std::vector<EncodedFrame> *frames) {
		for (EncodedFrame &f : *frames) {
			bool matched;
			const dxrmedia::FrameMeta meta = metas.take(f.pts, &matched);
			if (!have_setup) {
				collect_parameter_sets(choice.codec, f.data.data(), f.data.size(), &sets);
				setup.hevc = choice.codec == Codec::Hevc;
				setup.width = cfg.eye_width * 2;
				setup.height = cfg.eye_height;
				setup.video_config = decoder_config(choice.codec, sets);
				setup.audio = cfg.audio;
				if (cfg.audio) {
					setup.audio_config = audio.config();
					setup.audio_priming = audio.priming();
					setup.audio_bitrate = (uint32_t)cfg.audio_bitrate;
				}
				if (test_hooks().index_room != 0) {
					setup.room = test_hooks().index_room;
				}
				if (setup.video_config.empty() || !f.key) {
					continue; // a file begins with a whole picture
				}
				head = mp4_header(setup);
				have_setup = true;
			}
			if (have_held && f.pts <= held_pts) {
				continue; // tried before: does not happen
			}
			if (have_held) {
				close_held((uint32_t)(f.pts - held_pts));
				const int64_t length = f.pts - part_pts;
				if (length >= 90000 || (f.key && length >= 45000)) {
					write_part();
					part_pts = f.pts;
				}
			}
			held.data = to_sample(choice.codec, f.data.data(), f.data.size());
			held.key = f.key;
			const auto m32 = dxrmedia::encode_frame_meta(meta);
			held_meta.data.assign(m32.begin(), m32.end());
			held_meta.key = true;
			held_pts = f.pts;
			have_held = true;
			std::lock_guard<std::mutex> lk(m);
			st.frames_encoded++;
		}
		frames->clear();
	};
	const auto take_sounds = [&](std::deque<Sound> *in) {
		for (const Sound &s : *in) {
			align->push(s.pcm.data(), s.pcm.size() / 2, s.rate, s.t);
		}
		in->clear();
	};

	std::vector<EncodedFrame> frames;
	bool first = true;
	while (!broken && problem->empty()) {
		Picture p;
		std::deque<Sound> in;
		{
			std::unique_lock<std::mutex> lk(m);
			cv.wait(lk, [&] { return !pictures.empty() || !sounds.empty() || stopping; });
			in.swap(sounds);
			sound_waiting = 0;
			if (!pictures.empty()) {
				p = std::move(pictures.front());
				pictures.pop_front();
			} else if (stopping && in.empty()) {
				break;
			}
		}
		take_sounds(&in);
		if (p.picture) {
			if (first) {
				align->begin(p.t);
				first = false;
			}
			const int64_t pts = ticks(p.t - first_t);
			metas.push(pts, p.meta);
			const int64_t t0 = now_ns(), c0 = thread_cpu_ns();
			if (!video.encode(p.picture, pts, &frames, &why)) {
				*problem = "the video encoder failed: " + why;
			}
			encode.add(now_ns() - t0);
			encode_cpu += thread_cpu_ns() - c0;
			fed_pts = pts;
			take_frames(&frames);
			std::lock_guard<std::mutex> lk(m);
			p.picture.reset();
			trim_pool();
		}
		if (cfg.audio && !first) {
			encode_sound((uint64_t)fed_pts * 48000 / 90000); // never past the picture: that is where the clip may end
		}
		const std::string t = disk.trouble();
		if (!t.empty()) {
			*problem = t;
		}
		std::lock_guard<std::mutex> lk(m);
		st.bytes_written = disk.written();
	}
	set_state(RecorderState::Finishing);

	if (!broken) {
		if (!first && video.flush(&frames, &why)) {
			take_frames(&frames);
		}
		if (have_held) {
			close_held(nominal);
			const uint64_t end = (uint64_t)(held_pts + nominal) * 48000 / 90000;
			// The sound up to the last picture may still be on its way.
			const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
			while (cfg.audio && align->any_sound() && align->made() < end) {
				std::deque<Sound> in;
				{
					std::unique_lock<std::mutex> lk(m);
					if (!cv.wait_until(lk, until, [&] { return !sounds.empty(); })) {
						break;
					}
					in.swap(sounds);
					sound_waiting = 0;
				}
				take_sounds(&in);
			}
			if (cfg.audio && align->any_sound()) {
				align->finish(end);
				encode_sound(UINT64_MAX);
				const size_t rest = align->ready();
				if (rest > 0) {
					pcm.assign((size_t)audio.block() * 2, 0.0f);
					align->take(pcm.data(), rest);
					audio.encode(pcm.data(), &blocks);
				}
				audio.flush(&blocks);
				take_blocks();
			}
		}
		write_part();
	}
	disk.finish();
	const std::string t = disk.trouble();
	if (problem->empty() && !t.empty() && broken) {
		*problem = t;
	}
	std::lock_guard<std::mutex> lk(m);
	taking_sound = false;
	st.bytes_written = disk.written();
	timings.prepare = prepare.time();
	timings.prepare_cpu_ms = prepare.n > 0 ? (double)prepare_cpu / 1e6 / (double)prepare.n : 0;
	timings.encode = encode.time();
	timings.encode_cpu_ms = encode.n > 0 ? (double)encode_cpu / 1e6 / (double)encode.n : 0;
	timings.hand_to_disk = hand.time();
	timings.disk = disk.time();
}

void
Recorder::Impl::run()
{
	const ComScope com;
	std::string problem;
	AudioAlign align;
	set_urgent(true);
	work(&problem, &align);
	set_urgent(false);
	{
		std::lock_guard<std::mutex> lk(m);
		state = RecorderState::Finishing;
		st.problem = problem;
		taking_sound = false;
		pictures.clear();
		pool.clear();
		sounds.clear();
	}
	video.close();
	audio.close();

	const dxrmedia::StereoMeta meta = clip_meta(cfg.stereo, cfg.eye_width, cfg.eye_height);
	bool empty = false;
	RecorderResult r = complete_recording(&file, recording, cfg.path, &meta, &empty);
	file.close();
	if (!r.ok && empty && st.bytes_written == 0) { // not one second reached the disk
		rec_remove(recording);
		rec_remove(sidecar_of(recording));
		r.path.clear();
		r.error = problem.empty() ? "nothing was recorded" : problem;
	} else if (!r.ok && !problem.empty()) {
		r.error = problem + "; " + r.error;
	}
	std::string note;
	if (r.ok && !problem.empty()) {
		note = problem + ": the video ends there";
		note[0] = (char)std::toupper((unsigned char)note[0]);
	} else if (r.ok && cfg.audio && !r.has_audio) {
		note = "No sound came from the microphone";
	}
	if (!note.empty()) {
		r.warning = note + (r.warning.empty() ? "" : ". " + r.warning);
	}
	std::lock_guard<std::mutex> lk(m);
	r.encoder = st.encoder;
	r.timings = timings;
	r.frames_dropped = st.frames_dropped;
	r.frames_skipped = st.frames_skipped;
	r.audio_start_s = align.start_silence_s();
	r.audio_gap_s = align.gap_silence_s();
	r.audio_drift_ppm = align.drift_ppm();
	result = r;
	state = RecorderState::Finished;
}

// ---------------------------------------------------------------------------

Recorder::Recorder() : impl_(new Impl) {}

Recorder::~Recorder()
{
	stop();
}

bool
Recorder::start(const RecorderConfig &config, std::string *why)
{
	Impl &d = *impl_;
	std::string ignored;
	std::string &w = why != nullptr ? *why : ignored;
	std::lock_guard<std::mutex> control(d.control);
	{
		std::lock_guard<std::mutex> lk(d.m);
		if (d.state != RecorderState::Idle) {
			w = "a clip is already being recorded";
			return false;
		}
	}
	const std::string &p = config.path;
	const uint32_t ew = config.eye_width, eh = config.eye_height;
	if (p.size() < 9 || p.compare(p.size() - 8, 8, "_sbs.mp4") != 0) {
		w = "the file's name has to end in _sbs.mp4";
		return false;
	}
	if (ew == 0 || eh == 0 || ew % 2 != 0 || eh % 2 != 0 || ew > 8192 || eh > 8192) {
		w = "a picture of this size cannot be recorded";
		return false;
	}
	if (!(config.fps >= 1 && config.fps <= 240)) {
		w = "a frame rate like this cannot be recorded";
		return false;
	}
	if (rec_exists(p)) {
		w = "a file of that name exists";
		return false;
	}
	if (rec_free_space(p) < config.min_free_bytes) {
		w = "the disk is almost full";
		return false;
	}
	std::string xmp;
	if (!dxrmedia::xmp_serialize(clip_meta(config.stereo, ew, eh), xmp, &w)) {
		return false;
	}
	d.recording = recording_of(p);
	if (!d.file.create(d.recording, &w)) {
		return false;
	}
	if (!rec_write_all(sidecar_of(d.recording), xmp)) {
		d.file.close();
		rec_remove(d.recording);
		w = "the folder cannot be written to";
		return false;
	}
	const uint32_t threads = std::min(8u, config.prepare_threads != 0 ? config.prepare_threads : prepare_threads());
	{
		std::lock_guard<std::mutex> one(d.pushing);
		if (!d.bands || d.bands->threads() != threads) { // they stay for the next clip
			d.bands.reset(new Bands(threads));
		}
	}
	std::lock_guard<std::mutex> lk(d.m);
	d.cfg = config;
	if (config.queue_frames == 0) {
		const size_t fit = kQueueBytes / ((size_t)ew * eh * 3);
		d.cfg.queue_frames = (uint32_t)std::max<size_t>(4, std::min(fit, (size_t)std::ceil(config.fps * kQueueSeconds)));
	}
	d.timings = RecorderTimings();
	d.timings.queue_limit = d.cfg.queue_frames;
	d.timings.prepare_threads = threads;
	d.prepare = Step();
	d.prepare_cpu = 0;
	d.st = RecorderStats();
	d.result = RecorderResult();
	d.stopping = false;
	d.taking_sound = config.audio;
	d.sound_waiting = 0;
	d.first_t = d.last_t = 0;
	d.cadence.start(config.limit_to_fps ? config.fps : 0);
	d.state = RecorderState::Starting;
	d.thread = std::thread(&Impl::run, &d);
	return true;
}

PushResult
Recorder::push_video(const VideoFrame &f)
{
	Impl &d = *impl_;
	std::lock_guard<std::mutex> one(d.pushing);
	Picture p;
	uint32_t w, h;
	ColorSpace color;
	{
		std::lock_guard<std::mutex> lk(d.m);
		if (d.state != RecorderState::Recording || d.stopping) {
			return PushResult::NotRecording;
		}
		w = d.cfg.eye_width * 2;
		h = d.cfg.eye_height;
		color = d.cfg.color;
		if (!can_prepare(f, w, h)) {
			return PushResult::Invalid;
		}
		// 1/90000 s is the file's clock: two frames need two times on it.
		const bool later = d.st.frames_taken == 0 || f.timestamp_ns - d.last_t > 20000;
		if (later && d.pictures.size() >= d.cfg.queue_frames) {
			d.st.frames_dropped++;
			return PushResult::Dropped;
		}
		if (!later || !d.cadence.take(f.timestamp_ns)) {
			d.st.frames_skipped++;
			return PushResult::Skipped;
		}
		p.picture = d.take_picture();
		if (!p.picture) {
			p.picture = std::make_shared<ReadyPicture>(w, h);
			d.pool.push_back(p.picture);
		}
	}
	const int64_t t0 = now_ns();
	{
		const UrgentScope urgent;
		prepare(f, color, w, h, d.bands.get(), p.picture.get());
	}
	const int64_t took = now_ns() - t0, cpu = d.bands->take_cpu_ns();
	p.t = f.timestamp_ns;
	p.meta = f.meta;
	{
		std::lock_guard<std::mutex> lk(d.m);
		if (d.state != RecorderState::Recording || d.stopping) {
			return PushResult::NotRecording;
		}
		if (d.st.frames_taken++ == 0) {
			d.first_t = f.timestamp_ns;
		}
		d.last_t = f.timestamp_ns;
		d.st.duration_s = (double)(d.last_t - d.first_t) * 1e-9;
		d.prepare.add(took);
		d.prepare_cpu += cpu;
		d.pictures.push_back(std::move(p));
		d.timings.queue_longest = std::max(d.timings.queue_longest, (uint32_t)d.pictures.size());
	}
	d.cv.notify_all();
	return PushResult::Queued;
}

bool
Recorder::push_audio(const AudioChunk &c)
{
	Impl &d = *impl_;
	if (c.data == nullptr || c.frames == 0 || c.channels == 0 || c.sample_rate < 8000 || c.sample_rate > 384000) {
		return false;
	}
	{
		std::lock_guard<std::mutex> lk(d.m);
		if (!d.taking_sound || d.sound_waiting + c.frames > kAudioWaiting) {
			return false;
		}
	}
	Sound s;
	s.rate = c.sample_rate;
	s.t = c.timestamp_ns;
	s.pcm.resize(c.frames * 2);
	const size_t right = c.channels > 1 ? 1 : 0;
	for (size_t i = 0; i < c.frames; i++) {
		s.pcm[i * 2] = sample_at(c, i * c.channels);
		s.pcm[i * 2 + 1] = sample_at(c, i * c.channels + right);
	}
	{
		std::lock_guard<std::mutex> lk(d.m);
		if (!d.taking_sound) {
			return false;
		}
		d.sound_waiting += c.frames;
		d.sounds.push_back(std::move(s));
	}
	d.cv.notify_all();
	return true;
}

void
Recorder::request_stop()
{
	{
		std::lock_guard<std::mutex> lk(impl_->m);
		impl_->stopping = true;
	}
	impl_->cv.notify_all();
}

bool
Recorder::finished() const
{
	std::lock_guard<std::mutex> lk(impl_->m);
	return impl_->state == RecorderState::Finished || impl_->state == RecorderState::Idle;
}

RecorderResult
Recorder::stop()
{
	Impl &d = *impl_;
	request_stop();
	std::lock_guard<std::mutex> control(d.control);
	if (!d.thread.joinable()) {
		RecorderResult r;
		r.error = "nothing was recorded";
		return r;
	}
	d.thread.join();
	std::lock_guard<std::mutex> lk(d.m);
	d.state = RecorderState::Idle;
	return d.result;
}

RecorderStats
Recorder::stats() const
{
	std::lock_guard<std::mutex> lk(impl_->m);
	RecorderStats s = impl_->st;
	s.state = impl_->state;
	return s;
}

// ---------------------------------------------------------------------------

std::vector<EncoderInfo>
probe_encoders(uint32_t eye_width, uint32_t eye_height, double fps, bool first_only)
{
	const ComScope com;
	std::vector<EncoderInfo> out;
	VideoParams v;
	v.width = eye_width * 2;
	v.height = eye_height;
	v.fps = fps;
	const std::vector<EncoderChoice> &all = encoder_choices();
	bool found = false;
	for (size_t i = 0; i < all.size(); i++) {
		EncoderInfo e;
		e.name = encoder_label(all[i]);
		e.codec = all[i].codec == Codec::Hevc ? "hevc" : "h264";
		e.hardware = all[i].hardware;
		e.usable = !refused(i, &e.reason) && try_encoder(all[i], v, &e.reason);
		if (e.usable && !found) {
			found = true;
			remember(v, (int)i);
		}
		out.push_back(e);
		if (found && first_only) {
			break;
		}
	}
	return out;
}

} // namespace desktop
} // namespace dxrcam
