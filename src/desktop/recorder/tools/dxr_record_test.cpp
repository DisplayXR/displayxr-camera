// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  dxr_record_test: records a synthetic clip with the recorder library,
 *         and says which encoder it used. Needs no camera, no microphone, no
 *         display.
 *
 * dxr_record_test --help lists what it does.
 */

#include "synth.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace dxrcam::desktop;

namespace {

const char kHelp[] =
    "dxr_record_test [options] <file>_sbs.mp4      records a synthetic clip\n"
    "  --seconds=5 --fps=60 --eye=1920x1080\n"
    "  --encoder=<name>        only this one, as --probe names it (hevc_nvenc, \"h264_mf (software)\")\n"
    "  --options=<a=b:c=d>     options of that encoder, on top of the recorder's own\n"
    "  --queue=<frames>        that may wait for the encoder (0 = chosen)\n"
    "  --half                  frames as a half side-by-side camera gives them: twice as many rows\n"
    "  --threads=<n>           that bring a frame to size and colours (0 = chosen)\n"
    "  --silent                no sound track\n"
    "  --fast                  as fast as the encoder goes, not in real time\n"
    "  --crash-after=<s>       the program dies after so many seconds, unsaved\n"
    "dxr_record_test --probe [--eye= --fps=]       which encoders work here\n"
    "dxr_record_test --recover=<folder or file>    completes interrupted recordings\n";

void
print(const RecorderResult &r)
{
	if (!r.ok) {
		std::printf("FAILED: %s\n%s%s\n", r.error.c_str(), r.path.empty() ? "" : "kept: ", r.path.c_str());
		return;
	}
	std::printf("saved: %s\n", r.path.c_str());
	std::printf("encoder: %s\ncodec: %s\n", r.encoder.empty() ? "-" : r.encoder.c_str(), r.codec.c_str());
	std::printf("frames: %llu in %.3f s, %llu dropped, %llu skipped\n", (unsigned long long)r.frames, r.duration_s,
	            (unsigned long long)r.frames_dropped, (unsigned long long)r.frames_skipped);
	std::printf("sound: %s (late %.3f s, gaps %.3f s, clock %+.0f ppm)\n", r.has_audio ? "yes" : "no", r.audio_start_s,
	            r.audio_gap_s, r.audio_drift_ppm);
	const RecorderTimings &t = r.timings;
	if (t.queue_limit > 0) {
		std::printf("ms, mean / max: size and colour %.1f / %.1f, encoder %.1f / %.1f, to the disk thread %.1f / %.1f, disk %.0f / %.0f\n",
		            t.prepare.mean_ms, t.prepare.max_ms, t.encode.mean_ms, t.encode.max_ms, t.hand_to_disk.mean_ms,
		            t.hand_to_disk.max_ms, t.disk.mean_ms, t.disk.max_ms);
		std::printf("ms of processor time a frame: size and colour %.1f (on %u threads), encoder %.1f\n", t.prepare_cpu_ms,
		            t.prepare_threads, t.encode_cpu_ms);
		std::printf("longest queue: %u of %u frames\n", t.queue_longest, t.queue_limit);
	}
	std::printf("fast start: %s\nsize: %llu bytes\n", r.fast_start ? "yes" : "no", (unsigned long long)r.file_bytes);
	if (!r.warning.empty()) {
		std::printf("note: %s\n", r.warning.c_str());
	}
}

} // namespace

int
main(int argc, char **argv)
{
	double seconds = 5, crash = -1;
	bool probe = false, silent = false, fast = false, half = false;
	std::string folder;
	RecorderConfig c;
	c.eye_width = 1920;
	c.eye_height = 1080;
	c.fps = 60;
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		const size_t eq = a.find('=');
		const std::string key = a.substr(0, eq), v = eq == std::string::npos ? "" : a.substr(eq + 1);
		if (key == "--seconds") {
			seconds = std::atof(v.c_str());
		} else if (key == "--fps") {
			c.fps = std::atof(v.c_str());
		} else if (key == "--eye") {
			if (std::sscanf(v.c_str(), "%ux%u", &c.eye_width, &c.eye_height) != 2) {
				return 2;
			}
		} else if (key == "--encoder") {
			c.encoder = v;
		} else if (key == "--options") {
			c.encoder_options = v;
		} else if (key == "--queue") {
			c.queue_frames = (uint32_t)std::atoi(v.c_str());
		} else if (key == "--help" || key == "-h") {
			std::printf("%s", kHelp);
			return 0;
		} else if (key == "--half") {
			half = true;
		} else if (key == "--threads") {
			c.prepare_threads = (uint32_t)std::atoi(v.c_str());
		} else if (key == "--silent") {
			silent = true;
		} else if (key == "--fast") {
			fast = true;
		} else if (key == "--crash-after") {
			crash = std::atof(v.c_str());
		} else if (key == "--probe") {
			probe = true;
		} else if (key == "--recover") {
			folder = v;
		} else if (a[0] != '-' && c.path.empty()) {
			c.path = a;
		} else {
			std::fprintf(stderr, "what is %s?\n%s", a.c_str(), kHelp);
			return 2;
		}
	}
	if (probe) {
		for (const EncoderInfo &e : probe_encoders(c.eye_width, c.eye_height, c.fps)) {
			std::printf("%-30s %s %s\n", e.name.c_str(), e.usable ? "works" : "no:", e.reason.c_str());
		}
		return 0;
	}
	if (!folder.empty()) {
		bool ok = true;
		const std::string end = ".recording.mp4";
		const bool file = folder.size() > end.size() && folder.compare(folder.size() - end.size(), end.size(), end) == 0;
		const std::vector<std::string> found = file ? std::vector<std::string>{folder} : find_interrupted(folder);
		if (found.empty()) {
			std::printf("nothing was interrupted there\n");
		}
		for (const std::string &p : found) {
			std::printf("interrupted: %s\n", p.c_str());
			const RecorderResult r = recover(p);
			print(r);
			ok = ok && r.ok;
		}
		return ok ? 0 : 1;
	}
	if (c.path.empty()) {
		std::fprintf(stderr, "%s", kHelp);
		return 2;
	}
	c.audio = !silent;
	c.stereo.facing = "external";
	c.stereo.cameraName = "Synthetic camera";
	Recorder rec;
	std::string why;
	const auto pressed = std::chrono::steady_clock::now();
	if (!rec.start(c, &why)) {
		std::printf("FAILED: %s\n", why.c_str());
		return 1;
	}
	while (rec.stats().state == RecorderState::Starting) {
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	std::printf("the encoder was ready after %.2f s\n",
	            std::chrono::duration<double>(std::chrono::steady_clock::now() - pressed).count());
	SynthPicture picture(c.eye_width, c.eye_height, half);
	const auto t0 = std::chrono::steady_clock::now();
	const int64_t epoch = 1000000000000LL; // any clock
	std::vector<float> pcm(480);
	int64_t block = 0;
	const int frames = (int)std::lround(seconds * c.fps);
	for (int i = 0; i < frames && !rec.finished(); i++) {
		const double t = i / c.fps;
		if (!fast) {
			std::this_thread::sleep_until(t0 + std::chrono::duration<double>(t));
		}
		for (; !silent && (double)block * 0.01 <= t; block++) {
			for (size_t k = 0; k < pcm.size(); k++) {
				pcm[k] = synth_sound((double)block * 0.01 + (double)k / 48000);
			}
			AudioChunk a;
			a.data = pcm.data();
			a.frames = pcm.size();
			a.channels = 1;
			a.format = SampleFormat::F32;
			a.timestamp_ns = epoch + block * 10000000;
			rec.push_audio(a);
		}
		VideoFrame f = picture.at(t, epoch + (int64_t)std::llround(t * 1e9));
		f.meta.convergenceValid = true;
		f.meta.convergence = 0.02f + 0.01f * (float)i / (float)frames;
		while (rec.push_video(f) == PushResult::Dropped && fast) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		if (crash >= 0 && t >= crash) {
			std::printf("dying now\n");
			std::fflush(stdout);
			std::_Exit(3);
		}
	}
	const RecorderResult r = rec.stop();
	print(r);
	return r.ok ? 0 : 1;
}
