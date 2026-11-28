// SPDX-License-Identifier: Apache-2.0
// The shareable copy (FORMAT.md 1.6): strip_calibration / rewrite_still_xmp /
// xmp_remove_field. Every result is read back with the dxrmedia reader and every
// image is decoded; MPF must stay valid whichever side of the MPF segment the XMP
// segment sits on and in either TIFF byte order.
#include "dxrmedia/stills.h"
#include "dxrmedia/xmp.h"
#include "test_meta.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <cstring>

using namespace dxrmedia;

namespace {

const int W = 320, H = 180;

std::vector<uint8_t> decode(const uint8_t* p, size_t n, int* w = nullptr) {
	int x = 0, y = 0, c = 0;
	unsigned char* q = stbi_load_from_memory(p, (int)n, &x, &y, &c, 0);
	if (!q) return {};
	std::vector<uint8_t> px(q, q + (size_t)x * y * c);
	stbi_image_free(q);
	if (w) *w = x;
	return px;
}

std::vector<uint8_t> image(const std::vector<uint8_t>& f, const ImageSpan& s) {
	return std::vector<uint8_t>(f.begin() + (long)s.offset, f.begin() + (long)(s.offset + s.size));
}

// The APP1 Exif segment of image 0 (its bytes), or empty.
std::vector<uint8_t> exif_segment(const std::vector<uint8_t>& f) {
	size_t pos = 2;
	while (pos + 4 <= f.size() && f[pos] == 0xFF && f[pos + 1] != 0xDA) {
		const size_t len = ((size_t)f[pos + 2] << 8) | f[pos + 3];
		if (f[pos + 1] == 0xE1 && std::memcmp(&f[pos + 4], "Exif\0\0", 6) == 0)
			return std::vector<uint8_t>(f.begin() + (long)pos, f.begin() + (long)(pos + 2 + len));
		pos += 2 + len;
	}
	return {};
}

// Everything the stripped copy must keep: the original's fields minus Calibration.
StereoMeta without_calibration(StereoMeta m) {
	m.calibration.reset();
	m.calibrationJson.clear();
	return m;
}

void check_stripped(const std::vector<uint8_t>& orig, const std::vector<uint8_t>& out, const char* what) {
	std::fprintf(stderr, "  [%s]\n", what);
	const StillFile a = read_still(orig);
	const StillFile b = read_still(out);
	CHECK_MSG(b.status == ReadStatus::Ours, b.error);
	CHECK(b.hasMpf == a.hasMpf && b.hasExif == a.hasExif);
	CHECK(b.images.size() == a.images.size());
	CHECK(b.warnings.size() == a.warnings.size());
	// Calibration is gone, in every form.
	CHECK(!b.meta.stereo.calibration.has_value());
	CHECK(b.meta.stereo.calibrationJson.empty());
	std::string rest;
	CHECK(xmp_remove_field(b.xmpPacket, "Calibration", rest) == 0);
	CHECK(b.xmpPacket.find("dxr:Calibration=") == std::string::npos);
	CHECK(b.xmpPacket.find("st:Calibration>") == std::string::npos);
	CHECK(b.xmpPacket.find("radtan") == std::string::npos);  // the lens model inside the JSON
	// Every other dxr field intact, and the stills-only indices too.
	check_stereo_equal(without_calibration(a.meta.stereo), b.meta.stereo);
	CHECK(b.meta.stereo.version == a.meta.stereo.version);
	CHECK(b.meta.stereo.layout == a.meta.stereo.layout);
	CHECK(b.meta.stereo.disparityMapIndex == a.meta.stereo.disparityMapIndex);
	CHECK(b.meta.stereo.rawIndex == a.meta.stereo.rawIndex);
	CHECK(b.meta.stereo.calibrationSource == a.meta.stereo.calibrationSource);
	// EXIF: same bytes.
	CHECK(exif_segment(out) == exif_segment(orig));
	// Every image decodes to the same pixels; the images after the first are the same bytes.
	for (size_t i = 0; i < a.images.size() && i < b.images.size(); ++i) {
		const auto x = image(orig, a.images[i]), y = image(out, b.images[i]);
		const auto px = decode(x.data(), x.size()), py = decode(y.data(), y.size());
		CHECK_MSG(!py.empty(), std::string(what) + ": image " + std::to_string(i) + " does not decode");
		CHECK(px == py);
		if (i > 0) CHECK(x == y);
		CHECK(b.images[i].attribute == a.images[i].attribute);
	}
	CHECK(out.size() < orig.size());
}

void full_file() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8), D = make_jpeg(W / 4, H / 4, 2, 1, 95);
	const auto RL = make_jpeg(W, H, 3), RR = make_jpeg(W, H, 11);
	StillInputs in;
	in.left = L;
	in.right = R;
	in.disparityMap = D;
	in.rawLeft = RL;
	in.rawRight = RR;
	std::vector<uint8_t> f;
	std::string err;
	CHECK_MSG(write_still(in, full_meta(), f, &err), err);
	const std::vector<uint8_t> keep = f;
	const StillFile a = read_still(f);
	CHECK(a.images.size() == 5 && a.meta.stereo.calibration.has_value());

	std::vector<uint8_t> out;
	StripReport rep;
	CHECK_MSG(strip_calibration(f, out, &err, &rep), err);
	CHECK(rep.removedCalibration);
	CHECK(rep.bytesRemoved == (int64_t)f.size() - (int64_t)out.size() && rep.bytesRemoved > 100);
	check_stripped(f, out, "full file: 5 images, XMP before MPF, big-endian MPF");
	CHECK(f == keep);  // the original is never touched
	write_file(out_path("stripped_full.jpg"), out);

	// Stripping a stripped copy changes nothing.
	std::vector<uint8_t> again;
	CHECK(strip_calibration(out, again, &err, &rep) && !rep.removedCalibration && again == out);
}

void minimal_pair() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 6);
	StillInputs in;
	in.left = L;
	in.right = R;
	StillMeta m = full_meta();
	m.stereo.disparityMapNear.reset();
	m.stereo.disparityMapFar.reset();
	m.stereo.disparityMapEye.clear();
	std::vector<uint8_t> f, out;
	std::string err;
	CHECK_MSG(write_still(in, m, f, &err), err);
	CHECK_MSG(strip_calibration(f, out, &err), err);
	check_stripped(f, out, "pair only");
	// A still without calibration at all: copied as is.
	m.stereo.calibration.reset();
	m.stereo.calibrationSource = "none";
	CHECK(write_still(in, m, f, &err));
	StripReport rep;
	CHECK(strip_calibration(f, out, &err, &rep) && !rep.removedCalibration && out == f);
}

// An exiftool-style packet: element form, another prefix for the dxr namespace.
void element_form() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	std::vector<uint8_t> f, g, out;
	std::string err;
	CHECK(write_still(in, full_meta(), f, &err));
	const std::string json = cal_json(full_calibration());
	std::string esc;
	for (char c : json) esc += c == '"' ? std::string("&quot;") : c == '&' ? std::string("&amp;") : c == '<' ? std::string("&lt;") : std::string(1, c);
	const std::string packet =
	    "<?xpacket begin='\xEF\xBB\xBF' id='W5M0MpCehiHzreSzNTczkc9d'?>\n"
	    "<x:xmpmeta xmlns:x='adobe:ns:meta/'>\n<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>\n"
	    " <rdf:Description rdf:about='' xmlns:st='http://ns.displayxr.org/stereo/1.0/' xmlns:o='urn:other'>\n"
	    "  <st:Version>1</st:Version>\n  <st:Layout>mpf-pair</st:Layout>\n  <st:BaselineMm>24.97</st:BaselineMm>\n"
	    "  <st:CalibrationSource>measured</st:CalibrationSource>\n"
	    "  <st:Calibration>" + esc + "</st:Calibration>\n"
	    "  <o:Calibration>keep me</o:Calibration>\n"
	    " </rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end='w'?>";
	CHECK_MSG(rewrite_still_xmp(f, packet, g, &err), err);
	const StillFile a = read_still(g);
	CHECK(a.status == ReadStatus::Ours && a.meta.stereo.calibration.has_value() && a.images.size() == 2);
	CHECK_MSG(strip_calibration(g, out, &err), err);
	check_stripped(g, out, "element form, prefix st");
	const StillFile b = read_still(out);
	CHECK(b.xmpPacket.find("<o:Calibration>keep me</o:Calibration>") != std::string::npos);
	CHECK(b.meta.stereo.baselineMm && *b.meta.stereo.baselineMm == 24.97);
}

// A little-endian MPF whose XMP segment comes AFTER the MPF segment: the images
// after the first move relative to the MPF header, so their offsets must move.
void xmp_after_mpf_little_endian() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8);
	std::string packet;
	StereoMeta sm = full_meta().stereo;
	sm.layout = "mpf-pair";
	CHECK(xmp_serialize(sm, packet));
	std::vector<uint8_t> xmp = {0xFF, 0xE1, 0, 0};
	const char sig[] = "http://ns.adobe.com/xap/1.0/";
	xmp.insert(xmp.end(), sig, sig + sizeof(sig));
	xmp.insert(xmp.end(), packet.begin(), packet.end());
	xmp[2] = (uint8_t)((xmp.size() - 2) >> 8);
	xmp[3] = (uint8_t)(xmp.size() - 2);

	auto p16 = [](std::vector<uint8_t>& o, uint16_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); };
	auto p32 = [&](std::vector<uint8_t>& o, uint32_t v) { p16(o, (uint16_t)v); p16(o, (uint16_t)(v >> 16)); };
	auto mpf = [&](uint32_t size0, uint32_t off1, uint32_t size1) {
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
	const size_t mpfSize = mpf(0, 0, 0).size();
	const uint32_t size0 = (uint32_t)(2 + mpfSize + xmp.size() + L.size() - 2);
	const uint32_t tiffBase = 2 + 8;
	const auto seg = mpf(size0, size0 - tiffBase, (uint32_t)R.size());
	std::vector<uint8_t> f = {0xFF, 0xD8};
	f.insert(f.end(), seg.begin(), seg.end());
	f.insert(f.end(), xmp.begin(), xmp.end());
	f.insert(f.end(), L.begin() + 2, L.end());
	f.insert(f.end(), R.begin(), R.end());
	const StillFile a = read_still(f);
	CHECK_MSG(a.status == ReadStatus::Ours && a.images.size() == 2, a.error);

	std::vector<uint8_t> out;
	std::string err;
	CHECK_MSG(strip_calibration(f, out, &err), err);
	check_stripped(f, out, "XMP after MPF, little-endian MPF");
	const StillFile b = read_still(out);
	CHECK(b.images.size() == 2 && b.images[1].offset == a.images[1].offset - (f.size() - out.size()));
}

// The gallery upload: exactly the rectified pair, whatever the original carries.
void upload_copy() {
	const auto L = make_jpeg(W, H, 0), R = make_jpeg(W, H, 8), D = make_jpeg(W / 4, H / 4, 2, 1, 95);
	const auto RL = make_jpeg(W, H, 3), RR = make_jpeg(W, H, 11);
	StillInputs in;
	in.left = L;
	in.right = R;
	in.disparityMap = D;
	in.rawLeft = RL;
	in.rawRight = RR;
	std::vector<uint8_t> f, out;
	std::string err;
	CHECK_MSG(write_still(in, full_meta(), f, &err), err);
	const std::vector<uint8_t> keep = f;
	const StillFile a = read_still(f);
	CHECK(a.images.size() == 5 && a.meta.stereo.rawIndex && a.meta.stereo.disparityMapIndex);
	UploadCopyReport rep;
	CHECK_MSG(make_upload_copy(f, out, &err, &rep), err);
	CHECK(rep.removedCalibration && rep.imagesDropped == 3 && rep.bytesRemoved == (int64_t)(f.size() - out.size()));
	CHECK(f == keep);
	write_file(out_path("upload_copy.jpg"), out);
	const StillFile b = read_still(out);
	CHECK_MSG(b.status == ReadStatus::Ours, b.error);
	CHECK(b.hasMpf && b.hasExif && b.images.size() == 2 && b.warnings.empty());
	CHECK(b.images[0].offset == 0 && b.images[1].offset + b.images[1].size == out.size());  // no gap, nothing after
	CHECK(b.images[0].attribute == 0x20020002u && b.images[1].attribute == 0x00020002u);
	// Both views decode to the original pixels; the right view is the same bytes.
	for (size_t i = 0; i < 2; ++i) {
		const auto x = image(f, a.images[i]), y = image(out, b.images[i]);
		const auto py = decode(y.data(), y.size());
		CHECK_MSG(!py.empty(), "image " + std::to_string(i) + " does not decode");
		CHECK(decode(x.data(), x.size()) == py);
		if (i == 1) CHECK(x == y);
	}
	CHECK(!b.disparityMap() && !b.rawLeft() && !b.rawRight());
	// The dropped fields are gone; every summary field reads as before.
	const StereoMeta& m = b.meta.stereo;
	CHECK(!m.calibration && m.calibrationJson.empty());
	CHECK(!m.rawIndex && !m.disparityMapIndex && !m.disparityMapNear && !m.disparityMapFar && m.disparityMapEye.empty());
	std::string rest;
	for (const char* k : {"Calibration", "RawIndex", "DisparityMapIndex", "DisparityMapNear", "DisparityMapFar", "DisparityMapEye"})
		CHECK(xmp_remove_field(b.xmpPacket, k, rest) == 0);
	StereoMeta want = without_calibration(a.meta.stereo);
	want.disparityMapNear.reset();
	want.disparityMapFar.reset();
	want.disparityMapEye.clear();
	check_stereo_equal(want, m);
	CHECK(m.version == a.meta.stereo.version && m.layout == "mpf-pair");
	CHECK(m.eyeWidth == 320 && m.eyeHeight == 180 && m.baselineMm == a.meta.stereo.baselineMm);
	CHECK(m.convergence == a.meta.stereo.convergence && m.calibrationSource == "measured");
	check_exif_equal(a.meta.exif, b.meta.exif);
	CHECK(exif_segment(out) == exif_segment(f));
	// A pair without extras: still two images, Calibration gone.
	in.disparityMap = Bytes();
	in.rawLeft = in.rawRight = Bytes();
	StillMeta pm = full_meta();
	pm.stereo.disparityMapNear.reset();
	pm.stereo.disparityMapFar.reset();
	pm.stereo.disparityMapEye.clear();
	CHECK(write_still(in, pm, f, &err));
	CHECK_MSG(make_upload_copy(f, out, &err, &rep), err);
	CHECK(rep.imagesDropped == 0 && read_still(out).images.size() == 2 && !read_still(out).meta.stereo.calibration);
	// Refusals: a mono JPEG, a side-by-side still, a third-party file.
	std::vector<uint8_t> sbsf;
	const auto S = make_jpeg(2 * W, H, 0);
	CHECK(write_sbs_still(S, full_meta(), sbsf, &err));
	CHECK(!make_upload_copy(sbsf, out, &err) && out.empty());
	CHECK(!make_upload_copy(L, out, &err) && out.empty());
}

void refusals() {
	std::vector<uint8_t> out;
	std::string err;
	const auto L = make_jpeg(W, H, 0);
	CHECK(!strip_calibration(L, out, &err) && out.empty() && !err.empty());  // not ours
	std::vector<uint8_t> junk = {1, 2, 3, 4, 5};
	CHECK(!strip_calibration(junk, out, &err) && out.empty());              // not a JPEG
	CHECK(!rewrite_still_xmp(Bytes(L), "<x/>", out, &err));                 // no XMP segment to replace
	// A truncated file of ours: refused, never half-written.
	const auto R = make_jpeg(W, H, 8);
	StillInputs in;
	in.left = L;
	in.right = R;
	std::vector<uint8_t> f;
	CHECK(write_still(in, full_meta(), f, &err));
	f.resize(f.size() - R.size() / 2);
	CHECK(!strip_calibration(f, out, &err) && out.empty());
}

void remove_field() {
	std::string o;
	const std::string p =
	    "<r xmlns:a='http://ns.displayxr.org/stereo/1.0/' xmlns:b='urn:x'><d a:Version='1' a:Calibration='{&quot;x&quot;:1}'\n"
	    "   a:CalibrationSource='measured' b:Calibration='other'/></r>";
	CHECK(xmp_remove_field(p, "Calibration", o) == 1);
	CHECK(o == "<r xmlns:a='http://ns.displayxr.org/stereo/1.0/' xmlns:b='urn:x'><d a:Version='1'\n"
	           "   a:CalibrationSource='measured' b:Calibration='other'/></r>");
	CHECK(xmp_remove_field(o, "Calibration", o) == 0);
	CHECK(xmp_remove_field("<r a:Calibration='1'/>", "Calibration", o) == 0);  // no dxr namespace declared
	StereoMeta m;
	CHECK(xmp_remove_field(ser(full_meta().stereo), "Calibration", o) == 1);
	CHECK(xmp_parse(o, m) && !m.calibration && m.calibrationJson.empty() && m.calibrationSource == "measured");
}

}  // namespace

int main() {
	remove_field();
	full_file();
	minimal_pair();
	element_form();
	xmp_after_mpf_little_endian();
	upload_copy();
	refusals();
	return test_finish("strip_test");
}
