// SPDX-License-Identifier: Apache-2.0
//
// dxrmedia-info <file> [--samples N] [--xmp]
// Prints what dxrmedia reads from a DisplayXR still (.jpg/.mpo) or video (.mp4).
// Exit code: 0 ours, 1 not ours, 2 invalid / unreadable, 3 usage.
#include "dxrmedia/stills.h"
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using namespace dxrmedia;

namespace {

void line(const char* k, const std::string& v) {
	if (!v.empty()) std::printf("  %-24s %s\n", k, v.c_str());
}
void line(const char* k, const std::optional<double>& v) {
	if (v) line(k, format_number(*v));
}
template <class T>
void lineI(const char* k, const std::optional<T>& v) {
	if (v) line(k, std::to_string(*v));
}

void printStereo(const StereoMeta& m) {
	std::printf("XMP dxr:\n");
	lineI("Version", m.version);
	line("Layout", m.layout);
	lineI("EyeWidth", m.eyeWidth);
	lineI("EyeHeight", m.eyeHeight);
	if (m.rectified) line("Rectified", *m.rectified ? "true" : "false");
	line("Alignment", m.alignment);
	line("Convergence", m.convergence);
	line("ConvergenceDistanceMm", m.convergenceDistanceMm);
	line("ConvergenceSource", m.convergenceSource);
	line("DisparityNear", m.disparityNear);
	line("DisparityFar", m.disparityFar);
	line("BaselineMm", m.baselineMm);
	line("FocalFrac", m.focalFrac);
	line("FocalYFrac", m.focalYFrac);
	line("CxFrac", m.cxFrac);
	line("CyFrac", m.cyFrac);
	line("Facing", m.facing);
	line("FocusDistanceMm", m.focusDistanceMm);
	lineI("CaptureTimeLeftNs", m.captureTimeLeftNs);
	lineI("CaptureTimeRightNs", m.captureTimeRightNs);
	if (m.captureTimeLeftNs && m.captureTimeRightNs)
		line("  (right - left)", std::to_string((*m.captureTimeRightNs - *m.captureTimeLeftNs) / 1000) + " us");
	line("CalibrationSource", m.calibrationSource);
	line("CameraName", m.cameraName);
	line("PixelSource", m.pixelSource);
	if (m.sourceLossy) line("SourceLossy", *m.sourceLossy ? "true" : "false");
	if (!m.calibrationJson.empty())
		line("Calibration", m.calibration ? m.calibrationJson : m.calibrationJson + "  (UNPARSEABLE)");
	lineI("DisparityMapIndex", m.disparityMapIndex);
	line("DisparityMapNear", m.disparityMapNear);
	line("DisparityMapFar", m.disparityMapFar);
	line("DisparityMapEye", m.disparityMapEye);
	lineI("RawIndex", m.rawIndex);
}

void printExif(const ExifMeta& e) {
	std::printf("EXIF:\n");
	line("Make", e.make);
	line("Model", e.model);
	line("Software", e.software);
	line("DateTimeOriginal", e.dateTimeOriginal);
	line("OffsetTimeOriginal", e.offsetTimeOriginal);
	lineI("Orientation", e.orientation);
	line("ExposureTime (s)", e.exposureTimeS);
	lineI("ISO", e.iso);
	line("FocalLength (mm)", e.focalLengthMm);
	line("FNumber", e.fNumber);
	line("SubjectDistance (m)", e.subjectDistanceM);
	lineI("PixelXDimension", e.pixelXDimension);
	lineI("PixelYDimension", e.pixelYDimension);
	line("UserComment", e.userComment);
}

int still(const std::string& path, bool dumpXmp) {
	const StillFile f = read_still_file(path);
	std::printf("%s: still, %s\n", path.c_str(), to_string(f.status));
	if (f.status == ReadStatus::Invalid) {
		std::printf("  error: %s\n", f.error.c_str());
		return 2;
	}
	for (const auto& w : f.warnings) std::printf("  warning: %s\n", w.c_str());
	std::printf("images (%s):\n", f.hasMpf ? "MPF index" : "no MPF");
	for (size_t i = 0; i < f.images.size(); ++i) {
		const ImageSpan& s = f.images[i];
		const char* role = i == 0 ? "left / primary" : "";
		if (&s == f.right()) role = "right";
		if (&s == f.disparityMap()) role = "disparity map";
		if (&s == f.rawLeft()) role = "raw left";
		if (&s == f.rawRight()) role = "raw right";
		std::printf("  [%zu] offset %llu size %llu attr 0x%08X %s\n", i, (unsigned long long)s.offset,
		            (unsigned long long)s.size, s.attribute, role);
	}
	if (f.hasExif) printExif(f.meta.exif);
	if (f.status == ReadStatus::Ours) printStereo(f.meta.stereo);
	if (dumpXmp && f.hasXmp) std::printf("XMP packet:\n%s\n", f.xmpPacket.c_str());
	return f.status == ReadStatus::Ours ? 0 : 1;
}

int video(const std::string& path, size_t nSamples, bool dumpXmp) {
	Mp4Info info;
	std::string err;
	if (!mp4_probe(path, info, &err)) {
		std::printf("%s: video, invalid\n  error: %s\n", path.c_str(), err.c_str());
		return 2;
	}
	StereoMeta m;
	const bool ours = info.hasXmp && xmp_parse(info.xmpPacket, m);
	std::printf("%s: video, %s\n", path.c_str(), ours ? "ours" : "not-ours");
	std::string top;
	for (const auto& t : info.topLevel) top += t + " ";
	std::printf("top-level boxes: %s\n", top.c_str());
	std::printf("tracks:\n");
	for (size_t i = 0; i < info.tracks.size(); ++i) {
		const Mp4Track& t = info.tracks[i];
		std::printf("  [%zu] id %u handler '%s' entry '%s' samples %u%s%s%s\n", i, t.trackId, t.handler.c_str(),
		            t.sampleEntry.c_str(), t.sampleCount, t.mime.empty() ? "" : (" mime " + t.mime).c_str(),
		            t.hasSt3d ? (" st3d mode " + std::to_string(t.st3dMode)).c_str() : "",
		            (int)i == info.metadataTrack ? "  <- DisplayXR metadata" : "");
	}
	if (ours) printStereo(m);
	if (dumpXmp && info.hasXmp) std::printf("XMP packet:\n%s\n", info.xmpPacket.c_str());
	if (info.metadataTrack >= 0 && nSamples > 0) {
		std::vector<std::vector<uint8_t>> s;
		if (!mp4_read_samples(path, info.tracks[(size_t)info.metadataTrack].trackId, nSamples, s, &err)) {
			std::printf("metadata samples: error: %s\n", err.c_str());
		} else {
			std::printf("metadata samples (first %zu):\n", s.size());
			std::printf("  %4s %3s %5s %10s %10s %10s %10s %9s %7s %5s %6s\n", "#", "src", "flags", "conv",
			            "convDistMm", "dNear", "dFar", "focusMm", "expMs", "iso", "dRLus");
			for (size_t i = 0; i < s.size(); ++i) {
				FrameMeta f;
				if (!decode_frame_meta(s[i].data(), s[i].size(), f)) {
					std::printf("  %4zu (undecodable, %zu bytes)\n", i, s[i].size());
					continue;
				}
				std::printf("  %4zu %3u %5X %10.5f %10.1f %10.5f %10.5f %9.1f %7.3f %5u %6d\n", i,
				            (unsigned)f.convergenceSource, f.flags, f.convergence, f.convergenceDistanceMm,
				            f.disparityNear, f.disparityFar, f.focusDistanceMm, f.exposureMs, f.iso,
				            f.rightMinusLeftUs);
			}
		}
	}
	return ours ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
	std::string path;
	size_t samples = 10;
	bool dumpXmp = false;
	for (int i = 1; i < argc; ++i) {
		if (!std::strcmp(argv[i], "--samples") && i + 1 < argc) samples = (size_t)std::strtoul(argv[++i], nullptr, 10);
		else if (!std::strcmp(argv[i], "--xmp")) dumpXmp = true;
		else if (argv[i][0] == '-') { path.clear(); break; }
		else path = argv[i];
	}
	if (path.empty()) {
		std::fprintf(stderr, "usage: dxrmedia-info <file.jpg|file.mp4> [--samples N] [--xmp]\n");
		return 3;
	}
	unsigned char head[12] = {0};
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) {
			std::fprintf(stderr, "cannot open %s\n", path.c_str());
			return 2;
		}
		in.read(reinterpret_cast<char*>(head), sizeof(head));
	}
	if (head[0] == 0xFF && head[1] == 0xD8) return still(path, dumpXmp);
	if (!std::memcmp(head + 4, "ftyp", 4)) return video(path, samples, dumpXmp);
	std::printf("%s: neither a JPEG nor an MP4\n", path.c_str());
	return 2;
}
