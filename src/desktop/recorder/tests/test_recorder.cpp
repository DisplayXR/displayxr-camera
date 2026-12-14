// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The whole recorder with the encoder this machine has, read back by dxrmedia and,
// as an independent reader, by ffprobe / ffmpeg. They are needed: without them the
// test fails (DXRCAM_TEST_NO_FFMPEG=1 leaves those checks out).
//     test_recorder [part of a test's name]
#include "check.h"
#include "complete.h"
#include "rec_file.h"
#include "recorder.h"
#include "recorder_test_hooks.h"
#include "synth.h"

#include "dxrmedia/xmp.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <thread>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#endif

using namespace dxrcam::desktop;

static const int64_t kEpoch = 777000000000LL;
static bool g_ffmpeg = true;
static std::string g_dir;

static int64_t
ns(double s)
{
	return (int64_t)std::llround(s * 1e9);
}

static double
seconds_now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void
make_folder(const std::string &p)
{
#ifdef _WIN32
	wchar_t w[1024];
	MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024);
	_wmkdir(w);
#else
	mkdir(p.c_str(), 0755);
#endif
}

// An empty folder for one test.
static std::string
folder(const std::string &name)
{
	const std::string p = g_dir + "/" + name;
	make_folder(p);
	for (const std::string &f : rec_list(p)) {
		rec_remove(p + "/" + f);
	}
	return p;
}

static size_t
files_in(const std::string &p)
{
	size_t n = 0;
	for (const std::string &f : rec_list(p)) {
		n += f != "." && f != "..";
	}
	return n;
}

static bool
run(const std::string &command)
{
#ifdef _WIN32
	return std::system(("\"" + command + "\"").c_str()) == 0; // cmd takes the outer quotes away
#else
	return std::system(command.c_str()) == 0;
#endif
}

static std::string
output_of(const std::string &command)
{
	const std::string tmp = g_dir + "/out.txt";
	std::string s;
	if (!run(command + " > \"" + tmp + "\"") || !rec_read_all(tmp, &s)) {
		std::printf("  FAIL: %s\n", command.c_str());
		g_fail++;
	}
	s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
	return s;
}

static std::vector<std::string>
lines(const std::string &s)
{
	std::vector<std::string> o;
	size_t at = 0, e;
	while ((e = s.find('\n', at)) != std::string::npos) {
		if (e > at) {
			o.push_back(s.substr(at, e - at));
		}
		at = e + 1;
	}
	return o;
}

static std::vector<double>
times_of(const std::string &clip, const char *stream)
{
	std::vector<double> t;
	for (const std::string &l : lines(output_of(std::string("ffprobe -v error -select_streams ") + stream +
	                                            " -show_entries packet=pts_time -of csv=p=0 \"" + clip + "\""))) {
		t.push_back(std::atof(l.c_str()));
	}
	return t;
}

static std::vector<uint8_t>
picture_of(const std::string &clip, double at, size_t size)
{
	const std::string raw = g_dir + "/frame.yuv";
	rec_remove(raw);
	char sel[64];
	std::snprintf(sel, sizeof(sel), "%.4f", at);
	run("ffmpeg -nostdin -v error -i \"" + clip + "\" -ss " + sel + " -frames:v 1 -f rawvideo -pix_fmt yuv420p -y \"" + raw + "\"");
	std::string s;
	rec_read_all(raw, &s);
	CHECK(s.size() == size);
	s.resize(size);
	return std::vector<uint8_t>(s.begin(), s.end());
}

// The decoded sound, 48 kHz, left channel; the pictures and the sound without a decoding error.
static std::vector<int16_t>
sound_of(const std::string &clip)
{
	const std::string raw = g_dir + "/sound.pcm";
	rec_remove(raw);
	CHECK(run("ffmpeg -nostdin -v error -i \"" + clip + "\" -map 0:a -f s16le -ac 1 -y \"" + raw + "\""));
	std::string s;
	rec_read_all(raw, &s);
	std::vector<int16_t> v(s.size() / 2);
	std::memcpy(v.data(), s.data(), v.size() * 2);
	return v;
}

static void
decodes(const std::string &clip)
{
	if (g_ffmpeg) {
		CHECK(output_of("ffmpeg -nostdin -v error -i \"" + clip + "\" -map 0:v -map 0:a? -f null - 2>&1").empty());
	}
}

static dxrmedia::Mp4Info
probe(const std::string &clip)
{
	dxrmedia::Mp4Info i;
	std::string why;
	if (!dxrmedia::mp4_probe(clip, i, &why)) {
		std::printf("  FAIL: %s: %s\n", clip.c_str(), why.c_str());
		g_fail++;
	}
	return i;
}

// ------------------------------------------------------------------ a clip

struct Take
{
	RecorderConfig cfg;
	std::vector<double> times;               //!< of the pictures, seconds
	double sound_from = 0, sound_to = -1;    //!< none when empty
	double sound_ppm = 0;
	std::vector<PushResult> pushed;
	double slowest_push = 0;
	bool half = false;   //!< the camera's frames are half side-by-side
	bool patient = true; //!< wait for room in the queue
	std::function<void(Recorder &, size_t)> before_picture;

	explicit Take(const std::string &path, double seconds = 2, double fps = 30)
	{
		cfg.path = path;
		cfg.eye_width = 320;
		cfg.eye_height = 240;
		cfg.fps = fps;
		cfg.min_free_bytes = 0;
		cfg.stereo.facing = "external";
		cfg.stereo.cameraName = "Test camera";
		for (int i = 0; i < (int)std::lround(seconds * fps); i++) {
			times.push_back(i / fps);
		}
	}

	static float
	convergence(size_t i)
	{
		return 0.01f + 0.0001f * (float)((i * 7) % 50);
	}

	RecorderResult
	record()
	{
		Recorder rec;
		return record(rec);
	}

	RecorderResult
	record(Recorder &rec)
	{
		std::string why;
		cfg.audio = cfg.audio || sound_to > sound_from;
		if (!rec.start(cfg, &why)) {
			RecorderResult r;
			r.error = why;
			return r;
		}
		while (rec.stats().state == RecorderState::Starting) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		SynthPicture pic(cfg.eye_width, cfg.eye_height, half);
		std::vector<int16_t> pcm(480 * 2);
		uint64_t block = 0;
		const double rate = 48000 * (1 + sound_ppm * 1e-6);
		const auto sound_up_to = [&](double t) {
			for (;; block++) {
				const double b = sound_from + (double)block * 480 / rate;
				if (b > t || b >= sound_to) {
					break;
				}
				for (size_t k = 0; k < 480; k++) {
					pcm[2 * k] = pcm[2 * k + 1] = (int16_t)(32767 * synth_sound(b + (double)k / rate));
				}
				AudioChunk a;
				a.data = pcm.data();
				a.frames = 480;
				a.timestamp_ns = kEpoch + ns(b);
				rec.push_audio(a);
			}
		};
		for (size_t i = 0; i < times.size(); i++) {
			sound_up_to(times[i]);
			if (before_picture) {
				before_picture(rec, i);
			}
			VideoFrame f = pic.at(times[i], kEpoch + ns(times[i]));
			f.meta.convergenceValid = true;
			f.meta.convergence = convergence(i);
			PushResult p;
			do {
				const double t0 = seconds_now();
				p = rec.push_video(f);
				slowest_push = std::max(slowest_push, seconds_now() - t0);
				if (p == PushResult::Dropped && patient) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			} while (p == PushResult::Dropped && patient);
			pushed.push_back(p);
		}
		sound_up_to(times.empty() ? 0 : times.back() + 0.5);
		return rec.stop();
	}
};

static void
good(const RecorderResult &r)
{
	if (!r.ok) {
		std::printf("  FAIL: no clip: %s\n", r.error.c_str());
		g_fail++;
	}
}

// Where the clicks of the sound are against the whole seconds of the pictures' time:
// the largest distance in [from, to), in seconds; -1 when a click is missing.
static double
click_distance(const std::vector<int16_t> &s, double from, double to)
{
	double worst = 0;
	for (int k = (int)std::ceil(from); k < to; k++) {
		const int64_t mid = (int64_t)k * 48000;
		int64_t at = -1;
		for (int64_t i = std::max<int64_t>(0, mid - 9600); i < mid + 9600 && i < (int64_t)s.size(); i++) {
			if (std::abs(s[(size_t)i]) > 12000) {
				at = i;
				break;
			}
		}
		if (at < 0) {
			return -1;
		}
		worst = std::max(worst, std::fabs((double)(at - mid)) / 48000);
	}
	return worst;
}

// ------------------------------------------------------------------- tests

static void
test_clip()
{
	// A camera that is not a clock: steps of 30 to 37 ms, and one picture missing.
	Take t(folder("clip") + "/DXR_1_sbs.mp4", 0, 30);
	double at = 0;
	for (int i = 0; i < 90; i++) {
		t.times.push_back(at);
		at += 0.030 + 0.0011 * (i * 5 % 7) + (i == 40 ? 0.033 : 0);
	}
	t.sound_to = 99;
	const RecorderResult r = t.record();
	good(r);
	std::printf("  encoder: %s\n", r.encoder.c_str());
	CHECK(r.path == t.cfg.path && r.warning.empty() && r.fast_start && r.has_audio);
	CHECK(r.frames == 90 && r.frames_skipped == 0);
	CHECK_NEAR(r.duration_s, t.times.back() + 1 / 30.0, 0.0001);
	CHECK(files_in(g_dir + "/clip") == 1); // no sidecar, no recording left

	const dxrmedia::Mp4Info info = probe(r.path);
	const std::vector<std::string> order = {"ftyp", "free", "moov", "uuid", "free", "mdat"};
	CHECK(info.topLevel == order);
	CHECK(info.tracks.size() == 3 && info.metadataTrack >= 0 && info.tracks[0].st3dMode == 2);
	CHECK(info.tracks[0].sampleEntry == (r.codec == "hevc" ? "hvc1" : "avc1"));
	dxrmedia::StereoMeta m;
	CHECK(dxrmedia::xmp_parse(info.xmpPacket, m));
	CHECK(m.layout == "sbs-lr" && m.eyeWidth == 320 && m.eyeHeight == 240 && m.pixelSource == "stream");
	CHECK(m.cameraName == "Test camera" && m.facing == "external" && m.rectified == true && m.alignment == "parallel");
	std::vector<float> c;
	for (size_t i = 0; i < 90; i++) {
		c.push_back(Take::convergence(i));
	}
	std::vector<std::vector<uint8_t>> samples;
	CHECK(dxrmedia::mp4_read_samples(r.path, info.tracks[(size_t)info.metadataTrack].trackId, 1000, samples));
	CHECK(samples.size() == 90);
	for (size_t i = 0; i < samples.size(); i++) {
		dxrmedia::FrameMeta f;
		CHECK(dxrmedia::decode_frame_meta(samples[i].data(), samples[i].size(), f) && f.convergenceValid &&
		      f.convergence == c[i]);
	}
	std::sort(c.begin(), c.end());
	CHECK(m.convergence.has_value());
	CHECK_NEAR(m.convergence.value_or(0), c[45], 1e-6);
	CHECK(m.convergenceSource == "auto");

	if (g_ffmpeg) {
		const std::vector<double> v = times_of(r.path, "v:0"), d = times_of(r.path, "d:0");
		CHECK(v.size() == 90 && d == v);
		for (size_t i = 0; i < v.size() && i < 90; i++) {
			CHECK_NEAR(v[i], t.times[i], 0.00002); // the capture times
		}
		const std::string s = output_of("ffprobe -v error -select_streams v:0 -show_entries "
		                                "stream=color_range,color_space,color_transfer,color_primaries,width,height:"
		                                "stream_side_data=type -of default=nw=1 \"" + r.path + "\"");
		for (const char *want : {"width=640", "height=240", "color_range=tv", "color_space=bt709",
		                         "color_transfer=bt709", "color_primaries=bt709", "type=side by side"}) {
			if (s.find(want) == std::string::npos) {
				std::printf("  FAIL: ffprobe does not say %s\n", want);
				g_fail++;
			}
		}
		const double sound = std::atof(output_of("ffprobe -v error -select_streams a:0 -show_entries stream=duration "
		                                         "-of csv=p=0 \"" + r.path + "\"").c_str());
		CHECK_NEAR(sound, r.duration_s, 0.001);
		decodes(r.path);
	}
}

static void
picture_is_right(bool half)
{
	Take t(folder(half ? "picture half" : "picture") + "/DXR_1_sbs.mp4", 1, 30);
	t.half = half;
	t.cfg.prepare_threads = half ? 3 : 0;
	t.cfg.eye_width = 1920;
	t.cfg.eye_height = 1080;
	const RecorderResult r = t.record();
	good(r);
	std::printf("  size and colour%s: %.2f ms a frame on %u threads, %.2f ms of processor time\n", half ? " of a half frame" : "",
	            r.timings.prepare.mean_ms, r.timings.prepare_threads, r.timings.prepare_cpu_ms);
	CHECK(r.timings.prepare.mean_ms > 0 && r.timings.prepare_threads >= (half ? 3u : 1u));
	if (!g_ffmpeg || !r.ok) {
		return;
	}
	const size_t w = 3840, h = 1080;
	const std::vector<uint8_t> p = picture_of(r.path, 0.5, w * h * 3 / 2);
	const uint8_t *u = &p[w * h], *v = &p[w * h * 5 / 4];
	const auto at = [&](size_t x, size_t y, int py, int pu, int pv) {
		CHECK_NEAR(p[y * w + x], py, 4);
		CHECK_NEAR(u[y / 2 * w / 2 + x / 2], pu, 4);
		CHECK_NEAR(v[y / 2 * w / 2 + x / 2], pv, 4);
	};
	at(100, 100, 63, 102, 240);         // left eye: red, in BT.709 limited range
	at(1920 + 100, 100, 32, 240, 118);  // right eye: blue
	at(960, 900, 16 + 219 / 2, 128, 128); // the middle of the ramp
	at(1920 + 1900, 700, 16 + 219 * 252 / 255, 128, 128);
}

static void
test_picture()
{
	// The size of the real thing, and the colours in it, from both kinds of camera.
	picture_is_right(false);
	picture_is_right(true);

	// Pictures that wait for the encoder stay as they were while newer ones are made:
	// the bar that moves is in each where it was at that time.
	Take t(folder("picture waits") + "/DXR_1_sbs.mp4", 2, 30);
	t.cfg.queue_frames = 10;
	test_hooks().encode_delay_ms = 15;
	const RecorderResult r = t.record();
	test_hooks().encode_delay_ms = 0;
	good(r);
	CHECK(r.frames == 60 && r.timings.queue_longest >= 5);
	for (const size_t i : {3u, 17u, 31u, 45u}) {
		if (!g_ffmpeg || !r.ok) {
			break;
		}
		const std::vector<uint8_t> p = picture_of(r.path, t.times[i] - 0.01, 640 * 240 * 3 / 2);
		const uint8_t *const row = &p[(size_t)135 * 640]; // through the bar's band
		const size_t at = (size_t)(std::max_element(row, row + 320) - row);
		const size_t want = (size_t)(t.times[i] * 200) % (320 - 8);
		CHECK(row[at] > 180 && at + 2 >= want && at <= want + 9);
	}
}

static void
test_sound_in_step()
{
	Take t(folder("sound") + "/DXR_1_sbs.mp4", 4.5, 30);
	t.sound_from = -1; // the microphone runs before the first picture
	t.sound_to = 99;
	RecorderResult r = t.record();
	good(r);
	CHECK_NEAR(r.audio_start_s, 0, 0.0005);
	if (g_ffmpeg) {
		const double d = click_distance(sound_of(r.path), 0, 4.5);
		std::printf("  click to flash: %.2f ms\n", d * 1e3);
		CHECK(d >= 0 && d < 0.001);
	}
	// It starts 1.25 s late.
	Take late(folder("sound") + "/DXR_2_sbs.mp4", 4.5, 30);
	late.sound_from = 1.25;
	late.sound_to = 99;
	r = late.record();
	good(r);
	CHECK(r.has_audio);
	CHECK_NEAR(r.audio_start_s, 1.25, 0.001);
	if (g_ffmpeg) {
		const std::vector<int16_t> s = sound_of(r.path);
		const double d = click_distance(s, 2, 4.5);
		CHECK(d >= 0 && d < 0.001);
		CHECK_NEAR((double)s.size() / 48000, r.duration_s, 0.03);
	}
}

static void
test_drift()
{
	// Five minutes with a sound device that runs 500 ppm fast: 150 ms at the end if nobody looked.
	Take t(folder("drift") + "/DXR_1_sbs.mp4", 300, 10);
	t.cfg.eye_width = 160;
	t.cfg.eye_height = 120;
	t.sound_to = 999;
	t.sound_ppm = 500;
	const RecorderResult r = t.record();
	good(r);
	CHECK(r.frames == 3000);
	CHECK_NEAR(r.audio_drift_ppm, 500, 5);
	if (g_ffmpeg) {
		const std::vector<int16_t> s = sound_of(r.path);
		const double d = click_distance(s, 10, 300);
		std::printf("  clock: %+.1f ppm; click to flash in five minutes: %.2f ms at most\n", r.audio_drift_ppm, d * 1e3);
		CHECK(d >= 0 && d < 0.003);
		CHECK_NEAR((double)s.size() / 48000, 300, 0.03);
	}
}

static void
test_no_sound()
{
	Take t(folder("silent") + "/DXR_1_sbs.mp4", 1);
	RecorderResult r = t.record();
	good(r);
	CHECK(!r.has_audio && r.warning.empty() && probe(r.path).tracks.size() == 2);
	decodes(r.path);
	Take dead(folder("silent") + "/DXR_2_sbs.mp4", 1); // a microphone that gives nothing
	dead.cfg.audio = true;
	r = dead.record();
	good(r);
	CHECK(!r.has_audio && !r.warning.empty() && probe(r.path).tracks.size() == 2);
	decodes(r.path);
}

static void
test_queue_full()
{
	Take t(folder("queue") + "/DXR_1_sbs.mp4", 2);
	t.patient = false;
	t.cfg.queue_frames = 4;
	test_hooks().encode_delay_ms = 60;
	const RecorderResult r = t.record();
	test_hooks().encode_delay_ms = 0;
	good(r);
	const size_t taken = (size_t)std::count(t.pushed.begin(), t.pushed.end(), PushResult::Queued);
	const size_t dropped = (size_t)std::count(t.pushed.begin(), t.pushed.end(), PushResult::Dropped);
	std::printf("  %zu taken, %zu dropped\n", taken, dropped);
	CHECK(taken + dropped == 60 && dropped > 30 && taken >= 4);
	CHECK(r.frames == taken && r.frames_dropped == dropped);
	CHECK(t.slowest_push < 0.05); // one frame of the encoder takes 60 ms: it never waited for it
	decodes(r.path);
}

static void
test_stall()
{
	// A busy GPU holds up the encoder for 400 ms, in real time at 60 a second: nothing is lost.
	const auto real_time = [](Take *t, double t0) {
		t->patient = false;
		t->before_picture = [t, t0](Recorder &, size_t i) {
			while (seconds_now() < t0 + t->times[i]) {
				std::this_thread::sleep_for(std::chrono::microseconds(500));
			}
		};
	};
	Take t(folder("stall") + "/DXR_1_sbs.mp4", 2, 60);
	test_hooks().encode_stall_ms = 400;
	real_time(&t, seconds_now() + 1); // the encoder is open by then
	RecorderResult r = t.record();
	test_hooks().encode_stall_ms = 0;
	good(r);
	std::printf("  encoder held up: longest queue %u of %u, longest frame %.0f ms\n", r.timings.queue_longest,
	            r.timings.queue_limit, r.timings.encode.max_ms);
	CHECK(r.frames == 120 && r.frames_dropped == 0);
	CHECK(r.timings.queue_limit == 45 && r.timings.queue_longest >= 15 && r.timings.encode.max_ms >= 400);
	CHECK(t.slowest_push < 0.1);

	// A disk that needs 700 ms for every second: the encoder does not notice.
	Take d(folder("stall") + "/DXR_2_sbs.mp4", 4, 60);
	test_hooks().disk_delay_ms = 700;
	real_time(&d, seconds_now() + 1);
	r = d.record();
	test_hooks().disk_delay_ms = 0;
	good(r);
	std::printf("  slow disk: %.0f ms a fragment, longest wait for it %.1f ms\n", r.timings.disk.mean_ms,
	            r.timings.hand_to_disk.max_ms);
	CHECK(r.frames == 240 && r.frames_dropped == 0 && r.timings.disk.mean_ms >= 700 && r.timings.hand_to_disk.max_ms < 300);

	// An encoder that is always too slow: the queue fills to its limit and no further.
	Take s(folder("stall") + "/DXR_3_sbs.mp4", 3, 60);
	test_hooks().encode_delay_ms = 50;
	real_time(&s, seconds_now() + 1);
	r = s.record();
	test_hooks().encode_delay_ms = 0;
	good(r);
	std::printf("  always too slow: %llu kept, %llu dropped, longest queue %u\n", (unsigned long long)r.frames,
	            (unsigned long long)r.frames_dropped, r.timings.queue_longest);
	CHECK(r.frames + r.frames_dropped == 180 && r.frames_dropped > 30 && r.timings.queue_longest == 45);
	CHECK(s.slowest_push < 0.1);

	// Large pictures: the limit is memory, not time.
	Take big(folder("stall") + "/DXR_4_sbs.mp4", 0.2, 60);
	big.cfg.eye_width = 2560;
	big.cfg.eye_height = 1600;
	r = big.record();
	CHECK(r.timings.queue_limit == (320u << 20) / (2560 * 1600 * 3));
}

static void
test_options()
{
	// What the tester can force.
	const EncoderInfo last = probe_encoders(320, 240, 30).back();
	Take t(folder("options") + "/DXR_1_sbs.mp4", 1);
	t.cfg.encoder = last.name;
	t.cfg.encoder_options = "g=10";
	RecorderResult r = t.record();
	good(r);
	CHECK(r.encoder == last.name);
	if (g_ffmpeg && r.ok) {
		const std::string flags = output_of("ffprobe -v error -select_streams v:0 -show_entries packet=flags -of csv=p=0 \"" + r.path + "\"");
		CHECK(std::count(flags.begin(), flags.end(), 'K') >= 3);
	}
	Take bad(folder("options") + "/DXR_2_sbs.mp4", 1);
	bad.cfg.encoder = last.name;
	bad.cfg.encoder_options = "no-such-option=1";
	r = bad.record();
	CHECK(!r.ok && r.error.find("no-such-option") != std::string::npos);
}

static void
test_disk_full()
{
	// The index has its place already: what was recorded is a clip, without a free byte.
	Take t(folder("disk") + "/DXR_1_sbs.mp4", 20);
	t.sound_to = 99;
	test_hooks().file_limit = (1u << 20) + 260000;
	RecorderResult r = t.record();
	test_hooks().file_limit = 0;
	good(r);
	std::printf("  %llu frames; \"%s\"\n", (unsigned long long)r.frames, r.warning.c_str());
	CHECK(r.frames > 0 && r.frames < 600 && r.warning.find("disk is full") != std::string::npos);
	CHECK(std::count(t.pushed.begin(), t.pushed.end(), PushResult::NotRecording) > 0);
	decodes(r.path);

	// Before that: it ends by itself while there is room for everything else.
	Take low(folder("disk") + "/DXR_2_sbs.mp4", 1);
	low.cfg.min_free_bytes = UINT64_MAX / 2;
	r = low.record();
	CHECK(!r.ok && r.error.find("disk") != std::string::npos);
}

static void
test_nothing()
{
	const std::string dir = folder("nothing");
	Take t(dir + "/DXR_1_sbs.mp4", 0);
	t.cfg.audio = true;
	Recorder rec;
	RecorderResult r = t.record(rec);
	CHECK(!r.ok && r.path.empty() && !r.error.empty());
	CHECK(files_in(dir) == 0);

	// Stopped while the encoder is still being opened.
	test_hooks().open_delay_ms = 400;
	std::string why;
	CHECK(rec.start(t.cfg, &why));
	CHECK(rec.stats().state == RecorderState::Starting);
	CHECK(!rec.start(t.cfg, &why) && !why.empty());
	VideoFrame f = SynthPicture(320, 240).at(0, 1);
	CHECK(rec.push_video(f) == PushResult::NotRecording);
	rec.request_stop();
	r = rec.stop();
	test_hooks().open_delay_ms = 0;
	CHECK(!r.ok && rec.finished() && files_in(dir) == 0);
	CHECK(!rec.stop().ok);

	// And it can record again.
	Take again(dir + "/DXR_2_sbs.mp4", 1);
	r = again.record(rec);
	good(r);
	CHECK(r.frames == 30);
	{
		Take left(dir + "/DXR_3_sbs.mp4", 0.5);
		std::string w2;
		Recorder gone; // destroyed while it records
		CHECK(gone.start(left.cfg, &w2));
	}
	CHECK(files_in(dir) == 1);
}

static void
test_refuses()
{
	const std::string dir = folder("refuses");
	Recorder rec;
	std::string why;
	const auto no = [&](const std::function<void(RecorderConfig &)> &change) {
		RecorderConfig c = Take(dir + "/DXR_1_sbs.mp4").cfg;
		change(c);
		why.clear();
		CHECK(!rec.start(c, &why) && !why.empty());
	};
	no([](RecorderConfig &c) { c.path = "x.mp4"; });
	no([&](RecorderConfig &c) { c.path = dir + "/not/there_sbs.mp4"; });
	no([](RecorderConfig &c) { c.eye_width = 321; });
	no([](RecorderConfig &c) { c.fps = 0; });
	CHECK(files_in(dir) == 0);

	Take t(dir + "/DXR_1_sbs.mp4", 1);
	SynthPicture pic(320, 240);
	t.before_picture = [&](Recorder &r, size_t i) {
		if (i == 5) {
			VideoFrame f = pic.at(0, kEpoch + ns(t.times[4])); // the same moment again
			CHECK(r.push_video(f) == PushResult::Skipped);
			f.y_pitch = 100;
			CHECK(r.push_video(f) == PushResult::Invalid);
			f.y_pitch = 640;
			f.half_sbs_rows = 240; // that would be 120 in the clip
			CHECK(r.push_video(f) == PushResult::Invalid);
			f = VideoFrame();
			CHECK(r.push_video(f) == PushResult::Invalid);
			rec_write_all(t.cfg.path, "somebody else's"); // the name is taken meanwhile
		}
	};
	RecorderResult r = t.record();
	good(r);
	CHECK(r.frames == 30 && r.frames_skipped == 1 && r.path == dir + "/DXR_1_1_sbs.mp4");
	std::string s;
	CHECK(rec_read_all(t.cfg.path, &s) && s == "somebody else's");
	no([](RecorderConfig &) {});

	// 60 pictures a second into a clip of 30.
	Take half(dir + "/DXR_4_sbs.mp4", 1, 60);
	half.cfg.fps = 30;
	half.cfg.limit_to_fps = true;
	r = half.record();
	good(r);
	CHECK(r.frames == 30 && r.frames_skipped == 30);
}

static void
test_fallback()
{
	// Every encoder but the last is "not there": the last one records.
	const std::vector<EncoderInfo> all = probe_encoders(320, 240, 30);
	CHECK(!all.empty() && all.back().usable);
	test_hooks().refuse_encoders = (uint32_t)all.size() - 1;
	Take t(folder("fallback") + "/DXR_1_sbs.mp4", 1);
	t.cfg.fps = 29; // not the one whose encoder is known already
	RecorderResult r = t.record();
	good(r);
	std::printf("  the last resort: %s\n", r.encoder.c_str());
	CHECK(r.encoder == all.back().name && r.codec == "h264" && r.frames == 30);
	decodes(r.path);
	// The known one is gone (a driver update, all its sessions in use): the next.
	test_hooks().refuse_encoders = 0;
	Take first(folder("fallback") + "/DXR_2_sbs.mp4", 1);
	first.cfg.fps = 28;
	const std::string best = first.record().encoder;
	if (best != all.back().name) {
		test_hooks().refuse_encoders = (uint32_t)all.size() - 1;
		Take next(folder("fallback") + "/DXR_3_sbs.mp4", 1);
		next.cfg.fps = 28;
		r = next.record();
		good(r);
		CHECK(r.encoder != best);
	}
	test_hooks().refuse_encoders = (uint32_t)all.size();
	const std::string dir = folder("fallback");
	Take none(dir + "/DXR_4_sbs.mp4", 1);
	none.cfg.fps = 27;
	r = none.record();
	CHECK(!r.ok && r.error.find("no video encoder") != std::string::npos && files_in(dir) == 0);
	test_hooks().refuse_encoders = 0;
}

static void
test_long_clip()
{
	// Longer than the room in front: the fast-start copy.
	Take t(folder("long") + "/DXR_1_sbs.mp4", 3);
	t.sound_to = 99;
	test_hooks().index_room = 1000;
	const RecorderResult r = t.record();
	test_hooks().index_room = 0;
	good(r);
	CHECK(r.fast_start && r.frames == 90 && files_in(g_dir + "/long") == 1);
	const dxrmedia::Mp4Info info = probe(r.path);
	const std::vector<std::string> order = {"ftyp", "moov", "uuid", "mdat"};
	CHECK(info.topLevel == order);
	decodes(r.path);
	if (g_ffmpeg) {
		const double d = click_distance(sound_of(r.path), 0, 3);
		CHECK(d >= 0 && d < 0.001);
	}
}

static void
test_crash()
{
	// Cut off at every step of finishing, with the index in front and at the end.
	for (const uint32_t room : {0u, 1000u}) {
		for (int step = 1; step <= 3; step++) {
			const std::string dir = folder("crash");
			Take t(dir + "/DXR_1_sbs.mp4", 3);
			t.sound_to = 99;
			t.cfg.stereo.baselineMm = 63.5;
			test_hooks().index_room = room;
			test_hooks().die_at_step = step;
			RecorderResult r = t.record();
			test_hooks().index_room = 0;
			test_hooks().die_at_step = 0;
			CHECK(!r.ok && r.path == dir + "/DXR_1_sbs.recording.mp4" && files_in(dir) == 2);
			const std::vector<std::string> found = find_interrupted(dir);
			CHECK(found.size() == 1 && found[0] == r.path);
			if (found.empty()) {
				continue;
			}
			r = recover(found[0]);
			good(r);
			CHECK(r.path == t.cfg.path && files_in(dir) == 1);
			const dxrmedia::Mp4Info info = probe(r.path);
			CHECK(info.tracks.size() == 3 && info.tracks[0].sampleCount == 90);
			dxrmedia::StereoMeta m;
			CHECK(dxrmedia::xmp_parse(info.xmpPacket, m) && m.baselineMm == 63.5 && m.convergence.has_value() &&
			      m.cameraName == "Test camera" && m.eyeWidth == 320);
			decodes(r.path);
		}
	}
	// The program dies while it records (a process of its own).
	const std::string dir = folder("crash");
	std::string program = "\"./dxr_record_test\"";
#ifdef _WIN32
	program = ".\\dxr_record_test.exe";
#endif
	run(program + " --crash-after=3.5 --seconds=9 --fps=30 --eye=640x360 \"" + dir + "/DXR_9_sbs.mp4\"");
	const std::vector<std::string> found = find_interrupted(dir);
	CHECK(found.size() == 1);
	if (!found.empty()) {
		run(program + " --recover=\"" + found[0] + "\" > \"" + g_dir + "/recover.txt\""); // one file, by the tool
		std::string said;
		CHECK(rec_read_all(g_dir + "/recover.txt", &said) && said.find("saved: ") != std::string::npos);
		const dxrmedia::Mp4Info info = probe(dir + "/DXR_9_sbs.mp4");
		CHECK(info.tracks.size() == 3);
		RecorderResult r;
		r.path = dir + "/DXR_9_sbs.mp4";
		r.duration_s = info.tracks.empty() ? 0 : (double)info.tracks[0].sampleCount / 30;
		std::printf("  the program died at 3.5 s: %.2f s are saved\n", r.duration_s);
		CHECK(r.duration_s >= 2.0 && r.duration_s <= 3.6);
		CHECK(r.path == dir + "/DXR_9_sbs.mp4" && files_in(dir) == 1);
		decodes(r.path);
		if (g_ffmpeg) {
			const double d = click_distance(sound_of(r.path), 0, std::floor(r.duration_s));
			CHECK(d >= 0 && d < 0.001);
		}
	}
}

static void
test_recover_careful()
{
	const std::string dir = folder("careful");
	// One that is being recorded right now is not "interrupted".
	Take t(dir + "/DXR_1_sbs.mp4", 2);
	t.before_picture = [&](Recorder &, size_t i) {
		if (i == 50) {
			CHECK(find_interrupted(dir).empty());
			CHECK(!recover(dir + "/DXR_1_sbs.recording.mp4").ok);
		}
	};
	good(t.record());

	// What cannot be completed stays, to the last byte.
	test_hooks().die_at_step = 2;
	Take u(dir + "/DXR_2_sbs.mp4", 2);
	RecorderResult r = u.record();
	test_hooks().die_at_step = 0;
	std::string whole;
	CHECK(rec_read_all(r.path, &whole) && whole.size() > (1u << 20));
	const size_t first = whole.find("moof");
	const std::string bad[] = {std::string(5000, 'x'), whole.substr(0, 700), whole.substr(0, first + 3000)};
	for (const std::string &b : bad) {
		const std::string p = dir + "/DXR_3_sbs.recording.mp4";
		CHECK(rec_write_all(p, b));
		CHECK(find_interrupted(dir).size() == 2);
		const RecorderResult q = recover(p);
		CHECK(!q.ok && !q.error.empty() && q.path == p);
		std::string after;
		CHECK(rec_read_all(p, &after) && after == b);
		rec_remove(p);
	}
	// The disk is full when it is completed: later, then.
	test_hooks().file_limit = 100000;
	RecorderResult q = recover(r.path);
	test_hooks().file_limit = 0;
	CHECK(!q.ok && rec_exists(r.path));
	// Without its sidecar: the clip, and a word about it.
	rec_remove(sidecar_of(r.path));
	q = recover(r.path);
	good(q);
	CHECK(q.frames == 60 && !q.warning.empty());
	decodes(q.path);
	// One that never got its first picture is nothing.
	CHECK(rec_write_all(dir + "/DXR_5_sbs.recording.mp4", ""));
	rec_write_all(dir + "/DXR_5_sbs.recording.xmp", "x");
	CHECK(find_interrupted(dir).empty() && files_in(dir) == 2);
}

static void
test_names()
{
	// A folder in another script.
	const std::string dir = folder("\xe5\x86\x99\xe7\x9c\x9f \xc3\xa9t\xc3\xa9");
	Take t(dir + "/DXR_1_sbs.mp4", 1);
	const RecorderResult r = t.record();
	good(r);
	CHECK(r.path == t.cfg.path && rec_exists(r.path) && files_in(dir) == 1);
	test_hooks().index_room = 1000;
	Take u(dir + "/DXR_2_sbs.mp4", 1);
	good(u.record());
	test_hooks().index_room = 0;
	CHECK(files_in(dir) == 2);
}

int
main(int argc, char **argv)
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	g_dir = "recorder-test";
	make_folder(g_dir);
	g_ffmpeg = std::getenv("DXRCAM_TEST_NO_FFMPEG") == nullptr;
	if (g_ffmpeg) {
		output_of("ffprobe -version");
		output_of("ffmpeg -version");
		if (g_fail) {
			return 1;
		}
	}
	static const struct
	{
		const char *name;
		void (*run)();
	} tests[] = {
	    {"clip", test_clip},
	    {"picture", test_picture},
	    {"sound", test_sound_in_step},
	    {"drift", test_drift},
	    {"no_sound", test_no_sound},
	    {"queue_full", test_queue_full},
	    {"stall", test_stall},
	    {"options", test_options},
	    {"disk_full", test_disk_full},
	    {"nothing", test_nothing},
	    {"refuses", test_refuses},
	    {"fallback", test_fallback},
	    {"long", test_long_clip},
	    {"crash", test_crash},
	    {"careful", test_recover_careful},
	    {"names", test_names},
	};
	for (const auto &t : tests) {
		if (argc < 2 || std::string(t.name).find(argv[1]) != std::string::npos) {
			const int before = g_fail;
			const double t0 = seconds_now();
			std::printf("%s\n", t.name);
			t.run();
			std::printf("  %s (%.1f s)\n", g_fail == before ? "ok" : "FAILED", seconds_now() - t0);
		}
	}
	return CHECK_DONE();
}
