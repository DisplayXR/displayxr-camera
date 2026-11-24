// SPDX-License-Identifier: Apache-2.0
// Timed-metadata sample codec; MP4 post-passes (XMP uuid, st3d) on a hand-built MP4
// with a metadata track and, when ffmpeg is installed, on real HEVC files in the
// three moov layouts (moov at end, moov first, moov first + free padding).
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"
#include "test_meta.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>

using namespace dxrmedia;
namespace fs = std::filesystem;

namespace {

void sample_codec() {
	FrameMeta m;
	m.convergenceSource = ConvergenceSource::Tap;
	m.convergenceValid = true;
	m.focusValid = true;
	m.sceneCut = false;
	m.disparityRangeValid = true;
	m.exposureValid = true;
	m.convergenceDistanceValid = true;
	m.convergence = 0.0125f;
	m.convergenceDistanceMm = 1500.5f;
	m.disparityNear = 0.031f;
	m.disparityFar = 0.002f;
	m.focusDistanceMm = 1480.f;
	m.exposureMs = 8.333f;
	m.iso = 400;
	m.rightMinusLeftUs = -42;
	const auto b = encode_frame_meta(m);
	CHECK(b.size() == 32);
	// Byte-level layout, little-endian (FORMAT.md 3.3).
	CHECK(b[0] == 1 && b[1] == 1);
	CHECK(b[2] == 0x3B && b[3] == 0x00);  // bits 0,1,3,4,5
	CHECK(kFlagConvergenceValid == 1 && kFlagFocusValid == 2 && kFlagSceneCut == 4 &&
	      kFlagDisparityRangeValid == 8 && kFlagExposureValid == 16 && kFlagConvergenceDistanceValid == 32);
	float f;
	std::memcpy(&f, &b[4], 4);  // host is little-endian on every target we build for
	CHECK(f == 0.0125f);
	CHECK(b[28] == (400 & 0xFF) && b[29] == (400 >> 8));
	CHECK(b[30] == (uint8_t)(-42 & 0xFF) && b[31] == 0xFF);

	FrameMeta d;
	CHECK(decode_frame_meta(b.data(), b.size(), d));
	CHECK(d.version == 1 && d.convergenceSource == ConvergenceSource::Tap);
	CHECK(d.convergenceValid && d.focusValid && !d.sceneCut && d.flags == 0x3B);
	CHECK(d.disparityRangeValid && d.exposureValid && d.convergenceDistanceValid);
	CHECK(d.convergence == m.convergence && d.convergenceDistanceMm == m.convergenceDistanceMm);
	CHECK(d.disparityNear == m.disparityNear && d.disparityFar == m.disparityFar);
	CHECK(d.focusDistanceMm == m.focusDistanceMm && d.exposureMs == m.exposureMs);
	CHECK(d.iso == 400 && d.rightMinusLeftUs == -42);

	FrameMeta cut;
	cut.sceneCut = true;
	cut.convergenceSource = ConvergenceSource::Manual;
	const auto c = encode_frame_meta(cut);
	CHECK(decode_frame_meta(c.data(), c.size(), d) && d.sceneCut && !d.convergenceValid && d.flags == 4);
	CHECK(d.convergenceSource == ConvergenceSource::Manual);

	// Writer: a field whose bit is clear goes out as 0, whatever the struct holds;
	// unknown flag bits are never emitted.
	FrameMeta partial = m;
	partial.disparityRangeValid = false;
	partial.exposureValid = false;
	partial.convergenceDistanceValid = false;
	partial.flags = 0xFFC0;
	const auto pb = encode_frame_meta(partial);
	CHECK(pb[2] == 0x03 && pb[3] == 0x00);
	bool zero = true;
	for (int i : {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 24, 25, 26, 27, 28, 29}) zero &= pb[i] == 0;
	CHECK(zero);
	// Reader: a field whose bit is clear is ignored (zeroed) even if bytes are there;
	// unknown bits are reported in the raw word.
	std::vector<uint8_t> raw(b.begin(), b.end());
	raw[2] = 0x01;  // only convergence valid
	raw[3] = 0x80;  // a future bit 15
	CHECK(decode_frame_meta(raw.data(), raw.size(), d));
	CHECK(d.convergenceValid && d.convergence == m.convergence && d.flags == 0x8001);
	CHECK(!d.focusValid && d.focusDistanceMm == 0);
	CHECK(!d.disparityRangeValid && d.disparityNear == 0 && d.disparityFar == 0);
	CHECK(!d.exposureValid && d.exposureMs == 0 && d.iso == 0);
	CHECK(!d.convergenceDistanceValid && d.convergenceDistanceMm == 0);
	CHECK(d.rightMinusLeftUs == -42);  // no validity bit
	raw[2] = 0x00;
	raw[3] = 0x00;
	CHECK(decode_frame_meta(raw.data(), raw.size(), d) && !d.convergenceValid && d.convergence == 0);

	// Longer, later-version samples are accepted; short or version 0 are not.
	std::vector<uint8_t> longer(b.begin(), b.end());
	longer[0] = 2;
	longer.resize(48, 0xAB);
	CHECK(decode_frame_meta(longer.data(), longer.size(), d) && d.version == 2 && d.iso == 400);
	CHECK(!decode_frame_meta(b.data(), 31, d));
	CHECK(!decode_frame_meta(nullptr, 32, d));
	std::vector<uint8_t> v0(b.begin(), b.end());
	v0[0] = 0;
	CHECK(!decode_frame_meta(v0.data(), v0.size(), d));

	CHECK(saturate_delta_us(0) == 0);
	CHECK(saturate_delta_us(1499) == 1);
	CHECK(saturate_delta_us(1500) == 2);
	CHECK(saturate_delta_us(-1500) == -2);
	CHECK(saturate_delta_us(40'000'000) == 32767);
	CHECK(saturate_delta_us(-40'000'000) == -32768);
	CHECK(saturate_delta_us(INT64_MIN + 1) == -32768);
	CHECK(saturate_delta_us(INT64_MIN) == -32768);
	CHECK(saturate_delta_us(INT64_MAX) == 32767);
}

// ---- a hand-built MP4 with one timed-metadata track (what MediaMuxer writes for
// a "application/..." track: hdlr 'meta', sample entry 'mett' with mime_format).

void b32(std::vector<uint8_t>& o, uint32_t v) {
	o.push_back((uint8_t)(v >> 24)); o.push_back((uint8_t)(v >> 16)); o.push_back((uint8_t)(v >> 8)); o.push_back((uint8_t)v);
}
void b16(std::vector<uint8_t>& o, uint16_t v) { o.push_back((uint8_t)(v >> 8)); o.push_back((uint8_t)v); }
std::vector<uint8_t> box(const char* t, const std::vector<uint8_t>& payload) {
	std::vector<uint8_t> o;
	b32(o, (uint32_t)(8 + payload.size()));
	o.insert(o.end(), t, t + 4);
	o.insert(o.end(), payload.begin(), payload.end());
	return o;
}
std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> v) {
	std::vector<uint8_t> o;
	for (const auto& x : v) o.insert(o.end(), x.begin(), x.end());
	return o;
}
std::vector<uint8_t> zeros(size_t n) { return std::vector<uint8_t>(n, 0); }

std::vector<uint8_t> metadata_mp4(const std::vector<std::vector<uint8_t>>& samples) {
	auto build = [&](uint32_t chunkOffset) {
		std::vector<uint8_t> mvhd = zeros(12);
		b32(mvhd, 1000); b32(mvhd, 100);
		b32(mvhd, 0x00010000); b16(mvhd, 0x0100);
		auto r = zeros(10); mvhd.insert(mvhd.end(), r.begin(), r.end());
		const uint32_t mat[9] = {0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
		for (uint32_t x : mat) b32(mvhd, x);
		auto pd = zeros(24); mvhd.insert(mvhd.end(), pd.begin(), pd.end());
		b32(mvhd, 2);
		std::vector<uint8_t> tkhd = {0, 0, 0, 3};
		b32(tkhd, 0); b32(tkhd, 0); b32(tkhd, 1); b32(tkhd, 0); b32(tkhd, 100);
		auto z = zeros(8 + 8); tkhd.insert(tkhd.end(), z.begin(), z.end());
		for (uint32_t x : mat) b32(tkhd, x);
		b32(tkhd, 0); b32(tkhd, 0);
		std::vector<uint8_t> mdhd = zeros(12);
		b32(mdhd, 30); b32(mdhd, (uint32_t)samples.size()); b16(mdhd, 0x55C4); b16(mdhd, 0);
		std::vector<uint8_t> hdlr = zeros(8);
		hdlr.insert(hdlr.end(), {'m', 'e', 't', 'a'});
		auto hz = zeros(13); hdlr.insert(hdlr.end(), hz.begin(), hz.end());
		std::vector<uint8_t> mett = zeros(6);
		b16(mett, 1);
		mett.push_back(0);
		const std::string mime = kMetadataMime;
		mett.insert(mett.end(), mime.begin(), mime.end());
		mett.push_back(0);
		std::vector<uint8_t> stsd = zeros(4);
		b32(stsd, 1);
		auto me = box("mett", mett); stsd.insert(stsd.end(), me.begin(), me.end());
		std::vector<uint8_t> stts = zeros(4); b32(stts, 1); b32(stts, (uint32_t)samples.size()); b32(stts, 1);
		// Two samples per chunk; an odd tail gets its own run (as muxers write it).
		const uint32_t nChunks = (uint32_t)((samples.size() + 1) / 2);
		std::vector<uint8_t> stsc = zeros(4);
		const bool odd = samples.size() % 2 == 1 && samples.size() > 1;
		b32(stsc, odd ? 2 : 1);
		b32(stsc, 1); b32(stsc, 2); b32(stsc, 1);
		if (odd) { b32(stsc, nChunks); b32(stsc, 1); b32(stsc, 1); }
		std::vector<uint8_t> stsz = zeros(4); b32(stsz, 0); b32(stsz, (uint32_t)samples.size());
		for (const auto& s : samples) b32(stsz, (uint32_t)s.size());
		std::vector<uint8_t> stco = zeros(4);
		b32(stco, nChunks);
		uint32_t off = chunkOffset;
		for (size_t i = 0; i < samples.size(); ++i) {
			if (i % 2 == 0) b32(stco, off);
			off += (uint32_t)samples[i].size();
		}
		std::vector<uint8_t> url = {0, 0, 0, 1};
		std::vector<uint8_t> dref = zeros(4); b32(dref, 1);
		auto u = box("url ", url); dref.insert(dref.end(), u.begin(), u.end());
		auto stbl = box("stbl", cat({box("stsd", stsd), box("stts", stts), box("stsc", stsc), box("stsz", stsz), box("stco", stco)}));
		auto minf = box("minf", cat({box("nmhd", zeros(4)), box("dinf", box("dref", dref)), stbl}));
		auto mdia = box("mdia", cat({box("mdhd", mdhd), box("hdlr", hdlr), minf}));
		auto trak = box("trak", cat({box("tkhd", tkhd), mdia}));
		return box("moov", cat({box("mvhd", mvhd), trak}));
	};
	std::vector<uint8_t> ftyp = {'i', 's', 'o', 'm', 0, 0, 2, 0, 'i', 's', 'o', 'm', 'm', 'p', '4', '1'};
	const auto ft = box("ftyp", ftyp);
	const uint32_t mdatBody = (uint32_t)(ft.size() + build(0).size() + 8);
	std::vector<uint8_t> data;
	for (const auto& s : samples) data.insert(data.end(), s.begin(), s.end());
	return cat({ft, build(mdatBody), box("mdat", data)});
}

void metadata_track() {
	std::vector<std::vector<uint8_t>> samples;
	for (int i = 0; i < 5; ++i) {
		FrameMeta m;
		m.convergenceValid = true;
		m.exposureValid = true;
		m.convergence = 0.01f * (float)i;
		m.iso = (uint16_t)(100 + i);
		const auto e = encode_frame_meta(m);
		samples.emplace_back(e.begin(), e.end());
	}
	samples[4].resize(40, 0x77);  // a longer (future) sample
	const std::string path = out_path("metadata_track.mp4");
	write_file(path, metadata_mp4(samples));

	Mp4Info info;
	std::string err;
	CHECK_MSG(mp4_probe(path, info, &err), err);
	CHECK(info.tracks.size() == 1 && info.metadataTrack == 0);
	if (info.metadataTrack == 0) {
		const Mp4Track& t = info.tracks[0];
		CHECK(t.trackId == 1 && t.handler == "meta" && t.sampleEntry == "mett" && t.mime == kMetadataMime);
		CHECK(t.sampleCount == 5);
		std::vector<std::vector<uint8_t>> got;
		CHECK_MSG(mp4_read_samples(path, t.trackId, 100, got, &err), err);
		CHECK(got == samples);
		for (size_t i = 0; i < got.size(); ++i) {
			FrameMeta d;
			CHECK(decode_frame_meta(got[i].data(), got[i].size(), d));
			CHECK(d.iso == 100 + i && d.convergence == 0.01f * (float)i);
		}
		CHECK(mp4_read_samples(path, t.trackId, 2, got, &err) && got.size() == 2);
		CHECK(!mp4_read_samples(path, 99, 2, got, &err));
	}
	int added = -1;
	CHECK(!mp4_add_st3d(path, &err, &added));  // no video track
	CHECK(err.find("video") != std::string::npos);

	// XMP: append, then replace (last box -> truncated and rewritten).
	StereoMeta m = full_meta().stereo;
	m.layout = "mpf-pair";  // forced to sbs-lr
	CHECK_MSG(mp4_write_xmp(path, m, &err), err);
	const auto size1 = fs::file_size(path);
	CHECK(mp4_probe(path, info, &err) && info.hasXmp);
	StereoMeta back;
	CHECK(xmp_parse(info.xmpPacket, back));
	CHECK(back.layout == "sbs-lr");
	CHECK(!back.disparityMapNear && !back.disparityMapFar && back.disparityMapEye.empty());
	m.disparityMapNear.reset();
	m.disparityMapFar.reset();
	m.disparityMapEye.clear();
	check_stereo_equal(m, back);
	CHECK(mp4_write_xmp(path, m, &err));
	CHECK(fs::file_size(path) == size1);
	// Not-last XMP box: retired to 'free'.
	{
		std::vector<uint8_t> f = read_file(path);
		const auto pad = box("skip", zeros(4));
		f.insert(f.end(), pad.begin(), pad.end());
		write_file(path, f);
	}
	m.convergence = 0.5;
	CHECK(mp4_write_xmp(path, m, &err));
	CHECK(mp4_probe(path, info, &err));
	int xmpBoxes = 0;
	for (const auto& t : info.topLevel) xmpBoxes += t == "uuid";
	CHECK(xmpBoxes == 1);
	CHECK(info.topLevel.size() >= 2 && info.topLevel[info.topLevel.size() - 2] == "skip" &&
	      info.topLevel[info.topLevel.size() - 3] == "free");
	CHECK(xmp_parse(info.xmpPacket, back) && back.convergence == 0.5);
	// Samples still readable after all of that.
	std::vector<std::vector<uint8_t>> got;
	CHECK(mp4_read_samples(path, 1, 100, got, &err) && got == samples);

	// Broken files fail cleanly.
	const auto good = read_file(path);
	for (size_t n : {size_t(0), size_t(7), size_t(30), good.size() / 2, good.size() - 1}) {
		const std::string p = out_path("broken.mp4");
		write_file(p, std::vector<uint8_t>(good.begin(), good.begin() + (long)n));
		Mp4Info bi;
		mp4_probe(p, bi, &err);
		mp4_write_xmp(p, m, &err);
		mp4_add_st3d(p, &err);
	}
	std::string e2;
	CHECK(!mp4_write_xmp(out_path("does-not-exist.mp4"), m, &e2));
}

// ---- real HEVC files from ffmpeg (skipped when ffmpeg is absent)

bool have(const char* tool) {
	const std::string cmd = std::string("command -v ") + tool + " >/dev/null 2>&1";
	return std::system(cmd.c_str()) == 0;
}

bool run(const std::string& cmd) { return std::system(cmd.c_str()) == 0; }

std::string slurp(const std::string& p) {
	const auto v = read_file(p);
	return std::string(v.begin(), v.end());
}

void ffmpeg_files() {
	if (!have("ffmpeg") || !have("ffprobe")) {
		std::printf("video_test: ffmpeg/ffprobe not found, skipping real-HEVC st3d checks\n");
		return;
	}
	struct Variant {
		const char* name;
		const char* flags;
	} variants[] = {
	    {"hevc_moov_end", ""},
	    {"hevc_faststart", "-movflags +faststart"},
	    {"hevc_moov_free", "-moov_size 65536"},
	};
	const std::string base = out_path("");
	for (const auto& v : variants) {
		const std::string p = base + v.name + "_sbs.mp4";
		const std::string gen = "ffmpeg -v error -y -f lavfi -i testsrc2=size=640x180:rate=30 -t 1 "
		                        "-c:v libx265 -x265-params log-level=error -tag:v hvc1 -pix_fmt yuv420p " +
		                        std::string(v.flags) + " '" + p + "'";
		if (!run(gen)) {
			std::printf("video_test: ffmpeg could not make %s (no libx265?), skipping\n", v.name);
			continue;
		}
		CHECK(run("ffmpeg -v error -y -i '" + p + "' -f framemd5 '" + p + ".before.md5'"));
		Mp4Info info;
		std::string err;
		CHECK_MSG(mp4_probe(p, info, &err), err);
		std::string layout;
		for (const auto& t : info.topLevel) layout += t + " ";
		std::printf("video_test: %s before: %s\n", v.name, layout.c_str());
		int added = -1;
		CHECK_MSG(mp4_add_st3d(p, &err, &added), err);
		CHECK(added == 1);
		CHECK(mp4_probe(p, info, &err));
		bool st3d = false;
		for (const auto& t : info.tracks)
			if (t.handler == "vide") st3d = t.hasSt3d && t.st3dMode == 2;
		CHECK(st3d);
		CHECK(mp4_add_st3d(p, &err, &added) && added == 0);  // idempotent
		StereoMeta m = full_meta().stereo;
		CHECK_MSG(mp4_write_xmp(p, m, &err), err);
		CHECK(mp4_probe(p, info, &err) && info.hasXmp);
		layout.clear();
		for (const auto& t : info.topLevel) layout += t + " ";
		std::printf("video_test: %s after:  %s\n", v.name, layout.c_str());
		// Independent reader: ffprobe sees the stereo packing and decodes every frame
		// bit-identically to before.
		CHECK(run("ffprobe -v error -show_streams -select_streams v:0 '" + p + "' > '" + p + ".probe.txt'"));
		const std::string probe = slurp(p + ".probe.txt");
		CHECK_MSG(probe.find("side by side") != std::string::npos || probe.find("Stereo 3D") != std::string::npos,
		          "ffprobe does not report the stereo3d side data for " + std::string(v.name));
		CHECK(run("ffmpeg -v error -y -i '" + p + "' -f framemd5 '" + p + ".after.md5' 2> '" + p + ".err.txt'"));
		CHECK_MSG(slurp(p + ".err.txt").empty(), slurp(p + ".err.txt"));
		CHECK(slurp(p + ".before.md5") == slurp(p + ".after.md5"));
	}
}

}  // namespace

int main() {
	sample_codec();
	metadata_track();
	ffmpeg_files();
	return test_finish("video_test");
}
