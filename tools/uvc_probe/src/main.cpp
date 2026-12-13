// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// uvc_probe: what can this computer control on a USB camera? Read-only unless
// 'set' or 'still' is typed.
#include "platform.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#ifdef _WIN32
#include <io.h>
#define isatty _isatty
#define fileno _fileno
#else
#include <unistd.h>
#endif

namespace uvcprobe {

std::atomic<bool> gStop{false};

double
nowSeconds()
{
	using namespace std::chrono;
	return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void
sleepMs(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void
holdForUser(double seconds)
{
	// A static flag: the reader thread may outlive this function.
	static std::atomic<bool> enter{false};
	bool tty = isatty(fileno(stdin)) != 0;
	if (seconds <= 0 && !tty) {
		seconds = 5;
	}
	if (seconds > 0) {
		printf("holding for %.0f s\n", seconds);
	} else {
		printf("press Enter to finish\n");
		std::thread([] {
			getchar();
			enter = true;
		}).detach();
	}
	fflush(stdout);
	double end = nowSeconds() + seconds;
	while (!gStop && !enter && (seconds <= 0 || nowSeconds() < end)) {
		sleepMs(50);
	}
}

} // namespace uvcprobe

using namespace uvcprobe;

static void
usage()
{
	printf("uvc_probe <command> [options]\n"
	       "\n"
	       "  list                         USB devices and cameras (opens nothing)\n"
	       "  describe                     decoded USB descriptors and a plain summary\n"
	       "  controls                     current/min/max/step/default of each control (read-only)\n"
	       "  set <control> <value> ...    change controls, then restore the old values\n"
	       "  stream                       measure the video stream and save 3 frames\n"
	       "  listen                       print events while somebody presses the camera's buttons\n"
	       "  still                        Windows only: fire the standard still-image trigger once\n"
	       "\n"
	       "  --device VID:PID             hex, default 0733:011a\n"
	       "  --name TEXT                  pick by part of the name instead\n"
	       "  --location ID                pick one of several identical devices (from 'list')\n"
	       "  --seconds N                  stream 10, listen 30; set: hold time instead of Enter\n"
	       "  --out DIR                    stream, still: where files go\n"
	       "  --width W --height H --fps F stream: pick a mode (default: largest, then fastest)\n"
	       "  --audio                      stream: also measure the camera's microphones (levels only)\n"
	       "  --raw                        describe: add a hex dump\n"
	       "  --from-file FILE             describe: decode a saved hex dump instead of a device\n"
	       "  --input FILE                 stream: play a .mjpeg file (macOS: also .mov) instead of a camera\n"
	       "  --keep                       set: do not restore\n"
	       "  --xu-read                    controls: also read extension unit values (never writes)\n"
	       "  --no-stream                  listen, Windows: do not start the video\n"
	       "\n"
	       "Cameras whose name contains Track, IR, infrared or depth are listed but never opened.\n");
}

static bool
parseArgs(int argc, char **argv, Options &o, std::string &err)
{
	if (argc < 2) {
		err = "no command";
		return false;
	}
	o.command = argv[1];
	std::vector<std::string> words;
	for (int i = 2; i < argc; i++) {
		std::string a = argv[i];
		auto next = [&](std::string &v) {
			if (i + 1 >= argc) {
				err = a + " needs a value";
				return false;
			}
			v = argv[++i];
			return true;
		};
		auto number = [&](double &v, double max) {
			std::string s;
			if (!next(s)) {
				return false;
			}
			char *end = nullptr;
			v = strtod(s.c_str(), &end);
			if (s.empty() || *end || !(v > 0) || v > max) {
				err = a + ": bad number '" + s + "'";
				return false;
			}
			return true;
		};
		std::string v;
		double n = 0;
		if (a == "--device") {
			unsigned x = 0, y = 0;
			char extra = 0;
			if (!next(v)) {
				return false;
			}
			if (sscanf(v.c_str(), "%4x:%4x%c", &x, &y, &extra) != 2) {
				err = "--device wants hex VID:PID, for example 0733:011a";
				return false;
			}
			o.vid = int(x);
			o.pid = int(y);
		} else if (a == "--name") {
			if (!next(o.name)) {
				return false;
			}
		} else if (a == "--location") {
			if (!next(o.location)) {
				return false;
			}
		} else if (a == "--out") {
			if (!next(o.out)) {
				return false;
			}
		} else if (a == "--input") {
			if (!next(o.input)) {
				return false;
			}
		} else if (a == "--from-file") {
			if (!next(o.fromFile)) {
				return false;
			}
		} else if (a == "--seconds") {
			if (!number(o.seconds, 3600)) {
				return false;
			}
		} else if (a == "--fps") {
			if (!number(o.fps, 1000)) {
				return false;
			}
		} else if (a == "--width" || a == "--height") {
			if (!number(n, 65535)) {
				return false;
			}
			(a == "--width" ? o.width : o.height) = int(n);
		} else if (a == "--raw") {
			o.raw = true;
		} else if (a == "--keep") {
			o.keep = true;
		} else if (a == "--audio") {
			o.audio = true;
		} else if (a == "--xu-read") {
			o.xuRead = true;
		} else if (a == "--no-stream") {
			o.noStream = true;
		} else if (a.rfind("--", 0) == 0) {
			err = "unknown option " + a;
			return false;
		} else {
			words.push_back(a);
		}
	}
	if (o.command == "set") {
		if (words.empty() || words.size() % 2) {
			err = "set wants <control> <value> pairs";
			return false;
		}
		for (size_t i = 0; i < words.size(); i += 2) {
			o.sets.push_back({words[i], words[i + 1]});
		}
	} else if (!words.empty()) {
		err = "unexpected '" + words[0] + "'";
		return false;
	}
	return true;
}

static std::string
lower(std::string s)
{
	for (char &c : s) {
		c = char(tolower((unsigned char)c));
	}
	return s;
}

static void
fillRefusals(std::vector<Device> &v)
{
	for (Device &d : v) {
		if (d.refusal.empty()) {
			d.refusal = refusalReason(d.vid, d.pid, d.names);
		}
	}
}

static int
pickDevice(const Options &o, Device &out)
{
	std::vector<Device> all = listDevices(), hit;
	fillRefusals(all);
	for (const Device &d : all) {
		bool m = d.vid == o.vid && d.pid == o.pid;
		if (!o.name.empty()) {
			m = false;
			for (const std::string &n : d.names) {
				m = m || lower(n).find(lower(o.name)) != std::string::npos;
			}
		}
		if (m && (o.location.empty() || o.location == d.location)) {
			hit.push_back(d);
		}
	}
	if (hit.empty()) {
		char id[16];
		snprintf(id, sizeof id, "%04x:%04x", o.vid, o.pid);
		fprintf(stderr, "No USB device matches %s. Run 'uvc_probe list'.\n",
		        o.name.empty() ? id : ("\"" + o.name + "\"").c_str());
		return 2;
	}
	for (const Device &d : hit) {
		if (!d.refusal.empty()) {
			fprintf(stderr, "REFUSED: %04x:%04x %s: %s. This tool does not open eye-tracking, infrared or depth cameras.\n",
			        d.vid, d.pid, d.name().c_str(), d.refusal.c_str());
			return 3;
		}
	}
	if (hit.size() > 1) {
		fprintf(stderr, "Several devices match; pick one with --location:\n");
		for (const Device &d : hit) {
			fprintf(stderr, "  %04x:%04x  --location %s  %s\n", d.vid, d.pid, d.location.c_str(), d.name().c_str());
		}
		return 2;
	}
	out = hit[0];
	return 0;
}

static void
printDescription(const Decoded &dec)
{
	for (const std::string &l : dec.lines) {
		printf("%s\n", l.c_str());
	}
	for (const std::string &w : dec.warnings) {
		printf("WARNING: %s\n", w.c_str());
	}
	const char *titles[] = {"(a) Can the computer control it?", "(b) Can the computer fire the camera's own shutter?",
	                        "(c) Can the computer see the camera's button?"};
	printf("\n=== SUMMARY (what the descriptors claim; not yet tried) ===\n");
	char g = 0;
	for (const Answer &a : summarize(dec)) {
		if (a.group != g) {
			g = a.group;
			printf("%s\n", titles[g - 'a']);
		}
		printf("  %-32s %-8s %s\n", a.what.c_str(), verdictName(a.verdict), a.because.c_str());
	}
}

static int
describeFile(const Options &o)
{
	Bytes text, device;
	std::vector<Bytes> configs;
	std::string err;
	if (!readFile(o.fromFile, text)) {
		fprintf(stderr, "cannot read %s\n", o.fromFile.c_str());
		return 2;
	}
	if (!parseDump(std::string(text.begin(), text.end()), device, configs, err)) {
		fprintf(stderr, "%s: %s\n", o.fromFile.c_str(), err.c_str());
		return 2;
	}
	printf("Decoding a saved dump, not a device: %s\n", o.fromFile.c_str());
	printDescription(decodeDescriptors(device, configs));
	if (o.raw) {
		printf("\n%s", formatDump(device, configs).c_str());
	}
	return 0;
}

static int
streamFile(const Options &o)
{
	int rc = runMovieFile(o);
	if (rc >= 0) {
		return rc;
	}
	Bytes b;
	if (!readFile(o.input, b)) {
		fprintf(stderr, "cannot read %s\n", o.input.c_str());
		return 2;
	}
	std::vector<Bytes> frames = splitMjpeg(b);
	if (frames.empty()) {
		fprintf(stderr, "%s holds no JPEG frames\n", o.input.c_str());
		return 2;
	}
	double fps = o.fps > 0 ? o.fps : 30;
	Recorder rec(double(frames.size()) / fps, o.out);
	rec.source = "file " + o.input;
	rec.negotiated = "none (file, times invented at " + std::to_string(int(fps)) + " fps)";
	for (size_t i = 0; i < frames.size(); i++) {
		rec.jpeg(frames[i].data(), frames[i].size(), double(i) / fps);
	}
	return rec.finish(nullptr);
}

static int
list()
{
	std::vector<Device> all = listDevices();
	fillRefusals(all);
	printf("USB devices (nothing was opened):\n");
	for (const Device &d : all) {
		printf("  %04x:%04x  %-7s %-10s location %-12s %s", d.vid, d.pid, d.video ? "video" : "", d.speed.c_str(),
		       d.location.c_str(), d.name().c_str());
		for (size_t i = 1; i < d.names.size(); i++) {
			printf("%s%s", i == 1 ? "  [also: " : ", ", d.names[i].c_str());
		}
		printf("%s%s\n", d.names.size() > 1 ? "]" : "", d.refusal.empty() ? "" : "  REFUSED for every other command");
	}
	if (all.empty()) {
		printf("  none found\n");
	}
	listExtra();
	return 0;
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	Options o;
	std::string err;
	if (argc < 2 || !strcmp(argv[1], "help") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
		usage();
		return argc < 2 ? 2 : 0;
	}
	if (!parseArgs(argc, argv, o, err)) {
		fprintf(stderr, "%s\n", err.c_str());
		return 2;
	}
	signal(SIGINT, [](int) { gStop = true; });
	signal(SIGTERM, [](int) { gStop = true; });

	const std::string &c = o.command;
	if (c == "list") {
		return list();
	}
	if (c == "describe" && !o.fromFile.empty()) {
		return describeFile(o);
	}
	if (c == "stream" && !o.input.empty()) {
		return streamFile(o);
	}
	if (c != "describe" && c != "controls" && c != "set" && c != "stream" && c != "listen" && c != "still") {
		fprintf(stderr, "unknown command '%s'; try 'uvc_probe help'\n", c.c_str());
		return 2;
	}
	Device d;
	if (int rc = pickDevice(o, d)) {
		return rc;
	}
	printf("%04x:%04x %s, %s, location %s\n", d.vid, d.pid, d.name().c_str(), d.speed.c_str(), d.location.c_str());
	if (c == "stream") {
		return runStream(d, o);
	}
	Bytes device;
	std::vector<Bytes> configs;
	std::vector<std::string> notes;
	bool ok = readDescriptors(d, device, configs, notes);
	for (const std::string &n : notes) {
		printf("note: %s\n", n.c_str());
	}
	if (!ok) {
		fprintf(stderr, "could not read the USB descriptors\n");
		if (c == "describe") {
			return 4;
		}
	}
	Decoded dec = decodeDescriptors(device, configs);
	if (c == "describe") {
		printDescription(dec);
		if (o.raw) {
			printf("\n%s", formatDump(device, configs).c_str());
		}
		return 0;
	}
	return c == "controls" ? runControls(d, dec, o)
	       : c == "set"    ? runSet(d, dec, o)
	       : c == "listen" ? runListen(d, dec, o)
	                       : runStill(d, dec, o);
}
