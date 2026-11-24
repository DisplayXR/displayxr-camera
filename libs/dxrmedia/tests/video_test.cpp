// SPDX-License-Identifier: Apache-2.0
// Timed-metadata sample codec; MP4 post-passes (XMP uuid, st3d) on a hand-built MP4
// with a metadata track and, when ffmpeg is installed, on real HEVC files in the
// three moov layouts (moov at end, moov first, moov first + free padding).
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"
#include "fileio.h"
#include "mp4_builder.h"
#include "test_meta.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <filesystem>

using namespace dxrmedia;
using namespace mp4b;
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

	// Review item 6: the convergence source is meaningful only with bit 0: written 0
	// and read as Auto when the bit is clear.
	FrameMeta cut;
	cut.sceneCut = true;
	cut.convergenceSource = ConvergenceSource::Manual;
	const auto c = encode_frame_meta(cut);
	CHECK(c[1] == 0);
	CHECK(decode_frame_meta(c.data(), c.size(), d) && d.sceneCut && !d.convergenceValid && d.flags == 4);
	CHECK(d.convergenceSource == ConvergenceSource::Auto);
	{
		std::vector<uint8_t> raw(c.begin(), c.end());
		raw[1] = 2;  // a source byte without bit 0 from another writer: ignored
		CHECK(decode_frame_meta(raw.data(), raw.size(), d) && d.convergenceSource == ConvergenceSource::Auto);
	}

	// Review item 7: a non-finite value never goes out with its bit set, and a stored
	// non-finite value is read as not valid.
	{
		FrameMeta n = m;
		n.convergence = std::nanf("");
		n.focusDistanceMm = INFINITY;
		n.disparityFar = -INFINITY;
		n.exposureMs = std::nanf("");
		n.convergenceDistanceMm = INFINITY;
		const auto nb = encode_frame_meta(n);
		CHECK(nb[2] == 0x00 && nb[3] == 0x00);  // every bit with a non-finite value cleared
		CHECK(nb[1] == 0);
		bool allZero = true;
		for (int i = 4; i < 30; ++i) allZero &= nb[i] == 0;
		CHECK(allZero);
		std::vector<uint8_t> raw(b.begin(), b.end());  // all bits set
		const float nan = std::nanf(""), inf = INFINITY;
		std::memcpy(&raw[4], &nan, 4);
		std::memcpy(&raw[16], &inf, 4);
		std::memcpy(&raw[24], &nan, 4);
		CHECK(decode_frame_meta(raw.data(), raw.size(), d));
		CHECK(!d.convergenceValid && d.convergence == 0 && d.convergenceSource == ConvergenceSource::Auto);
		CHECK(!d.disparityRangeValid && d.disparityNear == 0 && d.disparityFar == 0);
		CHECK(!d.exposureValid && d.exposureMs == 0 && d.iso == 0);
		CHECK(d.focusValid && d.focusDistanceMm == m.focusDistanceMm);  // untouched fields stay
		CHECK(d.convergenceDistanceValid);
	}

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


// ---------------------------------------------------------------- hand-built MP4s
// A small generator for the layouts the post-pass must handle: a video track (hvc1
// visual sample entry, optional QuickTime 4-byte terminator) and a DisplayXR
// metadata track (hdlr 'meta', 'mett' + mime_format, as MediaMuxer writes it);
// stco or co64; moov before mdat (with a free box of any size after it) or after.

// The file is a valid MP4 whose every track still yields exactly its samples.
bool file_ok(const std::string& path, const std::vector<TrackSpec>& tracks, std::string& why) {
	Mp4Info info;
	if (!mp4_probe(path, info, &why)) return false;
	if (info.tracks.size() != tracks.size()) { why = "track count"; return false; }
	for (size_t i = 0; i < tracks.size(); ++i) {
		std::vector<std::vector<uint8_t>> got;
		if (!mp4_read_samples(path, (uint32_t)i + 1, 1000, got, &why)) return false;
		if (got != tracks[i].samples) { why = "samples differ, track " + std::to_string(i + 1); return false; }
	}
	return true;
}

StereoMeta video_meta() {
	StereoMeta m = full_meta().stereo;
	m.layout = "mpf-pair";  // forced to sbs-lr
	return m;
}

struct Case {
	std::string name;
	LayoutSpec layout;
	bool terminator = false;
	bool expectFront = false;  // moov ends before mdat
};

std::vector<Case> cases() {
	std::vector<Case> c;
	auto add = [&](std::string n, bool first, int freeSz, bool co64, bool expectFront, bool size0 = false,
	               int trailing = 0, bool term = false) {
		Case k;
		k.name = std::move(n);
		k.layout.moovFirst = first;
		k.layout.freeAfterMoov = freeSz;
		k.layout.co64 = co64;
		k.layout.size0Last = size0;
		k.layout.trailing = trailing;
		k.terminator = term;
		k.expectFront = expectFront;
		c.push_back(k);
	};
	add("moov_last_stco", false, -1, false, false);
	add("moov_last_co64", false, -1, true, false);
	add("moov_last_size0", false, -1, false, false, true);      // review item 1
	add("moov_last_trailing5", false, -1, false, false, false, 5);  // review item 13
	add("moov_first_nofree", true, -1, false, false);
	add("moov_first_free8", true, 8, true, false);               // ffmpeg's faststart layout
	add("moov_first_free12", true, 12, false, false);
	for (int f = 13; f <= 20; ++f) add("moov_first_free" + std::to_string(f), true, f, f % 2 == 0, true);  // item 4
	add("moov_first_free21", true, 21, false, true);
	add("moov_first_free4096", true, 4096, true, true);
	add("moov_first_free4096_size0mdat", true, 4096, false, true, true);
	add("terminator_moov_first", true, 200, false, true, false, 0, true);  // item 13
	add("terminator_moov_last", false, -1, true, false, false, 3, true);
	return c;
}

void check_finalized(const Case& k, const std::string& p, const std::vector<TrackSpec>& tracks, uint64_t sizeBefore) {
	std::string why;
	CHECK_MSG(file_ok(p, tracks, why), k.name + ": " + why);
	Mp4Info info;
	CHECK(mp4_probe(p, info, &why));
	CHECK_MSG(info.tracks.size() == 2 && info.tracks[0].hasSt3d && info.tracks[0].st3dMode == 2, k.name);
	CHECK_MSG(info.metadataTrack == 1, k.name);
	StereoMeta back;
	CHECK_MSG(info.hasXmp && xmp_parse(info.xmpPacket, back) && back.layout == "sbs-lr", k.name);
	CHECK(back.convergence == full_meta().stereo.convergence);
	int moovs = 0, xmps = 0;
	size_t moovIdx = 0, mdatIdx = 0, xmpIdx = 0;
	for (size_t i = 0; i < info.topLevel.size(); ++i) {
		if (info.topLevel[i] == "moov") { ++moovs; moovIdx = i; }
		if (info.topLevel[i] == "mdat") mdatIdx = i;
		if (info.topLevel[i] == "uuid") { ++xmps; xmpIdx = i; }
	}
	CHECK_MSG(moovs == 1 && xmps == 1, k.name);
	CHECK_MSG((moovIdx < mdatIdx) == k.expectFront, k.name + ": moov position");
	CHECK_MSG(xmpIdx > moovIdx, k.name + ": XMP after moov");
	CHECK_MSG(info.trailingBytes == 0, k.name);
	// No copy of the media: growth is bounded by moov + XMP + headers (review item 4).
	const uint64_t after = fs::file_size(p);
	CHECK_MSG(after <= sizeBefore + 2 * 4096 + info.xmpPacket.size() + 64, k.name + ": grew by " +
	          std::to_string(after - sizeBefore));
	CHECK_MSG(!fs::exists(p + ".dxrtmp"), k.name);
}

void finalize_layouts() {
	for (const Case& k : cases()) {
		const auto tracks = two_tracks(5, k.terminator);
		const auto bytes = build_mp4(tracks, k.layout);
		const std::string p = out_path("layout_" + k.name + ".mp4");
		write_file(p, bytes);
		std::string why;
		CHECK_MSG(file_ok(p, tracks, why), k.name + " (input): " + why);
		const StereoMeta m = video_meta();
		Mp4FinalizeOptions o;
		o.xmp = &m;
		Mp4FinalizeResult r;
		CHECK_MSG(mp4_finalize(p, o, &r, &why), k.name + ": " + why);
		CHECK_MSG(r.st3dAdded == 1 && r.xmpWritten && r.moovAtFront == k.expectFront &&
		          r.moovMovedToEnd == !k.expectFront, k.name);
		check_finalized(k, p, tracks, bytes.size());
		// Idempotent: a second run changes nothing but the XMP box.
		CHECK(mp4_finalize(p, o, &r, &why) && r.st3dAdded == 0);
		check_finalized(k, p, tracks, bytes.size());

		// The two low-level calls, in either order, end in the same kind of file.
		for (int order = 0; order < 2; ++order) {
			const std::string q = out_path("layout_" + k.name + "_sep" + std::to_string(order) + ".mp4");
			write_file(q, bytes);
			int added = -1;
			if (order == 0) {
				CHECK(mp4_add_st3d(q, &why, &added) && added == 1);
				CHECK(mp4_write_xmp(q, m, &why));
			} else {
				CHECK(mp4_write_xmp(q, m, &why));
				CHECK(mp4_add_st3d(q, &why, &added) && added == 1);
			}
			check_finalized(k, q, tracks, bytes.size());
		}
	}
}

// Review item 10: make the k-th write/truncate/sync fail ("the process died") for
// every k; after each, the file must be a valid MP4 with all its samples, and a
// re-run must finish the job.
void crash_at_every_step() {
	int scenarios = 0;
	for (const Case& k : cases()) {
		const auto tracks = two_tracks(3, k.terminator);
		const auto bytes = build_mp4(tracks, k.layout);
		const std::string p = out_path("crash_" + k.name + ".mp4");
		const StereoMeta m = video_meta();
		Mp4FinalizeOptions o;
		o.xmp = &m;
		for (long fail = 0; fail < 64; ++fail) {
			write_file(p, bytes);
			detail::g_opCount = 0;
			detail::g_failAtOp = fail;
			std::string why;
			Mp4FinalizeResult r;
			const bool ok = mp4_finalize(p, o, &r, &why);
			detail::g_failAtOp = -1;
			++scenarios;
			CHECK_MSG(file_ok(p, tracks, why), k.name + " after failure at op " + std::to_string(fail) + ": " + why);
			CHECK(mp4_finalize(p, o, &r, &why));  // recovery
			check_finalized(k, p, tracks, bytes.size() + (ok ? 0 : 4096 + 8192));
			if (ok) break;  // fail index past the last op: the run completed
		}
	}
	std::printf("video_test: %d crash-injection scenarios\n", scenarios);
}

void metadata_only_file() {
	TrackSpec m = two_tracks(5)[1];
	const std::string path = out_path("metadata_track.mp4");
	write_file(path, build_mp4({m}, LayoutSpec()));
	Mp4Info info;
	std::string err;
	CHECK_MSG(mp4_probe(path, info, &err), err);
	CHECK(info.tracks.size() == 1 && info.metadataTrack == 0);
	if (info.metadataTrack == 0) {
		const Mp4Track& t = info.tracks[0];
		CHECK(t.trackId == 1 && t.handler == "meta" && t.sampleEntry == "mett" && t.mime == kMetadataMime);
		CHECK(t.sampleCount == 5);
		std::vector<std::vector<uint8_t>> got;
		CHECK(mp4_read_samples(path, 1, 2, got, &err) && got.size() == 2);
		CHECK(!mp4_read_samples(path, 99, 2, got, &err));
	}
	const auto before = read_file(path);
	int added = -1;
	CHECK(!mp4_add_st3d(path, &err, &added));  // no video track
	CHECK(err.find("video") != std::string::npos);
	CHECK(read_file(path) == before);           // validation failed: untouched
	CHECK_MSG(mp4_write_xmp(path, video_meta(), &err), err);
	CHECK(mp4_probe(path, info, &err) && info.hasXmp);
	// Replacing the XMP: the new box goes last, the old one becomes free.
	StereoMeta m2 = video_meta();
	m2.convergence = 0.5;
	CHECK(mp4_write_xmp(path, m2, &err));
	CHECK(mp4_probe(path, info, &err));
	int uuids = 0;
	for (const auto& t : info.topLevel) uuids += t == "uuid";
	CHECK(uuids == 1 && info.topLevel.back() == "uuid" && info.topLevel[info.topLevel.size() - 2] == "free");
	StereoMeta back;
	CHECK(xmp_parse(info.xmpPacket, back) && back.convergence == 0.5);
	CHECK(!back.disparityMapNear && back.disparityMapEye.empty());
	std::vector<std::vector<uint8_t>> got;
	CHECK(mp4_read_samples(path, 1, 100, got, &err) && got == m.samples);

	// Review item 12: an oversized packet fails before anything is written.
	const auto snap = read_file(path);
	CHECK(!mp4_write_xmp_packet(path, std::string(kMaxVideoXmpPacket + 1, ' '), &err));
	CHECK(err.find("1048576") != std::string::npos);
	CHECK(read_file(path) == snap);
	CHECK(mp4_write_xmp(path, video_meta(), &err));  // leave a valid file for third_party_readers
}

// Review item 5: malformed stsc is rejected, and big tables cost linear time.
void malformed_stsc() {
	auto make = [&](uint32_t runs, uint32_t firstChunk, uint32_t spc, bool increasing) {
		TrackSpec m = two_tracks(4)[1];
		auto f = build_mp4({m}, LayoutSpec());
		// Replace the stsc box body in place by a crafted one (same container sizes fixed up).
		const std::string tag = "stsc";
		auto it = std::search(f.begin(), f.end(), tag.begin(), tag.end());
		const size_t at = (size_t)(it - f.begin()) - 4;
		const uint32_t oldSize = ((uint32_t)f[at] << 24) | ((uint32_t)f[at + 1] << 16) | ((uint32_t)f[at + 2] << 8) | f[at + 3];
		std::vector<uint8_t> body = zeros(4);
		b32(body, runs);
		for (uint32_t r = 0; r < runs; ++r) {
			b32(body, increasing ? firstChunk + r : firstChunk);
			b32(body, spc);
			b32(body, 1);
		}
		const auto nb = box("stsc", body);
		const int64_t delta = (int64_t)nb.size() - (int64_t)oldSize;
		f.erase(f.begin() + (long)at, f.begin() + (long)(at + oldSize));
		f.insert(f.begin() + (long)at, nb.begin(), nb.end());
		// Grow every enclosing box (moov, trak, mdia, minf, stbl) and shift stco.
		for (const char* c : {"moov", "trak", "mdia", "minf", "stbl"}) {
			const std::string s(c);
			auto bi = std::search(f.begin(), f.end(), s.begin(), s.end());
			const size_t p = (size_t)(bi - f.begin()) - 4;
			uint32_t v = ((uint32_t)f[p] << 24) | ((uint32_t)f[p + 1] << 16) | ((uint32_t)f[p + 2] << 8) | f[p + 3];
			v = (uint32_t)((int64_t)v + delta);
			f[p] = (uint8_t)(v >> 24); f[p + 1] = (uint8_t)(v >> 16); f[p + 2] = (uint8_t)(v >> 8); f[p + 3] = (uint8_t)v;
		}
		return f;
	};
	std::vector<std::vector<uint8_t>> got;
	std::string err;
	const std::string p = out_path("stsc.mp4");
	write_file(p, make(1, 1, 0, true));
	CHECK(!mp4_read_samples(p, 1, 10, got, &err) && err == "malformed stsc");  // spc 0
	write_file(p, make(3, 1, 1, false));
	CHECK(!mp4_read_samples(p, 1, 10, got, &err) && err == "malformed stsc");  // not increasing
	write_file(p, make(1, 2, 1, true));
	CHECK(!mp4_read_samples(p, 1, 10, got, &err) && err == "malformed stsc");  // first != 1
	write_file(p, make(200000, 0xFFFFFFF0u, 1, false));                        // the reviewer's shape
	const auto t0 = std::chrono::steady_clock::now();
	CHECK(!mp4_read_samples(p, 1, 10, got, &err));
	const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	CHECK_MSG(s < 2.0, "took " + std::to_string(s) + " s");
}

// Review item 9: every entry point on a truncated file fails cleanly and leaves it
// byte-identical (cuts strictly inside a box, never at a box boundary).
void truncated_files() {
	const auto tracks = two_tracks(4);
	int cuts = 0;
	for (bool first : {true, false}) {
		LayoutSpec L;
		L.moovFirst = first;
		L.freeAfterMoov = first ? 64 : -1;
		const auto full = build_mp4(tracks, L);
		// Top-level box boundaries.
		std::vector<size_t> bounds;
		for (size_t pos = 0; pos + 8 <= full.size();) {
			bounds.push_back(pos);
			const uint32_t sz = ((uint32_t)full[pos] << 24) | ((uint32_t)full[pos + 1] << 16) | ((uint32_t)full[pos + 2] << 8) | full[pos + 3];
			pos += sz;
		}
		const std::string p = out_path("truncated.mp4");
		for (size_t n = 9; n < full.size(); n += 7) {
			bool boundary = false;
			for (size_t b : bounds) boundary |= n >= b && n < b + 8;  // a cut that leaves < 8 bytes of a header is "trailing"
			if (boundary || std::find(bounds.begin(), bounds.end(), n) != bounds.end()) continue;
			const std::vector<uint8_t> cut(full.begin(), full.begin() + (long)n);
			write_file(p, cut);
			std::string err;
			Mp4Info info;
			const StereoMeta m = video_meta();
			Mp4FinalizeOptions o;
			o.xmp = &m;
			CHECK_MSG(!mp4_probe(p, info, &err), "probe accepted a file cut at " + std::to_string(n));
			CHECK_MSG(!mp4_finalize(p, o, nullptr, &err), "finalize accepted a file cut at " + std::to_string(n));
			CHECK(!mp4_add_st3d(p, &err));
			CHECK(!mp4_write_xmp(p, m, &err));
			CHECK_MSG(read_file(p) == cut, "file changed after a refused edit, cut at " + std::to_string(n));
			++cuts;
		}
	}
	CHECK(cuts > 100);
}

// Review item 11: the fd entry points (what an app on scoped storage uses).
void fd_variants() {
	const auto tracks = two_tracks(5);
	LayoutSpec L;
	L.moovFirst = true;
	L.freeAfterMoov = 1024;
	const std::string p = out_path("fd_variant.mp4");
	write_file(p, build_mp4(tracks, L));
	const int fd = ::open(p.c_str(), O_RDWR);
	CHECK(fd >= 0);
	if (fd < 0) return;
	Mp4Info info;
	std::string err;
	CHECK(mp4_probe_fd(fd, info, &err) && info.tracks.size() == 2);
	std::vector<std::vector<uint8_t>> got;
	CHECK(mp4_read_samples_fd(fd, 2, 100, got, &err) && got == tracks[1].samples);
	const StereoMeta m = video_meta();
	Mp4FinalizeOptions o;
	o.xmp = &m;
	Mp4FinalizeResult r;
	CHECK_MSG(mp4_finalize_fd(fd, o, &r, &err), err);
	CHECK(r.st3dAdded == 1 && r.moovAtFront && r.xmpWritten);
	CHECK(mp4_probe_fd(fd, info, &err) && info.tracks[0].hasSt3d && info.hasXmp);
	CHECK(mp4_add_st3d_fd(fd, &err) && mp4_write_xmp_fd(fd, m, &err));
	::close(fd);
	std::string why;
	CHECK_MSG(file_ok(p, tracks, why), why);
	CHECK(!mp4_probe_fd(-1, info, &err));
	CHECK(!mp4_finalize_fd(-1, o, &r, &err));
}

// ---- real HEVC files from ffmpeg (skipped, and said so, when ffmpeg is absent)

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
		std::printf("video_test: SKIPPED real-HEVC checks (ffmpeg/ffprobe not found)\n");
		return;
	}
	struct Variant {
		const char* name;
		const char* flags;
		bool front;
	} variants[] = {
	    {"hevc_moov_end", "", false},
	    {"hevc_faststart", "-movflags +faststart", false},  // 8-byte free after moov: moov moves to the end
	    {"hevc_moov_free", "-moov_size 65536", true},
	};
	const std::string base = out_path("");
	for (const auto& v : variants) {
		const std::string p = base + v.name + "_sbs.mp4";
		const std::string gen = "ffmpeg -v error -y -f lavfi -i testsrc2=size=640x180:rate=30 -t 1 "
		                        "-c:v libx265 -x265-params log-level=error -tag:v hvc1 -pix_fmt yuv420p " +
		                        std::string(v.flags) + " '" + p + "'";
		if (!run(gen)) {
			std::printf("video_test: SKIPPED %s (ffmpeg could not encode HEVC; no libx265?)\n", v.name);
			continue;
		}
		CHECK(run("ffmpeg -v error -y -i '" + p + "' -f framemd5 '" + p + ".before.md5'"));
		const auto sizeBefore = fs::file_size(p);
		const StereoMeta m = full_meta().stereo;
		Mp4FinalizeOptions o;
		o.xmp = &m;
		Mp4FinalizeResult r;
		std::string err;
		CHECK_MSG(mp4_finalize(p, o, &r, &err), err);
		CHECK_MSG(r.st3dAdded == 1 && r.moovAtFront == v.front, v.name);
		CHECK(fs::file_size(p) < sizeBefore + 16384);
		Mp4Info info;
		CHECK(mp4_probe(p, info, &err) && info.hasXmp);
		std::string layout;
		for (const auto& t : info.topLevel) layout += t + " ";
		std::printf("video_test: %s finalised: %s\n", v.name, layout.c_str());
		CHECK(run("ffprobe -v error -show_streams -select_streams v:0 '" + p + "' > '" + p + ".probe.txt'"));
		const std::string probe = slurp(p + ".probe.txt");
		CHECK_MSG(probe.find("side by side") != std::string::npos,
		          "ffprobe does not report the stereo3d side data for " + std::string(v.name));
		CHECK(run("ffmpeg -v error -y -i '" + p + "' -f framemd5 '" + p + ".after.md5' 2> '" + p + ".err.txt'"));
		CHECK_MSG(slurp(p + ".err.txt").empty(), slurp(p + ".err.txt"));
		CHECK(slurp(p + ".before.md5") == slurp(p + ".after.md5"));
	}
}

}  // namespace

int main() {
	sample_codec();
	finalize_layouts();
	crash_at_every_step();
	metadata_only_file();
	malformed_stsc();
	truncated_files();
	fd_variants();
	ffmpeg_files();
	return test_finish("video_test");
}
