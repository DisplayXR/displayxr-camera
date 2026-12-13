// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// Pure helpers: device refusal rule, JPEG header facts, frame timing, audio
// levels, and the recorder both platforms feed.
#pragma once

#include "uvc_desc.h"

#include <cmath>
#include <mutex>

namespace uvcprobe {

//! Why this device must not be opened (a display's eye-tracking or depth
//! camera), or "" when it may be.
std::string refusalReason(uint16_t vid, uint16_t pid, const std::vector<std::string> &names);

struct JpegInfo {
	bool valid = false, hasHuffman = false, endMarker = false;
	int width = 0, height = 0, components = 0, bits = 0;
	std::string subsampling, process;
	int quality = 0;          // estimate, 0 = unknown
	bool standardTable = false; // the luma table is exactly a scaled standard one
	std::vector<std::string> segments; // APPn / COM
	std::string error;
};
JpegInfo parseJpeg(const uint8_t *p, size_t n);

//! Split concatenated JPEGs (a raw .mjpeg file).
std::vector<Bytes> splitMjpeg(const Bytes &b);

struct FrameTime {
	double seconds = 0;
	uint64_t hash = 0;
	size_t bytes = 0;
};
struct TimingStats {
	size_t frames = 0, repeated = 0, longGaps = 0, backwards = 0;
	double span = 0, fps = 0, meanMs = 0, minMs = 0, maxMs = 0, stddevMs = 0, p95Ms = 0, medianMs = 0, meanBytes = 0;
};
TimingStats computeTiming(const std::vector<FrameTime> &f);

uint64_t hashBytes(const uint8_t *p, size_t n, size_t step = 1);

//! Levels only; audio samples are never stored.
class AudioStats
{
public:
	int channels = 0;
	double rate = 0;
	std::string format;
	void add(const float *interleaved, size_t frames);
	std::string text() const;
	std::string json() const;

private:
	mutable std::mutex m_;
	std::vector<double> sum2_, peak_;
	double diff2_ = 0;
	bool differ() const;
	size_t n_ = 0;
};

enum class PixelLayout { Nv12, Yuy2, Uyvy };

//! Collects frames; keeps copies and writes nothing until finish().
class Recorder
{
public:
	Recorder(double seconds, const std::string &outDir) : seconds_(seconds), out_(outDir) {}

	std::string source, negotiated; // set before finish()
	bool fromDevice = false;

	void jpeg(const uint8_t *p, size_t n, double t);
	//! Decoded frame; @p p0 / @p p1 are planes (p1 unused for packed layouts).
	void raw(PixelLayout l, int w, int h, const uint8_t *p0, size_t s0, const uint8_t *p1, size_t s1, double t);
	size_t count() const;
	bool done() const;
	//! Saves frames and report.json, prints the result. Returns the exit code.
	int finish(const AudioStats *audio);

private:
	struct Kept {
		Bytes data; // JPEG bytes, or plane 0
		Bytes plane1;
		bool isJpeg = false;
		PixelLayout layout = PixelLayout::Nv12;
		int w = 0, h = 0;
		size_t s0 = 0, s1 = 0;
	};
	bool wantKeep(double t) const;
	mutable std::mutex m_;
	double seconds_, first_ = 0;
	std::string out_;
	std::vector<FrameTime> times_;
	std::vector<Kept> kept_;
	JpegInfo info_;
	bool haveInfo_ = false;
	size_t damaged_ = 0; // JPEGs without a start or end marker
};

std::string jsonEscape(const std::string &s);
bool writeFile(const std::string &path, const void *p, size_t n);
bool readFile(const std::string &path, Bytes &out);
bool makeDir(const std::string &path);

} // namespace uvcprobe
