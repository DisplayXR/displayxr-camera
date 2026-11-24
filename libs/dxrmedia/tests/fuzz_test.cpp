// SPDX-License-Identifier: Apache-2.0
//
// Bounded mutation fuzzing of every parser and editor (a regression guard for the
// class of bugs an external review found; run it under -DDXRMEDIA_SANITIZE=ON for the
// memory-safety half). Deterministic seeds; each section stops at its iteration count
// or its time budget, whichever comes first. DXRMEDIA_FUZZ_SCALE=N multiplies both.
//
// Invariants checked, beyond "no crash":
//  - read_still: every returned span lies inside the input.
//  - write_still on mutated inputs: a successful result reads back as Ours.
//  - MP4 editors: a refused edit leaves the file byte-identical; an accepted one leaves
//    a file that mp4_probe accepts.
#include "dxrmedia/stills.h"
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"
#include "mp4_builder.h"
#include "test_meta.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <random>

using namespace dxrmedia;

namespace {

double g_scale = 1.0;

struct Budget {
	std::chrono::steady_clock::time_point end;
	long left;
	Budget(double seconds, long iterations)
	    : end(std::chrono::steady_clock::now() +
	          std::chrono::milliseconds((long)(seconds * 1000 * g_scale))),
	      left((long)((double)iterations * g_scale)) {}
	bool more() { return left-- > 0 && std::chrono::steady_clock::now() < end; }
};

void mutate(std::vector<uint8_t>& g, std::mt19937& rng, size_t lo, size_t hi) {
	if (hi <= lo) return;
	const int n = 1 + (int)(rng() % 6);
	for (int k = 0; k < n; ++k) {
		const size_t at = lo + rng() % (hi - lo);
		switch (rng() % 5) {
		case 0: g[at] = (uint8_t)rng(); break;
		case 1: g[at] = 0; break;
		case 2: g[at] = 0xFF; break;
		case 3:
			if (at + 4 <= g.size()) {
				const uint32_t v = rng() % 4 == 0 ? 0xFFFFFFFFu : (uint32_t)(rng() % 64);
				g[at] = (uint8_t)(v >> 24); g[at + 1] = (uint8_t)(v >> 16); g[at + 2] = (uint8_t)(v >> 8); g[at + 3] = (uint8_t)v;
			}
			break;
		default: g[at] ^= (uint8_t)(1u << (rng() % 8)); break;
		}
	}
}

void stills(std::mt19937& rng) {
	const auto L = make_jpeg(160, 90, 0), R = make_jpeg(160, 90, 6), D = make_jpeg(40, 22, 0, 1);
	StillInputs in;
	in.left = L;
	in.right = R;
	in.disparityMap = D;
	std::vector<uint8_t> full, sbs;
	CHECK(write_still(in, full_meta(), full));
	CHECK(write_sbs_still(L, full_meta(), sbs));
	long n = 0, bad = 0;
	for (const auto* seed : {&full, &sbs}) {
		Budget b(2.0, 20000);
		while (b.more()) {
			std::vector<uint8_t> g = *seed;
			mutate(g, rng, 0, rng() % 8 == 0 ? g.size() : std::min<size_t>(g.size(), 2048));
			if (rng() % 8 == 0) g.resize(rng() % g.size());
			const StillFile r = read_still(g);
			for (const auto& s : r.images)
				if (s.offset + s.size > g.size()) ++bad;
			(void)r.disparityMap();
			(void)r.rawRight();
			++n;
		}
	}
	// Writer on mutated encoder output.
	Budget b(1.5, 5000);
	long w = 0, wrong = 0;
	while (b.more()) {
		std::vector<uint8_t> l = L, r = R;
		mutate(l, rng, 0, rng() % 4 == 0 ? l.size() : std::min<size_t>(l.size(), 700));
		if (rng() % 6 == 0) l.resize(rng() % l.size());
		StillInputs mi;
		mi.left = l;
		mi.right = r;
		std::vector<uint8_t> out;
		StillWriteReport rep;
		if (write_still(mi, StillMeta(), out, nullptr, &rep)) {
			const StillFile f = read_still(out);
			if (f.status != ReadStatus::Ours || f.images.size() != 2) ++wrong;
		}
		++w;
	}
	CHECK(bad == 0);
	CHECK(wrong == 0);
	std::printf("fuzz_test: stills %ld reads, %ld writes\n", n, w);
}

void xmp_json(std::mt19937& rng) {
	StereoMeta m = full_meta().stereo;
	const std::string seed = ser(m);
	Budget b(1.5, 60000);
	long n = 0;
	const char pool[] = "<>/=\"'&;#x: \n!?-[]{}";
	while (b.more()) {
		std::string q = seed;
		const int k = 1 + (int)(rng() % 8);
		for (int i = 0; i < k; ++i) q[rng() % q.size()] = rng() % 2 ? pool[rng() % (sizeof(pool) - 1)] : (char)rng();
		if (rng() % 5 == 0) q.resize(rng() % q.size());
		StereoMeta out;
		xmp_parse(q, out);
		// Whatever was parsed serialises to a packet that parses again.
		std::string again;
		if (xmp_serialize(out, again)) {
			StereoMeta twice;
			if (!xmp_parse(again, twice)) CHECK_MSG(false, "re-serialised packet does not parse");
		}
		++n;
	}
	std::string j;
	CHECK(calibration_to_json(full_calibration(), j));
	Budget bj(1.0, 60000);
	const char jpool[] = "{}[]\",:\\u0123456789eE+-.tfn \x01";
	while (bj.more()) {
		std::string q = j;
		const int k = 1 + (int)(rng() % 6);
		for (int i = 0; i < k; ++i) q[rng() % q.size()] = rng() % 3 ? jpool[rng() % (sizeof(jpool) - 1)] : (char)rng();
		if (rng() % 5 == 0) q.resize(rng() % q.size());
		Calibration c;
		if (calibration_from_json(q, c)) {
			std::string back;
			calibration_to_json(c, back);  // may refuse a non-finite number; must not crash
		}
		++n;
	}
	std::printf("fuzz_test: xmp/json %ld inputs\n", n);
}

void mp4(std::mt19937& rng) {
	using namespace mp4b;
	const std::string p = out_path("fuzz.mp4");
	long n = 0, changedOnRefusal = 0, acceptedBroken = 0;
	for (bool first : {true, false}) {
		LayoutSpec L;
		L.moovFirst = first;
		L.freeAfterMoov = first ? 40 : -1;
		const auto f = build_mp4(two_tracks(4), L);
		// moov location
		size_t moovPos = 0, moovEnd = f.size();
		for (size_t q = 0; q + 8 <= f.size();) {
			const uint32_t s = ((uint32_t)f[q] << 24) | ((uint32_t)f[q + 1] << 16) | ((uint32_t)f[q + 2] << 8) | f[q + 3];
			if (!std::memcmp(&f[q + 4], "moov", 4)) { moovPos = q; moovEnd = q + s; break; }
			q += s;
		}
		Budget b(3.0, 1500);
		const StereoMeta m = full_meta().stereo;
		while (b.more()) {
			std::vector<uint8_t> g = f;
			const bool inMoov = rng() % 4 != 0;
			mutate(g, rng, inMoov ? moovPos : 0, inMoov ? moovEnd : g.size());
			if (rng() % 10 == 0) g.resize(rng() % g.size());
			write_file(p, g);
			Mp4Info info;
			std::string err;
			if (mp4_probe(p, info, &err))
				for (const auto& t : info.tracks) {
					std::vector<std::vector<uint8_t>> s;
					mp4_read_samples(p, t.trackId, 50, s, &err);
				}
			Mp4FinalizeOptions o;
			o.xmp = &m;
			const int which = (int)(rng() % 3);
			const bool ok = which == 0 ? mp4_finalize(p, o, nullptr, &err)
			              : which == 1 ? mp4_add_st3d(p, &err)
			                           : mp4_write_xmp(p, m, &err);
			if (!ok && read_file(p) != g) ++changedOnRefusal;
			if (ok && !mp4_probe(p, info, &err)) ++acceptedBroken;
			++n;
		}
	}
	CHECK_MSG(changedOnRefusal == 0, std::to_string(changedOnRefusal) + " refused edits changed the file");
	CHECK_MSG(acceptedBroken == 0, std::to_string(acceptedBroken) + " accepted edits left an unreadable file");
	std::printf("fuzz_test: mp4 %ld edits\n", n);
}

}  // namespace

int main() {
	if (const char* s = std::getenv("DXRMEDIA_FUZZ_SCALE")) g_scale = std::max(0.01, std::atof(s));
	std::mt19937 rng(20261124);
	stills(rng);
	xmp_json(rng);
	mp4(rng);
	return test_finish("fuzz_test");
}
