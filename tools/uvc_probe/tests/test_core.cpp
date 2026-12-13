// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
#include "controls.h"
#include "media.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <random>

using namespace uvcprobe;

static int gFailed = 0, gChecks = 0;
#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		gChecks++;                                                                                                     \
		if (!(x)) {                                                                                                    \
			gFailed++;                                                                                                 \
			fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #x);                                             \
		}                                                                                                              \
	} while (0)

static Bytes gDev;
static std::vector<Bytes> gCfg;

static bool
hasLine(const Decoded &d, const char *s)
{
	for (const std::string &l : d.lines) {
		if (l.find(s) != std::string::npos) {
			return true;
		}
	}
	return false;
}

static Answer
answer(const Decoded &d, const char *what)
{
	for (const Answer &a : summarize(d)) {
		if (a.what == what) {
			return a;
		}
	}
	return {'?', "missing", Verdict::Unknown, "missing"};
}

//! Offset of the first descriptor (type, subtype) in @p b.
static size_t
find(const Bytes &b, uint8_t type, int sub)
{
	for (size_t o = 0; o + 2 < b.size() && b[o] >= 2; o += b[o]) {
		if (b[o + 1] == type && (sub < 0 || b[o + 2] == sub)) {
			return o;
		}
	}
	CHECK(!"descriptor not in fixture");
	return 0;
}

static void
testWellFormed()
{
	Decoded d = decodeDescriptors(gDev, gCfg);
	CHECK(d.warnings.empty());
	for (const std::string &w : d.warnings) {
		fprintf(stderr, "  %s\n", w.c_str());
	}
	CHECK(hasLine(d, "id 1209:0001"));
	CHECK(d.units.size() == 3);
	CHECK(hasLine(d, "auto-exposure mode, exposure time (abs), focus (abs), focus auto"));
	CHECK(hasLine(d, "brightness, white balance temperature, gain, white balance temperature auto"));
	CHECK(hasLine(d, "{a3a2a1a0-a5a4-a7a6-a8a9-aaabacadaeaf}, 3 control(s)"));
	CHECK(d.frames.size() == 1);
	CHECK(d.frames[0].width == 3840 && d.frames[0].height == 2160 && d.frames[0].format == "MJPEG");
	CHECK((d.frames[0].intervals == std::vector<uint32_t>{166666, 333333}));
	CHECK(d.stills.size() == 2 && d.stills[1].width == 7680);
	CHECK(d.statusEndpoint() && d.statusEndpoint()->address == 0x81);
	CHECK(hasLine(d, "still capture method 2"));
	CHECK(hasLine(d, "Audio format: 2 channel(s), 16 bits, rates 48000 Hz"));
	CHECK(answer(d, "exposure").verdict == Verdict::Yes);
	CHECK(answer(d, "gain").verdict == Verdict::Yes);
	CHECK(answer(d, "focus").verdict == Verdict::Yes);
	CHECK(answer(d, "white balance").verdict == Verdict::Yes);
	CHECK(answer(d, "zoom").verdict == Verdict::No);
	CHECK(answer(d, "USB video class still capture").verdict == Verdict::Yes);
	CHECK(answer(d, "USB video class still capture").because.find("LARGER") != std::string::npos);
	CHECK(answer(d, "vendor extension unit").verdict == Verdict::Unknown);
	CHECK(answer(d, "HID").verdict == Verdict::No);
	CHECK(answer(d, "button through the video class").verdict == Verdict::Yes);
}

static void
testVariants()
{
	size_t vsh = find(gCfg[0], 0x24, 1);
	// The second 0x24/1 is the streaming header: search after the streaming interface.
	for (size_t o = 0, seen = 0; o < gCfg[0].size(); o += gCfg[0][o]) {
		if (gCfg[0][o + 1] == 4 && gCfg[0][o + 6] == 2 && !seen) {
			vsh = o + gCfg[0][o];
			seen = 1;
		}
	}
	struct {
		uint8_t method;
		Verdict want;
	} methods[] = {{0, Verdict::No}, {1, Verdict::No}, {2, Verdict::Yes}, {3, Verdict::Yes}, {9, Verdict::Unknown}};
	for (auto &m : methods) {
		std::vector<Bytes> c = gCfg;
		c[0][vsh + 9] = m.method;
		CHECK(answer(decodeDescriptors(gDev, c), "USB video class still capture").verdict == m.want);
	}
	std::vector<Bytes> c = gCfg;
	c[0][vsh + 10] = 0; // no hardware trigger
	CHECK(answer(decodeDescriptors(gDev, c), "button through the video class").verdict == Verdict::No);
	c = gCfg;
	c[0][find(c[0], 5, -1) + 3] = 2; // the status endpoint becomes bulk
	CHECK(answer(decodeDescriptors(gDev, c), "button through the video class").verdict == Verdict::Unknown);
	// Continuous frame intervals: type 0 = min, max, step.
	c = gCfg;
	Bytes f = {38, 0x24, 5, 1, 0, 0x80, 2, 0xe0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15, 0x16, 5, 0, 0};
	for (uint32_t v : {166666u, 1000000u, 1u}) {
		for (int i = 0; i < 4; i++) {
			f.push_back(uint8_t(v >> (8 * i)));
		}
	}
	Bytes vs = {9, 2, 9 + 9 + 38, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 0, 0x0e, 2, 0, 0};
	vs.insert(vs.end(), f.begin(), f.end());
	Decoded d = decodeDescriptors(gDev, {vs});
	CHECK(d.warnings.empty());
	CHECK(d.frames.size() == 1 && d.frames[0].continuous && d.frames[0].intervals.size() == 3);
	CHECK(d.frames[0].width == 640 && d.frames[0].height == 480);
}

static void
testMalformed()
{
	// Nothing at all.
	Decoded d = decodeDescriptors({}, {});
	CHECK(d.warnings.size() == 2);
	for (const Answer &a : summarize(d)) {
		CHECK(a.verdict == Verdict::Unknown); // never a confident "no" from missing data
	}
	// bLength 0 must end the walk, not loop.
	std::vector<Bytes> c = gCfg;
	c[0][find(c[0], 0x24, 5)] = 0;
	d = decodeDescriptors(gDev, c);
	CHECK(!d.warnings.empty() && d.units.size() == 1);
	CHECK(answer(d, "gain").verdict == Verdict::Unknown);
	CHECK(answer(d, "zoom").verdict == Verdict::Unknown);
	c[0][find(gCfg[0], 0x24, 5)] = 1;
	CHECK(!decodeDescriptors(gDev, c).warnings.empty());
	// bLength past the end.
	c = gCfg;
	c[0].resize(find(gCfg[0], 0x24, 6) + 10);
	d = decodeDescriptors(gDev, c);
	CHECK(d.warnings.size() >= 2); // short total, clipped unit
	CHECK(d.units.size() == 3);
	// An inner count larger than its descriptor: 255 still sizes, 255 intervals.
	c = gCfg;
	c[0][find(c[0], 0x24, 3) + 4] = 255;
	c[0][find(c[0], 0x24, 7) + 25] = 255;
	c[0][find(c[0], 0x24, 2) + 14] = 255;
	d = decodeDescriptors(gDev, c);
	CHECK(d.warnings.size() >= 2);
	CHECK(d.frames.size() == 1 && d.frames[0].intervals.size() == 2);
	// Interval 0 must not divide by zero.
	c = gCfg;
	memset(&c[0][find(c[0], 0x24, 7) + 26], 0, 4);
	CHECK(hasLine(decodeDescriptors(gDev, c), "interval 0 (invalid)"));
	// Endpoint before any interface.
	CHECK(!decodeDescriptors(gDev, {{9, 2, 16, 0, 0, 1, 0, 0x80, 0, 7, 5, 0x81, 3, 8, 0, 1}}).warnings.empty());

	// Every truncation and many random corruptions; run under sanitizers in CI.
	for (size_t n = 0; n < gCfg[0].size(); n++) {
		d = decodeDescriptors(Bytes(gDev.begin(), gDev.begin() + long(n % 19)), {Bytes(gCfg[0].begin(), gCfg[0].begin() + long(n))});
		CHECK(!d.warnings.empty());
		summarize(d);
	}
	std::mt19937 rng(1);
	for (int i = 0; i < 20000; i++) {
		c = gCfg;
		for (unsigned k = 0, m = 1 + rng() % 6; k < m; k++) {
			c[0][rng() % c[0].size()] = uint8_t(rng());
		}
		summarize(decodeDescriptors(gDev, c));
	}
	for (int i = 0; i < 5000; i++) {
		Bytes r(rng() % 300);
		for (uint8_t &b : r) {
			b = uint8_t(rng());
		}
		summarize(decodeDescriptors(r, {r}));
		describeStatusPacket(r.data(), r.size());
		parseJpeg(r.data(), r.size());
		if (r.size() > 4) {
			r[0] = 0xff, r[1] = 0xd8, r[2] = 0xff, r[3] = uint8_t(i % 2 ? 0xdb : 0xc0);
			parseJpeg(r.data(), r.size());
		}
	}
}

static void
testDump()
{
	Bytes dev;
	std::vector<Bytes> cfg;
	std::string err;
	CHECK(parseDump("other text\n" + formatDump(gDev, gCfg) + "trailing text", dev, cfg, err));
	CHECK(dev == gDev && cfg == gCfg);
	CHECK(!parseDump("device:\n12 zz\n", dev, cfg, err) && err.find("zz") != std::string::npos);
	CHECK(!parseDump("12 01\n", dev, cfg, err));
	CHECK(!parseDump("", dev, cfg, err));
}

static void
testStatus()
{
	const uint8_t press[] = {2, 1, 0, 1}, release[] = {2, 1, 0, 0}, change[] = {1, 2, 0, 4, 0, 9, 0};
	CHECK(describeStatusPacket(press, 4).find("BUTTON PRESSED") == 0);
	CHECK(describeStatusPacket(release, 4).find("BUTTON RELEASED") == 0);
	CHECK(describeStatusPacket(change, 7).find("control change: unit 2 selector 0x04 (value)") == 0);
	CHECK(describeStatusPacket(press, 3).find("without a value") != std::string::npos);
	CHECK(describeStatusPacket(press, 0).find("too short") != std::string::npos);
}

static void
testRefusal()
{
	auto no = [](const char *n) { return !refusalReason(0x1111, 0x2222, {"USB Device", n}).empty(); };
	CHECK(!refusalReason(0x04f2, 0xb70c, {}).empty());
	CHECK(no("Eye Tracking Camera"));
	CHECK(no("SpatialLabs EyeTracker"));
	CHECK(no("Integrated IR Camera"));
	CHECK(no("cam_ir2"));
	CHECK(no("IRCamera"));
	CHECK(no("HD IR"));
	CHECK(no("CameraIR"));
	CHECK(no("Infrared sensor"));
	CHECK(no("DEPTH module"));
	CHECK(!no("SpatialLabs Eyes Stereo Camera"));
	CHECK(!no("Wireless Mirror Cam"));
	CHECK(!no("FIRST Camera"));
	CHECK(!no("Virtual Camera"));
	CHECK(!no("Iris Pro"));
}

static void
put(Bytes &b, std::initializer_list<int> v)
{
	for (int x : v) {
		b.push_back(uint8_t(x));
	}
}

static Bytes
smallJpeg(int scale, int factors, bool huffman)
{
	// First entries of the standard luminance table are enough to see the estimate move.
	static const int zz[64] = {16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16, 19, 24, 40, 26, 24, 22, 22, 24, 49,
	                           35, 37, 29, 40, 58, 51, 61, 60, 57, 51, 56, 55, 64, 72, 92, 78, 64, 68, 87, 69, 55, 56,
	                           80, 109, 81, 87, 95, 98, 103, 104, 103, 62, 77, 113, 121, 112, 100, 120, 92, 101, 103, 99};
	Bytes b;
	put(b, {0xff, 0xd8, 0xff, 0xe0, 0, 8, 'A', 'V', 'I', '1', 0, 0, 0xff, 0xdb, 0, 67, 0});
	for (int v : zz) {
		b.push_back(uint8_t(std::min(255, std::max(1, (v * scale + 50) / 100))));
	}
	put(b, {0xff, 0xc0, 0, 17, 8, 2160 >> 8, 2160 & 255, 3840 >> 8, 3840 & 255, 3, 1, factors, 0, 2, 0x11, 1, 3, 0x11, 1});
	if (huffman) {
		put(b, {0xff, 0xc4, 0, 3, 0});
	}
	put(b, {0xff, 0xda, 0, 2, 1, 2, 3, 0xff, 0xd9});
	return b;
}

static void
testJpeg()
{
	Bytes b = smallJpeg(50, 0x21, false);
	JpegInfo j = parseJpeg(b.data(), b.size());
	CHECK(j.valid && j.width == 3840 && j.height == 2160 && j.subsampling == "4:2:2" && j.process == "baseline");
	CHECK(j.quality == 75 && j.standardTable && !j.hasHuffman && j.endMarker);
	CHECK(j.segments.size() == 1 && j.segments[0].find("APP0") == 0);
	b = smallJpeg(50, 0x22, true);
	for (size_t i = 0; i + 2 < b.size(); i++) { // chroma factors 11 -> 12: 22/12/12 is 4:2:2 as well
		if ((b[i] == 2 || b[i] == 3) && b[i + 1] == 0x11 && b[i + 2] == 1) {
			b[i + 1] = 0x12;
		}
	}
	CHECK(parseJpeg(b.data(), b.size()).subsampling == "4:2:2");
	b = smallJpeg(200, 0x22, true);
	b.resize(b.size() + 40); // zero padding
	j = parseJpeg(b.data(), b.size());
	CHECK(j.quality == 25 && j.subsampling == "4:2:0" && j.hasHuffman && j.endMarker);
	CHECK(!parseJpeg(b.data(), 60).valid);
	CHECK(!parseJpeg(b.data(), 0).valid);
	Bytes two = smallJpeg(50, 0x21, true);
	two.insert(two.end(), b.begin(), b.end());
	CHECK(splitMjpeg(two).size() == 2);
	CHECK(splitMjpeg({}).empty());
}

static void
testTiming()
{
	CHECK(computeTiming({}).frames == 0);
	CHECK(computeTiming({{1, 2, 3}}).fps == 0);
	std::vector<FrameTime> f;
	double t = 0;
	for (int i = 0; i < 61; i++) {
		f.push_back({t, uint64_t(i == 10 ? 9 : i), 100}); // frame 10 repeats frame 9
		t += i == 30 ? 2.0 / 30 : 1.0 / 30;               // one dropped frame
	}
	TimingStats s = computeTiming(f);
	CHECK(s.repeated == 1 && s.longGaps == 1 && s.backwards == 0);
	CHECK(std::fabs(s.medianMs - 33.333) < 0.01 && std::fabs(s.maxMs - 66.667) < 0.01);
	CHECK(std::fabs(s.fps - 60 / (61.0 / 30)) < 0.01);
	uint8_t a[20] = {}, c[20] = {};
	CHECK(hashBytes(a, 20) == hashBytes(c, 20));
	c[19] = 1;
	CHECK(hashBytes(a, 20) != hashBytes(c, 20));
	AudioStats au;
	au.channels = 2;
	const float same[] = {0.5f, 0.5f, -0.5f, -0.5f}, diff[] = {0.5f, 0.1f};
	au.add(same, 2);
	CHECK(au.text().find("identical") != std::string::npos);
	au.add(diff, 1);
	CHECK(au.text().find("channels differ") != std::string::npos);
}

//! A camera that stores values and records every SET it gets.
struct FakeCamera {
	std::map<uint32_t, Bytes> values; // index << 16 | value
	std::vector<ControlRequest> sets;
	bool failSets = false;
	std::string
	operator()(const ControlRequest &q, uint8_t *p)
	{
		Bytes &v = values[uint32_t(q.index) << 16 | q.value];
		v.resize(std::max<size_t>(v.size(), q.length));
		if (!(q.requestType & 0x80)) {
			sets.push_back(q);
			if (failSets) {
				return "stall";
			}
			v.assign(p, p + q.length);
			return "";
		}
		memset(p, 0, q.length);
		if (q.request == 0x81 || q.request == 0x87) {
			memcpy(p, v.data(), q.length);
		} else if (q.request == 0x83) {
			p[0] = 200;
		} else if (q.request == 0x84 || q.request == 0x85) {
			p[0] = 1;
		} else if (q.request == 0x86) {
			p[0] = 3;
		}
		return "";
	}
};

static void
testControls()
{
	Decoded d = decodeDescriptors(gDev, gCfg);
	FakeCamera cam;
	cam.values[uint32_t(2 << 8) << 16 | 0x0400] = {40, 0}; // gain on unit 2
	ControlTransport t = [&](const ControlRequest &q, uint8_t *p) { return cam(q, p); };
	std::vector<ControlReading> r = readControls(d, t);
	CHECK(r.size() == 8);
	printExtensionControls(d, t, true);
	CHECK(cam.sets.empty()); // reading never writes

	int held = 0;
	auto hold = [&] {
		held++;
		CHECK((cam.values[uint32_t(2 << 8) << 16 | 0x0400] == Bytes{90, 0}));
	};
	CHECK(setStandard(d, t, {{"gain", "90"}}, false, hold) == 0 && held == 1);
	CHECK((cam.values[uint32_t(2 << 8) << 16 | 0x0400] == Bytes{40, 0})); // restored
	CHECK(cam.sets.size() == 2);
	for (const ControlRequest &q : cam.sets) {
		CHECK(q.requestType == 0x21 && q.request == 1 && q.index == 0x0200 && q.value == 0x0400 && q.length == 2);
	}
	CHECK(setStandard(d, t, {{"gain", "90"}}, true, hold) == 0);
	CHECK((cam.values[uint32_t(2 << 8) << 16 | 0x0400] == Bytes{90, 0})); // --keep
	cam.sets.clear();
	auto none = [] {};
	CHECK(setStandard(d, t, {{"gain", "201"}}, false, none) == 2);             // out of range
	CHECK(setStandard(d, t, {{"gain", "x"}}, false, none) == 2);               // not a number
	CHECK(setStandard(d, t, {{"zoom-absolute", "1"}}, false, none) == 2);      // not advertised
	CHECK(setStandard(d, t, {{"focus-relative", "1"}}, false, none) == 2);     // a motion
	CHECK(setStandard(d, t, {{"gain", "1"}, {"nope", "1"}}, false, none) == 2); // checked before any write
	CHECK(cam.sets.empty());
	cam.failSets = true;
	CHECK(setStandard(d, t, {{"gain", "50"}}, false, none) == 4);
	// No table entry can reach an extension unit.
	for (const StdControl &c : standardControls()) {
		CHECK(c.kind != UnitKind::Extension);
		CHECK(!c.settable || c.size <= 4);
		CHECK(findControl(c.name) == &c);
	}
}

int
main()
{
	Bytes text;
	std::string err;
	if (!readFile(FIXTURE_DIR "/stereo_camera_synthetic.txt", text) ||
	    !parseDump(std::string(text.begin(), text.end()), gDev, gCfg, err)) {
		fprintf(stderr, "fixture: %s\n", err.c_str());
		return 1;
	}
	testWellFormed();
	testVariants();
	testMalformed();
	testDump();
	testStatus();
	testRefusal();
	testJpeg();
	testTiming();
	testControls();
	printf("%d checks, %d failed\n", gChecks, gFailed);
	return gFailed ? 1 : 0;
}
