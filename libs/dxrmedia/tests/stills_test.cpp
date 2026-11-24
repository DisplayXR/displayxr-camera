// SPDX-License-Identifier: Apache-2.0
// Stills writer/reader: round trip, byte-level structure, decoder acceptance,
// third-party MPO, truncation and damaged-MPF robustness.
#include "dxrmedia/stills.h"
#include "dxrmedia/xmp.h"
#include "test_meta.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <cstring>
#include <random>
#include <type_traits>

using namespace dxrmedia;

namespace {

const int W = 320, H = 180;

struct Decoded {
	int w = 0, h = 0, c = 0;
	std::vector<uint8_t> px;
	bool ok() const { return w > 0; }
};

Decoded decode(const uint8_t* p, size_t n) {
	Decoded d;
	unsigned char* q = stbi_load_from_memory(p, (int)n, &d.w, &d.h, &d.c, 0);
	if (!q) { d.w = 0; return d; }
	d.px.assign(q, q + (size_t)d.w * d.h * d.c);
	stbi_image_free(q);
	return d;
}

Decoded decode(const std::vector<uint8_t>& v) { return decode(v.data(), v.size()); }

uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

// Offset of the TIFF header inside image 0's APP2 MPF segment, or 0.
size_t mpf_tiff_base(const std::vector<uint8_t>& f) {
	size_t pos = 2;
	while (pos + 4 <= f.size() && f[pos] == 0xFF && f[pos + 1] != 0xDA) {
		const size_t len = ((size_t)f[pos + 2] << 8) | f[pos + 3];
		if (f[pos + 1] == 0xE2 && std::memcmp(&f[pos + 4], "MPF\0", 4) == 0) return pos + 8;
		pos += 2 + len;
	}
	return 0;
}

// Order of APP segments before SOS in image 0.
std::vector<std::string> app_order(const std::vector<uint8_t>& f, size_t start = 0) {
	std::vector<std::string> o;
	size_t pos = start + 2;
	while (pos + 4 <= f.size() && f[pos] == 0xFF && f[pos + 1] != 0xDA) {
		const size_t len = ((size_t)f[pos + 2] << 8) | f[pos + 3];
		const uint8_t m = f[pos + 1];
		std::string tag;
		if (m == 0xE0) tag = "APP0";
		else if (m == 0xE1 && std::memcmp(&f[pos + 4], "Exif", 4) == 0) tag = "EXIF";
		else if (m == 0xE1) tag = "XMP";
		else if (m == 0xE2 && std::memcmp(&f[pos + 4], "MPF", 3) == 0) tag = "MPF";
		if (!tag.empty()) o.push_back(tag);
		pos += 2 + len;
	}
	return o;
}

// A third-party MPO built by hand: no EXIF, no XMP, little-endian MPF, two images.
std::vector<uint8_t> foreign_mpo(const std::vector<uint8_t>& l, const std::vector<uint8_t>& r) {
	auto p16 = [](std::vector<uint8_t>& o, uint16_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); };
	auto p32 = [&](std::vector<uint8_t>& o, uint32_t v) { p16(o, (uint16_t)v); p16(o, (uint16_t)(v >> 16)); };
	auto build = [&](uint32_t size0, uint32_t off1, uint32_t size1) {
		std::vector<uint8_t> t = {'I', 'I', 42, 0, 8, 0, 0, 0};
		p16(t, 3);
		p16(t, 0xB000); p16(t, 7); p32(t, 4); t.insert(t.end(), {'0', '1', '0', '0'});
		p16(t, 0xB001); p16(t, 4); p32(t, 1); p32(t, 2);
		p16(t, 0xB002); p16(t, 7); p32(t, 32); p32(t, 8 + 2 + 36 + 4);
		p32(t, 0);
		p32(t, 0x20020002); p32(t, size0); p32(t, 0); p32(t, 0);
		p32(t, 0x00020002); p32(t, size1); p32(t, off1); p32(t, 0);
		std::vector<uint8_t> seg = {0xFF, 0xE2, 0, 0, 'M', 'P', 'F', 0};
		seg.insert(seg.end(), t.begin(), t.end());
		seg[2] = (uint8_t)((seg.size() - 2) >> 8);
		seg[3] = (uint8_t)(seg.size() - 2);
		return seg;
	};
	const size_t segSize = build(0, 0, 0).size();
	const uint32_t size0 = (uint32_t)(l.size() + segSize);
	const uint32_t tiffBase = 2 + 8;
	std::vector<uint8_t> seg = build(size0, size0 - tiffBase, (uint32_t)r.size());
	std::vector<uint8_t> out = {0xFF, 0xD8};
	out.insert(out.end(), seg.begin(), seg.end());
	out.insert(out.end(), l.begin() + 2, l.end());
	out.insert(out.end(), r.begin(), r.end());
	return out;
}

void full_file() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	const auto D = make_jpeg(W / 4, H / 4, 0, 1, 95);
	const auto RL = make_jpeg(W + 16, H + 12, 3), RR = make_jpeg(W + 16, H + 12, 11);
	StillInputs in;
	in.left = L;
	in.right = R;
	in.disparityMap = D;
	in.rawLeft = RL;
	in.rawRight = RR;
	const StillMeta meta = full_meta();
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_still(in, meta, f, &err), err);
	write_file(out_path("dxr_full.jpg"), f);

	// Structure: SOI, EXIF, XMP, MPF first; the stb JFIF APP0 is gone.
	CHECK(f[0] == 0xFF && f[1] == 0xD8);
	const auto order = app_order(f);
	CHECK(order.size() == 3 && order[0] == "EXIF" && order[1] == "XMP" && order[2] == "MPF");

	// MPF index by hand (big-endian, as written): offsets point at SOI markers.
	const size_t tb = mpf_tiff_base(f);
	CHECK(tb > 0);
	CHECK(f[tb] == 'M' && f[tb + 1] == 'M');
	const uint32_t ifd = be32(&f[tb + 4]);
	const uint16_t cnt = (uint16_t)((f[tb + ifd] << 8) | f[tb + ifd + 1]);
	uint32_t numImages = 0, entOff = 0, entBytes = 0;
	std::string ver;
	for (uint16_t i = 0; i < cnt; ++i) {
		const uint8_t* e = &f[tb + ifd + 2 + i * 12];
		const uint16_t tag = (uint16_t)((e[0] << 8) | e[1]);
		if (tag == 0xB000) ver.assign(reinterpret_cast<const char*>(e + 8), 4);
		if (tag == 0xB001) numImages = be32(e + 8);
		if (tag == 0xB002) { entBytes = be32(e + 4); entOff = be32(e + 8); }
	}
	CHECK(ver == "0100");
	CHECK(numImages == 5);
	CHECK(entBytes == 5 * 16);
	const uint32_t attrs[5] = {0x20020002, 0x00020002, 0, 0, 0};
	uint64_t expectNext = 0;
	for (uint32_t i = 0; i < numImages && entOff; ++i) {
		const uint8_t* e = &f[tb + entOff + i * 16];
		const uint32_t attr = be32(e), size = be32(e + 4), off = be32(e + 8);
		CHECK(attr == attrs[i]);
		CHECK(be32(e + 12) == 0);  // dependent image entries
		const uint64_t fo = i == 0 ? 0 : tb + off;
		if (i == 0) CHECK(off == 0);
		CHECK(fo == expectNext);  // images are contiguous, in index order
		CHECK(fo + size <= f.size());
		CHECK(f[fo] == 0xFF && f[fo + 1] == 0xD8);
		CHECK(f[fo + size - 2] == 0xFF && f[fo + size - 1] == 0xD9);
		// Image 1+ carries its own MPF APP2 (attribute IFD) right after SOI.
		if (i > 0) {
			std::vector<uint8_t> one(f.begin() + (long)fo, f.begin() + (long)(fo + size));
			const auto o = app_order(one);
			CHECK(!o.empty() && o[0] == "MPF");
			CHECK(std::find(o.begin(), o.end(), "XMP") == o.end());
		}
		expectNext = fo + size;
	}
	CHECK(expectNext == f.size());

	// A standard decoder opens the file as the LEFT view.
	const Decoded whole = decode(f), left = decode(L), right = decode(R);
	CHECK(whole.ok() && whole.w == W && whole.h == H);
	CHECK(whole.px == left.px);  // entropy data untouched -> bit-identical decode

	// Reader round trip.
	const StillFile r = read_still(Bytes(f));
	CHECK_MSG(r.status == ReadStatus::Ours, r.error);
	CHECK(r.warnings.empty());
	CHECK(r.hasExif && r.hasXmp && r.hasMpf);
	CHECK(r.images.size() == 5);
	CHECK(r.meta.stereo.version == 1);
	CHECK(r.meta.stereo.layout == "mpf-pair");
	CHECK(r.meta.stereo.disparityMapIndex == 2);
	CHECK(r.meta.stereo.rawIndex == 3);
	check_stereo_equal(meta.stereo, r.meta.stereo);
	check_exif_equal(meta.exif, r.meta.exif);
	CHECK(r.meta.exif.userComment == "DisplayXR stereo v1; rear");
	CHECK(r.right() && r.disparityMap() && r.rawLeft() && r.rawRight());
	if (r.right() && r.disparityMap() && r.rawLeft() && r.rawRight()) {
		const Decoded rr = decode(f.data() + r.right()->offset, r.right()->size);
		CHECK(rr.ok() && rr.px == right.px);
		const Decoded dd = decode(f.data() + r.disparityMap()->offset, r.disparityMap()->size);
		CHECK(dd.ok() && dd.w == W / 4 && dd.px == decode(D).px);  // stb writes 3-component JPEGs even from grey
		const Decoded a = decode(f.data() + r.rawLeft()->offset, r.rawLeft()->size);
		const Decoded b = decode(f.data() + r.rawRight()->offset, r.rawRight()->size);
		CHECK(a.ok() && a.px == decode(RL).px);
		CHECK(b.ok() && b.px == decode(RR).px);
	}

	// Truncation at every length: never Ours/NotOurs, never a crash.
	int bad = 0;
	for (size_t n = 0; n < f.size(); n += (n < 4096 ? 1 : 7)) {
		const StillFile t = read_still(Bytes(f.data(), n));
		if (t.status != ReadStatus::Invalid || t.error.empty()) ++bad;
	}
	CHECK_MSG(bad == 0, std::to_string(bad) + " truncated lengths not rejected");
}

void raw_without_disparity() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	in.rawLeft = L;
	in.rawRight = R;
	std::vector<uint8_t> f;
	CHECK(write_still(in, full_meta(), f));
	const StillFile r = read_still(Bytes(f));
	CHECK(r.status == ReadStatus::Ours && r.images.size() == 4);
	CHECK(!r.meta.stereo.disparityMapIndex && r.meta.stereo.rawIndex == 2);
	CHECK(r.disparityMap() == nullptr && r.rawLeft() && r.rawRight());
}

void minimal_pair() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	StillMeta m;  // nothing known
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_still(in, m, f, &err), err);
	write_file(out_path("dxr_pair_minimal.jpg"), f);
	const StillFile r = read_still(Bytes(f));
	CHECK(r.status == ReadStatus::Ours && r.images.size() == 2);
	CHECK(!r.meta.stereo.convergence && !r.meta.stereo.baselineMm && r.meta.exif.make.empty());
	// Eye size filled from the JPEG frame header when not given.
	CHECK(r.meta.stereo.eyeWidth == W && r.meta.stereo.eyeHeight == H);
	CHECK(r.meta.exif.pixelXDimension == (uint32_t)W && r.meta.exif.pixelYDimension == (uint32_t)H);
	{
		StillMeta wrong;
		wrong.exif.pixelXDimension = 9999;  // overridden by the stored size
		std::vector<uint8_t> g;
		CHECK(write_still(in, wrong, g));
		CHECK(read_still(Bytes(g)).meta.exif.pixelXDimension == (uint32_t)W);
	}
	CHECK(r.meta.exif.userComment.empty());
	CHECK(!r.meta.stereo.disparityMapEye.size());

	// Bad input.
	StillInputs bad = in;
	bad.right = Bytes();
	CHECK(!write_still(bad, m, f, &err) && !err.empty());
	bad = in;
	bad.rawLeft = L;  // without rawRight
	CHECK(!write_still(bad, m, f, &err));
	const auto R2 = make_jpeg(W + 2, H, 8);
	bad = in;
	bad.right = R2;  // views must match in size
	CHECK(!write_still(bad, m, f, &err) && err.find("differ") != std::string::npos);
	const std::vector<uint8_t> notJpeg = {1, 2, 3, 4, 5};
	bad = in;
	bad.right = notJpeg;
	CHECK(!write_still(bad, m, f, &err));
	std::vector<uint8_t> cut(R.begin(), R.end() - 10);  // no EOI
	bad.right = cut;
	CHECK(!write_still(bad, m, f, &err));
	StillMeta huge;
	huge.stereo.calibrationJson = "\"" + std::string(70000, 'x') + "\"";
	CHECK(!write_still(in, huge, f, &err) && err.find("64 KB") != std::string::npos);
}

void sbs() {
	const auto S = make_jpeg(2 * W, H, 0);
	StillMeta m = full_meta();
	m.stereo.disparityMapIndex = 9;  // must be dropped
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_sbs_still(Bytes(S), m, f, &err), err);
	write_file(out_path("dxr_sbs.jpg"), f);
	const auto order = app_order(f);
	CHECK(order.size() == 2 && order[0] == "EXIF" && order[1] == "XMP");
	const Decoded d = decode(f);
	CHECK(d.ok() && d.w == 2 * W && d.px == decode(S).px);
	const StillFile r = read_still(Bytes(f));
	CHECK_MSG(r.status == ReadStatus::Ours, r.error);
	CHECK(!r.hasMpf && r.images.size() == 1 && r.images[0].size == f.size());
	CHECK(r.meta.stereo.layout == "sbs-lr");
	CHECK(!r.meta.stereo.disparityMapIndex && r.meta.stereo.disparityMapEye.empty());
	CHECK(r.meta.stereo.eyeWidth == W);
	CHECK(r.right() == nullptr);
	// EXIF = stored size (both eyes), even though the caller passed one eye.
	CHECK(r.meta.exif.pixelXDimension == (uint32_t)(2 * W) && r.meta.exif.pixelYDimension == (uint32_t)H);
	{
		std::vector<uint8_t> g;
		CHECK(write_sbs_still(Bytes(S), StillMeta(), g));
		const StillFile q = read_still(Bytes(g));
		CHECK(q.meta.stereo.eyeWidth == W && q.meta.stereo.eyeHeight == H);
		CHECK(q.meta.exif.pixelXDimension == (uint32_t)(2 * W));
	}
	m.exif.pixelXDimension = 2 * W;
	check_exif_equal(m.exif, r.meta.exif);
	// Truncated SBS.
	CHECK(read_still(Bytes(f.data(), f.size() - 1)).status == ReadStatus::Invalid);
	CHECK(read_still(Bytes(f.data(), 300)).status == ReadStatus::Invalid);
}

void third_party() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	const auto mpo = foreign_mpo(L, R);
	write_file(out_path("thirdparty.mpo"), mpo);
	const StillFile r = read_still(Bytes(mpo));
	CHECK_MSG(r.status == ReadStatus::NotOurs, r.error);
	CHECK(r.hasMpf && !r.hasXmp && r.images.size() == 2);
	CHECK(r.right() && r.right()->size == R.size());
	if (r.right()) CHECK(decode(mpo.data() + r.right()->offset, r.right()->size).px == decode(R).px);

	const StillFile plain = read_still(Bytes(L));
	CHECK(plain.status == ReadStatus::NotOurs && !plain.hasMpf && plain.images.size() == 1);

	// A file with XMP but not ours (no dxr:Version) is NotOurs too.
	StillMeta m;
	std::vector<uint8_t> f;
	CHECK(write_sbs_still(Bytes(L), m, f));
	const std::string sig = "dxr:Version=\"1\"";
	auto it = std::search(f.begin(), f.end(), sig.begin(), sig.end());
	CHECK(it != f.end());
	if (it != f.end()) std::memcpy(&*it, "dxr:Vxxxxxx=\"1\"", sig.size());
	CHECK(read_still(Bytes(f)).status == ReadStatus::NotOurs);

	const std::vector<uint8_t> junk = {0x89, 'P', 'N', 'G', 0, 0};
	CHECK(read_still(Bytes(junk)).status == ReadStatus::Invalid);
	CHECK(read_still(Bytes()).status == ReadStatus::Invalid);
}

void damaged_mpf() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	std::vector<uint8_t> f;
	CHECK(write_still(in, full_meta(), f));
	const size_t tb = mpf_tiff_base(f);
	const uint32_t ifd = be32(&f[tb + 4]);
	uint32_t entOff = 0;
	const uint16_t cnt = (uint16_t)((f[tb + ifd] << 8) | f[tb + ifd + 1]);
	for (uint16_t i = 0; i < cnt; ++i) {
		const uint8_t* e = &f[tb + ifd + 2 + i * 12];
		if (((e[0] << 8) | e[1]) == 0xB002) entOff = be32(e + 8);
	}
	auto with = [&](size_t at, uint32_t v) {
		std::vector<uint8_t> g = f;
		g[at] = (uint8_t)(v >> 24); g[at + 1] = (uint8_t)(v >> 16); g[at + 2] = (uint8_t)(v >> 8); g[at + 3] = (uint8_t)v;
		return g;
	};
	const size_t e1 = tb + entOff + 16;
	const uint32_t size1 = be32(&f[e1 + 4]), off1 = be32(&f[e1 + 8]);
	CHECK(read_still(with(e1 + 8, off1 + 1)).status == ReadStatus::Invalid);      // not at SOI
	CHECK(read_still(with(e1 + 8, 0xFFFFFFF0u)).status == ReadStatus::Invalid);   // way out
	CHECK(read_still(with(e1 + 4, size1 + 100)).status == ReadStatus::Invalid);   // past EOF
	CHECK(read_still(with(e1 + 4, size1 - 40)).status == ReadStatus::Invalid);    // misses EOI
	CHECK(read_still(with(e1 + 8, 0)).status == ReadStatus::Invalid);
	CHECK(read_still(with(tb + 4, 0x7FFFFFFF)).status == ReadStatus::Invalid);    // IFD offset
	{
		std::vector<uint8_t> g = f;
		g[tb] = 'X';  // byte order
		CHECK(read_still(Bytes(g)).status == ReadStatus::Invalid);
	}
	// Random corruption of the header area (EXIF, XMP, MPF): no crash, and a
	// result that claims success must still have in-bounds spans.
	std::mt19937 rng(12345);
	const size_t sos = [&] {
		size_t pos = 2;
		while (f[pos + 1] != 0xDA) pos += 2 + (((size_t)f[pos + 2] << 8) | f[pos + 3]);
		return pos;
	}();
	int inconsistent = 0;
	for (int it = 0; it < 20000; ++it) {
		std::vector<uint8_t> g = f;
		const int flips = 1 + (int)(rng() % 4);
		for (int k = 0; k < flips; ++k) g[2 + rng() % (sos - 2)] = (uint8_t)rng();
		if (rng() % 4 == 0) g.resize(rng() % g.size());
		const StillFile r = read_still(Bytes(g));
		if (r.status != ReadStatus::Invalid)
			for (const auto& s : r.images)
				if (s.offset + s.size > g.size()) ++inconsistent;
	}
	CHECK(inconsistent == 0);
}

// Review item 3: a view of a temporary vector must not compile.
static_assert(!std::is_constructible<Bytes, std::vector<uint8_t>&&>::value, "Bytes from a temporary dangles");
static_assert(!std::is_convertible<std::vector<uint8_t>&&, Bytes>::value, "Bytes from a temporary dangles");
static_assert(!std::is_assignable<Bytes&, std::vector<uint8_t>&&>::value, "Bytes from a temporary dangles");
static_assert(std::is_constructible<Bytes, std::vector<uint8_t>&>::value, "lvalue views stay possible");

// Review item 2: progressive JPEGs with RSTn and COM segments that contain FF D9.
void progressive_com() {
	const auto L = read_file(std::string(DXRMEDIA_FIXTURES) + "/prog_rst_com_l.jpg");
	const auto R = read_file(std::string(DXRMEDIA_FIXTURES) + "/prog_rst_com_r.jpg");
	CHECK(!L.empty() && !R.empty());
	if (L.empty() || R.empty()) return;
	auto fromFirstSos = [](const std::vector<uint8_t>& j) {
		for (size_t i = 2; i + 1 < j.size(); ++i)
			if (j[i] == 0xFF && j[i + 1] == 0xDA) return std::vector<uint8_t>(j.begin() + (long)i, j.end());
		return std::vector<uint8_t>();
	};
	StillInputs in;
	in.left = L;
	in.right = R;
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_still(in, StillMeta(), f, &err), err);
	const StillFile r = read_still(f);
	CHECK_MSG(r.status == ReadStatus::Ours, r.error);
	CHECK(r.images.size() == 2);
	if (r.images.size() == 2) {
		// Every scan, RST and COM survives: each image ends with the input's bytes from
		// its first SOS through its real EOI.
		const std::vector<uint8_t> tl = fromFirstSos(L), tr = fromFirstSos(R);
		const std::vector<uint8_t> i0(f.begin(), f.begin() + (long)r.images[0].size);
		const std::vector<uint8_t> i1(f.begin() + (long)r.images[1].offset, f.end());
		CHECK(i0.size() >= tl.size() && std::equal(tl.begin(), tl.end(), i0.end() - (long)tl.size()));
		CHECK(i1.size() >= tr.size() && std::equal(tr.begin(), tr.end(), i1.end() - (long)tr.size()));
		CHECK(decode(f).px == decode(L).px);
		CHECK(decode(i1).px == decode(R).px);
	}
	std::vector<uint8_t> sbs;
	CHECK(write_sbs_still(L, StillMeta(), sbs));
	const StillFile q = read_still(sbs);
	CHECK(q.status == ReadStatus::Ours && q.images.size() == 1 && q.images[0].size == sbs.size());
	// Truncated just after a COM's FF D9: not mistaken for a complete file.
	const std::vector<uint8_t> cut(sbs.begin(), sbs.end() - 8);
	CHECK(read_still(cut).status == ReadStatus::Invalid);
	std::vector<uint8_t> scratch;
	CHECK(!write_sbs_still(std::vector<uint8_t>(L.begin(), L.end() - 8), StillMeta(), scratch, &err));
}

// Review item 15: an Ultra HDR-like input (own MPF + gain map after EOI) is reported.
// Review item 14: a still whose strings carry characters XML 1.0 forbids still has a
// well-formed packet (third_party_readers parses it with expat).
void nasty_strings() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	StillMeta m = full_meta();
	m.stereo.facing = std::string("re\x01" "ar\x1B") + "\xFF";
	m.stereo.calibration.reset();
	m.stereo.calibrationJson = "{\"source_id\":\"x\x02" "y\"}";
	m.stereo.convergenceSource = "tap<&>\"'";
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_still(in, m, f, &err), err);
	write_file(out_path("dxr_nasty_strings.jpg"), f);
	const StillFile r = read_still(f);
	CHECK(r.status == ReadStatus::Ours);
	CHECK(r.meta.stereo.facing == "rear\xEF\xBF\xBD");
	CHECK(r.meta.stereo.convergenceSource == "tap<&>\"'");
	CHECK(r.meta.stereo.calibrationJson == "{\"source_id\":\"xy\"}");
}

void ultra_hdr_report() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8), G = make_jpeg(W / 4, H / 4, 3);
	std::vector<uint8_t> uhdr = foreign_mpo(L, G);  // primary + MPF index + gain map after EOI
	StillInputs in;
	in.left = uhdr;
	in.right = R;
	std::vector<uint8_t> f;
	StillWriteReport rep;
	std::string err;
	CHECK_MSG(write_still(in, StillMeta(), f, &err, &rep), err);
	CHECK(rep.droppedEncoderMpf && rep.droppedTrailingData && rep.warnings.size() == 2);
	CHECK(!rep.warnings.empty() && rep.warnings[0].find("left") == 0);
	const StillFile r = read_still(f);
	CHECK(r.status == ReadStatus::Ours && r.images.size() == 2);
	// A plain input reports nothing.
	in.left = L;
	CHECK(write_still(in, StillMeta(), f, &err, &rep));
	CHECK(!rep.droppedEncoderMpf && !rep.droppedTrailingData && rep.warnings.empty());
	// Zero padding after EOI is not "data".
	std::vector<uint8_t> padded = L;
	padded.resize(L.size() + 16, 0);
	in.left = padded;
	CHECK(write_still(in, StillMeta(), f, &err, &rep) && !rep.droppedTrailingData);
}

}  // namespace

int main() {
	progressive_com();
	nasty_strings();
	ultra_hdr_report();
	full_file();
	raw_without_disparity();
	minimal_pair();
	sbs();
	third_party();
	damaged_mpf();
	return test_finish("stills_test");
}
