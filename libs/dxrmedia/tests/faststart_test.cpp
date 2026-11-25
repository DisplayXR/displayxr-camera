// SPDX-License-Identifier: Apache-2.0
// mp4_copy_faststart: the copy has moov before every mdat, the same tracks, sample
// entries, XMP and per-track sample bytes as its source, for every layout the post-pass
// handles (moov last / first, stco / co64, a 64-bit mdat size, a size-0 last box,
// trailing bytes, free boxes, a finalised MediaMuxer-like file with st3d + XMP), an stco
// promoted to co64, a failure at every write (the source is never touched), and the real
// device clips when DXRMEDIA_FASTSTART_CLIPS names a directory of them (read only).
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"
#include "fileio.h"
#include "mp4_builder.h"
#include "test_util.h"

#include <dirent.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace dxrmedia;
using namespace mp4b;

namespace {

bool moov_first(const Mp4Info& i) {
	int moov = -1, mdat = -1;
	for (size_t k = 0; k < i.topLevel.size(); ++k) {
		if (i.topLevel[k] == "moov" && moov < 0) moov = (int)k;
		if (i.topLevel[k] == "mdat" && mdat < 0) mdat = (int)k;
	}
	return moov >= 0 && (mdat < 0 || moov < mdat);
}

// Same tracks, sample entries, st3d, XMP, and the same bytes for every sample of every track.
void check_same(const std::string& a, const std::string& b, const std::string& what, bool expectFast = true) {
	Mp4Info ia, ib;
	std::string e;
	CHECK_MSG(mp4_probe(a, ia, &e), what + " source: " + e);
	CHECK_MSG(mp4_probe(b, ib, &e), what + " copy: " + e);
	if (expectFast) CHECK_MSG(moov_first(ib), what + ": moov is not before mdat");
	CHECK_MSG(ia.tracks.size() == ib.tracks.size(), what + ": track count");
	CHECK_MSG(ia.hasXmp == ib.hasXmp && ia.xmpPacket == ib.xmpPacket, what + ": XMP");
	CHECK_MSG(ia.metadataTrack == ib.metadataTrack, what + ": metadata track");
	for (size_t t = 0; t < ia.tracks.size() && t < ib.tracks.size(); ++t) {
		const Mp4Track &x = ia.tracks[t], &y = ib.tracks[t];
		CHECK_MSG(x.handler == y.handler && x.sampleEntry == y.sampleEntry && x.mime == y.mime &&
		              x.hasSt3d == y.hasSt3d && x.st3dMode == y.st3dMode && x.sampleCount == y.sampleCount,
		          what + ": track " + std::to_string(t));
		std::vector<std::vector<uint8_t>> sa, sb;
		CHECK_MSG(mp4_read_samples(a, x.trackId, 1u << 20, sa, &e), what + ": samples of the source: " + e);
		CHECK_MSG(mp4_read_samples(b, y.trackId, 1u << 20, sb, &e), what + ": samples of the copy: " + e);
		CHECK_MSG(sa.size() == x.sampleCount && sa == sb, what + ": sample bytes of track " + std::to_string(t));
	}
	StereoMeta ma, mb;
	if (ia.hasXmp) CHECK(xmp_parse(ia.xmpPacket, ma) && xmp_parse(ib.xmpPacket, mb) && ma.convergence == mb.convergence);
}

StereoMeta meta() {
	StereoMeta m;
	m.convergence = 0.0125;
	m.eyeWidth = 640;
	m.eyeHeight = 180;
	return m;
}

// ftyp + mdat with a 64-bit size + moov (moov last), built here: the builder writes 32-bit mdats.
std::vector<uint8_t> largesize_mdat_file(const std::vector<TrackSpec>& tracks) {
	const std::vector<uint8_t> ftyp = box("ftyp", {'i', 's', 'o', 'm', 0, 0, 2, 0, 'i', 's', 'o', 'm', 'm', 'p', '4', '1'});
	std::vector<uint8_t> data;
	for (const auto& t : tracks)
		for (const auto& s : t.samples) data.insert(data.end(), s.begin(), s.end());
	std::vector<uint8_t> mdat;
	b32(mdat, 1);
	mdat.insert(mdat.end(), {'m', 'd', 'a', 't'});
	b64(mdat, 16 + data.size());
	mdat.insert(mdat.end(), data.begin(), data.end());
	// moov from a moov-last builder file whose payload starts 8 bytes earlier: rebuild with
	// offsets based at ftyp + 16 by building the 32-bit file and moving its offsets by 8.
	LayoutSpec L;
	L.moovFirst = false;
	L.co64 = true;
	const std::vector<uint8_t> ref = build_mp4(tracks, L);
	const size_t moovPos = ftyp.size() + 8 + data.size();
	std::vector<uint8_t> moov(ref.begin() + (long)moovPos, ref.end());
	// Shift every co64 entry by +8 (the larger mdat header).
	for (size_t p = 0; p + 8 <= moov.size(); ++p) {
		if (std::memcmp(&moov[p + 4], "co64", 4) == 0) {
			const uint32_t n = (uint32_t)moov[p + 12] << 24 | (uint32_t)moov[p + 13] << 16 | (uint32_t)moov[p + 14] << 8 |
			                   moov[p + 15];
			for (uint32_t i = 0; i < n; ++i) {
				uint8_t* q = &moov[p + 16 + (size_t)i * 8];
				uint64_t v = 0;
				for (int k = 0; k < 8; ++k) v = v << 8 | q[k];
				v += 8;
				for (int k = 7; k >= 0; --k) {
					q[k] = (uint8_t)v;
					v >>= 8;
				}
			}
		}
	}
	return cat({ftyp, mdat, moov});
}

void layouts() {
	const auto tracks = two_tracks(7);
	struct Case {
		std::string name;
		std::vector<uint8_t> bytes;
		bool alreadyFast;
	};
	std::vector<Case> cases;
	auto add = [&](const std::string& n, LayoutSpec L, bool fast) { cases.push_back({n, build_mp4(tracks, L), fast}); };
	LayoutSpec L;
	L.moovFirst = false;
	add("moov_last_stco", L, false);
	L.co64 = true;
	add("moov_last_co64", L, false);
	L = LayoutSpec();
	L.moovFirst = false;
	L.size0Last = true;
	add("moov_last_size0", L, false);
	L = LayoutSpec();
	L.moovFirst = false;
	L.trailing = 5;
	add("moov_last_trailing", L, false);
	L = LayoutSpec();
	L.freeAfterMoov = 64;
	add("moov_first_free", L, true);
	L = LayoutSpec();
	L.size0Last = true;
	add("moov_first_size0_mdat", L, true);
	cases.push_back({"largesize_mdat", largesize_mdat_file(tracks), false});

	for (Case& k : cases) {
		const std::string src = out_path("fs_src_" + k.name + ".mp4"), dst = out_path("fs_dst_" + k.name + ".mp4");
		write_file(src, k.bytes);
		Mp4FastStartResult r;
		std::string e;
		CHECK_MSG(mp4_copy_faststart(src, dst, &r, &e), k.name + ": " + e);
		CHECK_MSG(r.copiedAsIs == k.alreadyFast, k.name + ": copied as is");
		if (k.alreadyFast) CHECK_MSG(read_file(dst) == k.bytes, k.name + ": a plain copy is byte-identical");
		check_same(src, dst, k.name);
		CHECK_MSG(read_file(src) == k.bytes, k.name + ": the source is untouched");
		// A finalised copy of each moov-last layout: st3d + XMP, like a MediaMuxer clip after mp4_finalize.
		if (!k.alreadyFast) {
			const std::string fin = out_path("fs_fin_" + k.name + ".mp4"), fdst = out_path("fs_findst_" + k.name + ".mp4");
			write_file(fin, k.bytes);
			const StereoMeta m = meta();
			Mp4FinalizeOptions o;
			o.xmp = &m;
			CHECK_MSG(mp4_finalize(fin, o, nullptr, &e), k.name + " finalize: " + e);
			CHECK_MSG(mp4_copy_faststart(fin, fdst, &r, &e), k.name + " finalized copy: " + e);
			check_same(fin, fdst, k.name + " (finalised)");
			Mp4Info i;
			mp4_probe(fdst, i);
			// FORMAT.md 3.2: XMP after moov; no free/skip left.
			std::string order;
			for (const auto& t : i.topLevel) order += t + " ";
			CHECK_MSG(order.rfind("ftyp moov uuid mdat", 0) == 0, k.name + ": order " + order);
		}
	}
	std::printf("faststart_test: %zu layouts\n", cases.size());
}

void promotion() {
	// An stco whose moved offsets no longer fit (here: a lowered limit) becomes co64.
	const auto tracks = two_tracks(9);
	LayoutSpec L;
	L.moovFirst = false;
	const std::string src = out_path("fs_src_promote.mp4"), dst = out_path("fs_dst_promote.mp4");
	write_file(src, build_mp4(tracks, L));
	detail::g_stcoLimit = 600;  // offsets beyond 600 bytes "do not fit 32 bits"
	Mp4FastStartResult r;
	std::string e;
	const bool ok = mp4_copy_faststart(src, dst, &r, &e);
	detail::g_stcoLimit = 0xFFFFFFFFull;
	CHECK_MSG(ok && r.co64Promoted, "promotion: " + e);
	check_same(src, dst, "promoted to co64");
	const std::vector<uint8_t> b = read_file(dst);
	const std::string co64 = "co64";
	CHECK(std::search(b.begin(), b.end(), co64.begin(), co64.end()) != b.end());
}

void failures() {
	// A failure at every destination write: false, no crash, the source never changes.
	const auto tracks = two_tracks(5);
	LayoutSpec L;
	L.moovFirst = false;
	const auto bytes = build_mp4(tracks, L);
	const std::string src = out_path("fs_src_fail.mp4"), dst = out_path("fs_dst_fail.mp4");
	write_file(src, bytes);
	int scenarios = 0;
	for (long at = 0; at < 32; ++at) {
		detail::g_opCount = 0;
		detail::g_failAtOp = at;
		std::string e;
		const bool ok = mp4_copy_faststart(src, dst, nullptr, &e);
		detail::g_failAtOp = -1;
		++scenarios;
		CHECK(read_file(src) == bytes);
		if (ok) {
			check_same(src, dst, "after the failure scan");
			break;
		}
		CHECK_MSG(!e.empty(), "a failure says why");
	}
	std::printf("faststart_test: %d failure scenarios\n", scenarios);
	// Refusals: not an MP4, no moov, a fragmented file.
	write_file(src, std::vector<uint8_t>(64, 0x55));
	CHECK(!mp4_copy_faststart(src, dst));
	write_file(src, cat({box("ftyp", zeros(8)), box("mdat", zeros(32))}));
	CHECK(!mp4_copy_faststart(src, dst));
	write_file(src, cat({box("ftyp", zeros(8)), box("moov", zeros(8)), box("moof", zeros(8)), box("mdat", zeros(8))}));
	CHECK(!mp4_copy_faststart(src, dst));
}

void device_clips() {
	const char* dir = std::getenv("DXRMEDIA_FASTSTART_CLIPS");
	if (dir == nullptr || *dir == 0) {
		std::printf("faststart_test: DXRMEDIA_FASTSTART_CLIPS not set: device clips SKIPPED\n");
		return;
	}
	DIR* d = opendir(dir);
	if (d == nullptr) {
		std::printf("faststart_test: %s: cannot open: device clips SKIPPED\n", dir);
		return;
	}
	int n = 0;
	while (struct dirent* e = readdir(d)) {
		const std::string name = e->d_name;
		if (name.size() < 8 || name.compare(name.size() - 8, 8, "_sbs.mp4") != 0) continue;
		const std::string src = std::string(dir) + "/" + name, dst = out_path("fs_device_" + name);
		Mp4Info before;
		mp4_probe(src, before);
		Mp4FastStartResult r;
		std::string why;
		CHECK_MSG(mp4_copy_faststart(src, dst, &r, &why), name + ": " + why);
		check_same(src, dst, name);
		Mp4Info i;
		mp4_probe(dst, i);
		std::string order;
		for (const auto& t : i.topLevel) order += t + " ";
		std::printf("  %s: %s-> %s(moov %llu B%s)\n", name.c_str(), [&] {
			std::string o;
			for (const auto& t : before.topLevel) o += t + " ";
			return o;
		}().c_str(), order.c_str(), (unsigned long long)r.moovBytes, r.copiedAsIs ? ", copied as is" : "");
		++n;
	}
	closedir(d);
	std::printf("faststart_test: %d device clips\n", n);
}

}  // namespace

int main() {
	layouts();
	promotion();
	failures();
	device_clips();
	return test_finish("faststart_test");
}
