// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The recorder's pure parts: colour, the sound's clock, parameter sets, and a
// recording cut off at every place.
#include "audio_align.h"
#include "check.h"
#include "color_convert.h"
#include "mp4_file.h"
#include "nal.h"
#include "rec_file.h"

#include "dxrmedia/video.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <random>

using namespace dxrcam::desktop;

// ------------------------------------------------------------------- colour

static void
encode(double r, double g, double b, double kr, double kb, bool full, double out[3])
{
	const double y = kr * r + (1 - kr - kb) * g + kb * b;
	const double u = (b - y) / (2 * (1 - kb)), v = (r - y) / (2 * (1 - kr));
	out[0] = full ? 255 * y : 16 + 219 * y;
	out[1] = 128 + (full ? 255 : 224) * u;
	out[2] = 128 + (full ? 255 : 224) * v;
}

static void
test_color()
{
	static const struct
	{
		ColorSpace s;
		double kr, kb;
		bool full;
	} from[] = {
	    {ColorSpace::Bt601Full, 0.299, 0.114, true},
	    {ColorSpace::Bt601Limited, 0.299, 0.114, false},
	    {ColorSpace::Bt709Full, 0.2126, 0.0722, true},
	    {ColorSpace::Bt709Limited, 0.2126, 0.0722, false},
	};
	double worst = 0;
	for (const auto &f : from) {
		for (int i = 0; i < 125; i++) {
			const double r = (i % 5) / 4.0, g = (i / 5 % 5) / 4.0, b = (i / 25) / 4.0;
			double in[3], want[3];
			encode(r, g, b, f.kr, f.kb, f.full, in);
			encode(r, g, b, 0.2126, 0.0722, false, want);
			uint8_t y[4], uv[2], oy[4], ouv[2];
			std::fill(y, y + 4, (uint8_t)std::min(255.0, std::round(in[0])));
			uv[0] = (uint8_t)std::min(255.0, std::round(in[1]));
			uv[1] = (uint8_t)std::min(255.0, std::round(in[2]));
			to_bt709_limited(f.s, y, 2, uv, 2, oy, 2, ouv, 2, 2, 2);
			for (const uint8_t v : oy) {
				worst = std::max(worst, std::fabs(v - want[0]));
			}
			worst = std::max({worst, std::fabs(ouv[0] - want[1]), std::fabs(ouv[1] - want[2])});
		}
	}
	std::printf("colour: at most %.2f off\n", worst);
	CHECK(worst <= 1.6); // the rounding of the input, then of the output
}

static void
test_color_fast()
{
	// Every byte as the plain sums have it: all spaces, odd widths and pitches.
	std::mt19937 rng(7);
	for (const ColorSpace from :
	     {ColorSpace::Bt601Full, ColorSpace::Bt601Limited, ColorSpace::Bt709Full, ColorSpace::Bt709Limited}) {
		for (const uint32_t w : {2u, 14u, 16u, 18u, 34u, 642u}) {
			const uint32_t h = 64, pitch = w + 5;
			std::vector<uint8_t> y(pitch * h), uv(pitch * h / 2), a(pitch * h, 9), b(a), c(uv.size(), 9), d(c);
			for (uint8_t &v : y) {
				v = (uint8_t)rng();
			}
			for (uint8_t &v : uv) {
				v = rng() % 8 == 0 ? (rng() % 2 ? 255 : 0) : (uint8_t)rng();
			}
			to_bt709_limited(from, y.data(), pitch, uv.data(), pitch, a.data(), pitch, c.data(), pitch, w, h);
			to_bt709_limited_plain(from, y.data(), pitch, uv.data(), pitch, b.data(), pitch, d.data(), pitch, w, h);
			CHECK(a == b && c == d);
		}
	}
	const uint32_t w = 3840, h = 1080;
	std::vector<uint8_t> y(w * h, 100), uv(w * h / 2, 90), oy(y), ouv(uv);
	for (const bool fast : {true, false}) {
		const auto t0 = std::chrono::steady_clock::now();
		for (int i = 0; i < 20; i++) {
			(fast ? to_bt709_limited : to_bt709_limited_plain)(ColorSpace::Bt601Full, y.data(), w, uv.data(), w, oy.data(), w,
			                                                   ouv.data(), w, w, h);
		}
		std::printf("colour, %s: %.2f ms a frame\n", fast ? "fast" : "plain",
		            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 50);
	}
}

// -------------------------------------------------------------------- sound

struct Device
{
	uint32_t rate = 48000;
	double ppm = 0;    //!< its crystal
	double jitter = 0; //!< seconds, of the capture times it reports
};

// Clicks at every whole second of real time, as a device hears them.
static float
click(double t)
{
	const double p = t - std::floor(t + 1e-9);
	return t >= -1e-9 && p < 0.005 ? (float)(0.8 * std::cos(6.283185307179586 * 1000 * p)) : 0.0f;
}

static std::vector<float>
play(const Device &d, double from, double to, const std::function<bool(double)> &lost, AudioAlign *a, double total)
{
	std::mt19937 rng(1);
	std::uniform_real_distribution<double> noise(-d.jitter, d.jitter);
	const double rate = d.rate * (1 + d.ppm * 1e-6); // what it really does
	const size_t n = d.rate / 100;
	std::vector<float> pcm(n * 2), out, block;
	const int64_t epoch = 5000000000LL;
	bool begun = false;
	for (uint64_t at = 0;; at += n) {
		const double t = from + (double)at / rate;
		if (t >= to) {
			break;
		}
		if (!begun && t > 0.2) { // the first picture arrives a little late
			a->begin(epoch);
			begun = true;
		}
		for (size_t i = 0; i < n; i++) {
			pcm[2 * i] = pcm[2 * i + 1] = click(from + (double)(at + i) / rate);
		}
		if (!lost || !lost(t)) {
			a->push(pcm.data(), n, d.rate, epoch + (int64_t)std::llround((t + noise(rng)) * 1e9));
		}
		block.resize(a->ready() * 2);
		a->take(block.data(), block.size() / 2);
		out.insert(out.end(), block.begin(), block.end());
	}
	if (!begun) {
		a->begin(epoch);
	}
	a->finish((uint64_t)std::llround(total * 48000));
	block.resize(a->ready() * 2);
	a->take(block.data(), block.size() / 2);
	out.insert(out.end(), block.begin(), block.end());
	return out;
}

// The largest distance of a click from its second, for those in [from, to). *count: how many.
static double
clicks_off(const std::vector<float> &s, double from, double to, int *count)
{
	double worst = 0;
	*count = 0;
	for (int k = (int)std::ceil(from); k < to; k++) {
		const int64_t mid = (int64_t)k * 48000;
		int64_t found = INT64_MAX;
		for (int64_t i = std::max<int64_t>(0, mid - 12000); i < mid + 12000 && i < (int64_t)s.size() / 2; i++) {
			if (std::fabs(s[(size_t)i * 2]) > 0.4f) {
				found = i;
				break;
			}
		}
		if (found != INT64_MAX) {
			(*count)++;
			worst = std::max(worst, std::fabs((double)(found - mid)) / 48000);
		}
	}
	return worst;
}

static void
test_sound()
{
	int n;
	{
		AudioAlign a;
		const std::vector<float> s = play({}, 0, 10, nullptr, &a, 10);
		CHECK(s.size() == 960000);
		CHECK(clicks_off(s, 0, 10, &n) < 0.0001 && n == 10);
		CHECK_NEAR(a.drift_ppm(), 0, 0.5);
		CHECK_NEAR(a.start_silence_s(), 0, 1e-6);
	}
	{
		// Ten minutes of a device that runs 300 ppm fast with 4 ms of jitter: left
		// alone, the sound would be 180 ms off at the end.
		AudioAlign a;
		Device d;
		d.ppm = 300;
		d.jitter = 0.004;
		const std::vector<float> s = play(d, 0, 600, nullptr, &a, 600);
		const double off = clicks_off(s, 10, 600, &n);
		std::printf("drift: %.2f ms off at most in ten minutes, %d clicks, measured %.1f ppm\n", off * 1e3, n, a.drift_ppm());
		CHECK(n == 590 && off < 0.004);
		CHECK_NEAR(a.drift_ppm(), 300, 3);
	}
	{
		AudioAlign a;
		const std::vector<float> s = play({}, 2.5, 8, nullptr, &a, 8); // it starts late
		CHECK(clicks_off(s, 0, 8, &n) < 0.0003 && n == 5);
		CHECK_NEAR(a.start_silence_s(), 2.5, 0.001);
		CHECK_NEAR(a.gap_silence_s(), 0, 1e-6);
	}
	{
		AudioAlign a;
		const std::vector<float> s = play({}, -3, 5, nullptr, &a, 5); // it runs before the first picture
		CHECK(clicks_off(s, 0, 5, &n) < 0.0003 && n == 5);
		CHECK_NEAR(a.start_silence_s(), 0, 0.001);
	}
	for (const double hole : {0.1, 1.3}) {
		AudioAlign a;
		const std::vector<float> s = play({}, 0, 12, [&](double t) { return t > 3.2 && t < 3.2 + hole; }, &a, 12);
		const double off = clicks_off(s, 5, 12, &n);
		CHECK(off < 0.0005 && n == 7);
		CHECK_NEAR(a.gap_silence_s(), hole, 0.02);
	}
	{
		// The device's times step back (its driver caught up): no second copy of the sound.
		AudioAlign a;
		std::vector<float> pcm(960), out;
		a.begin(0);
		for (int i = 0; i < 1000; i++) {
			a.push(pcm.data(), 480, 48000, i * 10000000LL - (i >= 500 ? 400000000LL : 0));
		}
		a.finish(48000 * 20);
		CHECK(a.ready() == 48000 * 20);
		CHECK_NEAR(a.gap_silence_s(), 0, 0.001);
	}
	for (const uint32_t rate : {16000u, 44100u, 96000u}) {
		AudioAlign a;
		Device d;
		d.rate = rate;
		const std::vector<float> s = play(d, 0, 6, nullptr, &a, 6);
		CHECK(clicks_off(s, 0, 6, &n) < 0.0003 && n == 6);
	}
	{
		// A tone comes through clean.
		AudioAlign a;
		std::vector<float> pcm(960), out(96000 * 2);
		a.begin(0);
		for (int i = 0; i < 300; i++) {
			for (int k = 0; k < 480; k++) {
				pcm[(size_t)k * 2] = pcm[(size_t)k * 2 + 1] = (float)(0.5 * std::sin(6.283185307179586 * 9000 * (i * 480 + k) / 48000));
			}
			a.push(pcm.data(), 480, 48000, i * 10000000LL);
		}
		a.take(out.data(), 96000);
		double err = 0;
		for (size_t i = 1000; i < 95000; i++) {
			err = std::max(err, std::fabs(out[i * 2] - 0.5 * std::sin(6.283185307179586 * 9000 * (double)i / 48000)));
		}
		CHECK(err < 0.002);
	}
	{
		AudioAlign a; // nothing ever comes
		a.begin(0);
		a.finish(48000);
		CHECK(!a.any_sound());
	}
}

// ---------------------------------------------------------------- the stream

static const uint8_t kHevcSets[] = {
    0, 0, 0, 1, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x03, 0x00, 0x99, 0x95, 0x98, 0x09,                                                             // VPS
    0, 0, 0, 1, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
    0x99, 0xa0, 0x01, 0xe0, 0x20, 0x02, 0x1c, 0x59, 0x65, 0x66, 0x92, 0x4c, 0xaf, 0x01, 0x68, 0x08, 0x00, // SPS
    0, 0, 1, 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40};                                                   // PPS

static void
test_nal()
{
	std::vector<std::vector<uint8_t>> sets;
	collect_parameter_sets(Codec::Hevc, kHevcSets, sizeof(kHevcSets), &sets);
	CHECK(sets.size() == 3);
	collect_parameter_sets(Codec::Hevc, kHevcSets, sizeof(kHevcSets), &sets);
	CHECK(sets.size() == 3);
	const std::vector<uint8_t> c = decoder_config(Codec::Hevc, sets);
	CHECK(c.size() > 23 && c[0] == 1 && c[1] == 0x01 && c[2] == 0x60 && c[12] == 0x99); // Main, level 5.1
	CHECK(c[16] == 0xFD && c[17] == 0xF8 && c[18] == 0xF8); // 4:2:0, 8 bits
	sets.pop_back();
	CHECK(decoder_config(Codec::Hevc, sets).empty());

	// Parameter sets and delimiters leave the sample; what stays gets its length.
	std::vector<uint8_t> au = {0, 0, 0, 1, 0x46, 0x01, 0x50};
	au.insert(au.end(), kHevcSets, kHevcSets + sizeof(kHevcSets));
	const std::vector<uint8_t> slice = {0, 0, 1, 0x26, 0x01, 0xAF, 0x00, 0x00, 0x03, 0x01};
	au.insert(au.end(), slice.begin(), slice.end());
	const std::vector<uint8_t> s = to_sample(Codec::Hevc, au.data(), au.size());
	const std::vector<uint8_t> want = {0, 0, 0, 7, 0x26, 0x01, 0xAF, 0x00, 0x00, 0x03, 0x01};
	CHECK(s == want);
	CHECK(sample_is_whole(s.data(), s.size()));
	CHECK(!sample_is_whole(s.data(), s.size() - 1));
	const std::vector<uint8_t> hole(100, 0);
	CHECK(!sample_is_whole(hole.data(), hole.size()));
}

// ------------------------------------------------------------ the recording

static std::vector<uint8_t>
fake_recording(int parts, bool audio, uint32_t room, std::vector<size_t> *ends)
{
	Mp4Setup setup;
	setup.width = 64;
	setup.height = 16;
	setup.video_config = {1, 2, 3};
	setup.audio = audio;
	setup.audio_config = {0x11, 0x90};
	setup.audio_priming = 1024;
	setup.audio_bitrate = 192000;
	setup.room = room;
	std::vector<uint8_t> file = mp4_header(setup);
	Mp4Fragmenter fr;
	for (int i = 0; i < parts; i++) {
		Mp4Fragment f;
		for (int k = 0; k < 3; k++) {
			Mp4Sample v;
			v.data = {0, 0, 0, 2, (uint8_t)(1 + i), (uint8_t)(1 + k)};
			v.duration = 30000 + (uint32_t)k;
			v.key = k == 0;
			f.tracks[kVideoTrack].push_back(v);
			dxrmedia::FrameMeta m;
			m.convergenceValid = true;
			m.convergence = (float)(i * 3 + k);
			const auto d = dxrmedia::encode_frame_meta(m);
			v.data.assign(d.begin(), d.end());
			v.key = true;
			f.tracks[kMetaTrack].push_back(v);
		}
		for (int k = 0; k < 47 && audio; k++) {
			Mp4Sample a;
			a.data = {9, (uint8_t)k};
			a.duration = 1024;
			f.tracks[kAudioTrack].push_back(a);
		}
		const std::vector<uint8_t> d = fr.fragment(f);
		file.insert(file.end(), d.begin(), d.end());
		ends->push_back(file.size());
	}
	return file;
}

static void
test_cut_anywhere()
{
	const std::string path = "cut.recording.mp4";
	std::vector<size_t> ends;
	const uint32_t room = 4096;
	const std::vector<uint8_t> whole = fake_recording(4, true, room, &ends);
	int complete = 0, refused = 0;
	// Every byte around the ends of the fragments, steps of 13 elsewhere.
	const auto near_end = [&](size_t at) {
		return std::any_of(ends.begin(), ends.end(), [&](size_t e) { return at + 20 > e && at < e + 20; });
	};
	for (size_t cut = 0; cut <= whole.size(); cut += near_end(cut) || near_end(cut + 13) ? 1 : 13) {
		rec_remove(path);
		RecFile f;
		std::string why;
		CHECK(f.create(path, &why));
		f.write_at(0, whole.data(), cut, &why);
		const size_t parts = (size_t)std::count_if(ends.begin(), ends.end(), [&](size_t e) { return e <= cut; });
		Mp4Recording r;
		const bool ok = mp4_read_recording(f, true, &r, &why);
		CHECK(ok == (parts > 0));
		if (!ok) {
			refused++;
			continue;
		}
		CHECK(r.tracks[kVideoTrack].sizes.size() == parts * 3 && r.end == ends[parts - 1]);
		CHECK(r.convergences.size() == parts * 3);
		bool front = false;
		CHECK(mp4_complete(&f, r, "<x/>", &front, &why));
		CHECK(front);
		f.close();
		dxrmedia::Mp4Info info;
		CHECK(dxrmedia::mp4_probe(path, info, &why));
		const std::vector<std::string> order = {"ftyp", "free", "moov", "uuid", "free", "mdat"};
		CHECK(info.topLevel == order && info.xmpPacket == "<x/>");
		CHECK(info.tracks.size() == 3 && info.metadataTrack == 2);
		std::vector<std::vector<uint8_t>> s;
		CHECK(dxrmedia::mp4_read_samples(path, 1, 100, s, &why) && s.size() == parts * 3);
		for (size_t i = 0; i < s.size(); i++) {
			const std::vector<uint8_t> want = {0, 0, 0, 2, (uint8_t)(1 + i / 3), (uint8_t)(1 + i % 3)};
			CHECK(s[i] == want);
		}
		complete++;
		if (g_fail > 5) {
			return;
		}
	}
	std::printf("cut off at %d places: %d completed, %d had no picture yet\n", complete + refused, complete, refused);

	// Without room in front the index goes to the end.
	rec_remove(path);
	ends.clear();
	const std::vector<uint8_t> tight = fake_recording(4, false, 64, &ends);
	RecFile f;
	std::string why;
	CHECK(f.create(path, &why) && f.write_at(0, tight.data(), tight.size(), &why));
	Mp4Recording r;
	bool front = true;
	CHECK(mp4_read_recording(f, true, &r, &why) && mp4_complete(&f, r, "<x/>", &front, &why) && !front);
	CHECK(mp4_read_recording(f, true, &r, &why) && r.complete);
	f.close();
	dxrmedia::Mp4Info info;
	const std::vector<std::string> order = {"ftyp", "free", "mdat", "moov", "uuid"};
	CHECK(dxrmedia::mp4_probe(path, info, &why) && info.topLevel == order && info.tracks.size() == 2);

	// After a power cut the last fragment may be a hole: its pictures are not taken.
	rec_remove(path);
	std::vector<uint8_t> hole = whole;
	std::fill(hole.end() - 94 - 96 - 18, hole.end(), (uint8_t)0);
	CHECK(f.create(path, &why) && f.write_at(0, hole.data(), hole.size(), &why));
	CHECK(mp4_read_recording(f, true, &r, &why) && r.tracks[kVideoTrack].sizes.size() == 9);
	f.close();
	rec_remove(path);
}

int
main()
{
	test_color();
	test_color_fast();
	test_sound();
	test_nal();
	test_cut_anywhere();
	return CHECK_DONE();
}
