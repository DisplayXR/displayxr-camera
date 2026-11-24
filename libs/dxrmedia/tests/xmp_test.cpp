// SPDX-License-Identifier: Apache-2.0
// XMP serialise/parse, Calibration JSON, number formatting.
#include "dxrmedia/xmp.h"
#include "json.h"
#include "test_meta.h"

#include <clocale>
#include <cmath>
#include <limits>

using namespace dxrmedia;

static void numbers() {
	CHECK(format_number(0) == "0");
	CHECK(format_number(-0.0) == "0");
	CHECK(format_number(1) == "1");
	CHECK(format_number(0.1) == "0.1");
	CHECK(format_number(-0.0125) == "-0.0125");
	CHECK(format_number(1500.5) == "1500.5");
	CHECK(format_number(1e-7) == "0.0000001");
	CHECK(format_number(std::nan("")).empty());
	CHECK(format_number(std::numeric_limits<double>::infinity()).empty());
	const double vals[] = {1.0 / 3.0, 2.0 / 3.0, 0.729296875, 3.14159265358979, 1e-12, 123456789.123,
	                       -2.5e-5, 0.1 + 0.2};
	for (double v : vals) {
		double back = 0;
		const std::string s = format_number(v);
		CHECK_MSG(parse_number(s, back) && back == v, s);
		CHECK_MSG(s.find('e') == std::string::npos && s.find(',') == std::string::npos, s);
	}
	double d = 0;
	CHECK(!parse_number("", d));
	CHECK(!parse_number("nan", d));
	CHECK(!parse_number("NaN", d));
	CHECK(!parse_number("inf", d));
	CHECK(!parse_number("1,5", d));
	CHECK(!parse_number("1.5x", d));
	CHECK(!parse_number(" 1.5", d));
	CHECK(parse_number("-1.5e-3", d) && d == -1.5e-3);

	// A decimal-comma C locale must not change the output (best effort: skip if absent).
	if (std::setlocale(LC_ALL, "de_DE.UTF-8") || std::setlocale(LC_ALL, "fr_FR.UTF-8")) {
		CHECK(format_number(0.5) == "0.5");
		CHECK(parse_number("0.5", d) && d == 0.5);
		std::setlocale(LC_ALL, "C");
	}
}

static void json_basics() {
	json::Value v;
	CHECK(json::parse(R"({"a":[1,2.5,-3e2],"b":"x\"y\\z\u00e9\ud83d\ude00","c":true,"d":null})", v));
	CHECK(v.isObject() && v.get("a") && v.get("a")->arr.size() == 3 && v.get("a")->arr[2].num == -300);
	CHECK(v.get("b") && v.get("b")->str == "x\"y\\z\xC3\xA9\xF0\x9F\x98\x80");
	json::Value back;
	CHECK(json::parse(json::write(v), back));
	CHECK(back.get("b") && back.get("b")->str == v.get("b")->str);
	CHECK(!json::parse("{", v));
	CHECK(!json::parse("{\"a\":1} x", v));
	CHECK(!json::parse("[1,]", v));
	CHECK(!json::parse(std::string(200, '['), v));  // depth limit, no stack overflow
	CHECK(!json::parse("\"\\ud800\"", v));
}

static void calibration() {
	const Calibration c = full_calibration();
	const std::string j = calibration_to_json(c);
	CHECK(j.find('\n') == std::string::npos);
	Calibration back;
	CHECK(calibration_from_json(j, back));
	check_calibration_equal(c, back);

	Calibration partial;
	partial.source = "factory";
	CHECK(calibration_from_json(calibration_to_json(partial), back));
	CHECK(!back.raw && !back.rectified && back.source == "factory");

	CHECK(!calibration_from_json("not json", back));
	CHECK(!calibration_from_json("[1,2]", back));
	// Wrong types are ignored, not fatal.
	CHECK(calibration_from_json(R"({"raw":{"size":"big","left":{"fx":"1"}},"source":5})", back));
	CHECK(back.raw && back.raw->size[0] == 0 && back.raw->left.fx == 0 && back.source.empty());
}

static void xmp_roundtrip() {
	StereoMeta m = full_meta().stereo;
	m.layout = "mpf-pair";
	m.disparityMapIndex = 2;
	m.rawIndex = 3;
	const std::string p = xmp_serialize(m);
	CHECK(p.compare(0, 9, "<?xpacket") == 0);
	CHECK(p.find("xmlns:dxr=\"http://ns.displayxr.org/stereo/1.0/\"") != std::string::npos);
	CHECK(p.find("dxr:Version=\"1\"") != std::string::npos);
	CHECK(p.find("dxr:Convergence=\"0.0125\"") != std::string::npos);
	CHECK(p.size() < 65000);
	StereoMeta back;
	CHECK(xmp_parse(p, back));
	CHECK(back.version == 1);
	CHECK(back.layout == "mpf-pair");
	CHECK(back.disparityMapIndex == 2);
	CHECK(back.rawIndex == 3);
	check_stereo_equal(m, back);
	CHECK(back.calibrationJson == calibration_to_json(*m.calibration));

	// Absent stays absent.
	StereoMeta empty;
	const std::string pe = xmp_serialize(empty);
	CHECK(pe.find("Convergence") == std::string::npos);
	CHECK(xmp_parse(pe, back));
	CHECK(back.version == 1 && !back.convergence && !back.eyeWidth && back.layout.empty() && !back.calibration);

	// Non-finite numbers are dropped (FORMAT.md 0: never NaN).
	StereoMeta bad;
	bad.convergence = std::nan("");
	CHECK(xmp_serialize(bad).find("Convergence") == std::string::npos);

	// Verbatim calibration JSON passes through when no struct is given.
	StereoMeta raw;
	raw.calibrationJson = R"({"source":"factory","extra":{"k":[1,2]}})";
	CHECK(xmp_parse(xmp_serialize(raw), back));
	CHECK(back.calibrationJson == raw.calibrationJson);
	CHECK(back.calibration && back.calibration->source == "factory");
}

static void xmp_foreign_forms() {
	// Element form with a different prefix, as exiftool writes after editing.
	const std::string p =
	    "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?>\n"
	    "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>\n"
	    " <rdf:Description rdf:about='' xmlns:st='http://ns.displayxr.org/stereo/1.0/'>\n"
	    "  <st:Version>1</st:Version>\n"
	    "  <st:Layout>sbs-lr</st:Layout>\n"
	    "  <st:Rectified>True</st:Rectified>\n"
	    "  <st:Convergence> 0.02 </st:Convergence>\n"
	    "  <st:Calibration>{&quot;source&quot;:&quot;factory&quot;}</st:Calibration>\n"
	    "  <!-- <st:BaselineMm>99</st:BaselineMm> -->\n"
	    " </rdf:Description>\n"
	    " <rdf:Description rdf:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:CreatorTool='x'/>\n"
	    "</rdf:RDF></x:xmpmeta><?xpacket end='w'?>";
	StereoMeta m;
	CHECK(xmp_parse(p, m));
	CHECK(m.version == 2 - 1);
	CHECK(m.layout == "sbs-lr");
	CHECK(m.rectified == true);
	CHECK(m.convergence == 0.02);
	CHECK(!m.baselineMm);  // inside a comment
	CHECK(m.calibration && m.calibration->source == "factory");

	// Not ours: no dxr namespace / no Version.
	StereoMeta n;
	CHECK(!xmp_parse("<x:xmpmeta xmlns:x='adobe:ns:meta/'/>", n));
	CHECK(!xmp_parse("<a xmlns:dxr='http://ns.displayxr.org/stereo/1.0/' dxr:Layout='sbs-lr'/>", n));
	// A future version: known attributes still read.
	CHECK(xmp_parse("<a xmlns:d='http://ns.displayxr.org/stereo/1.0/' d:Version='7' d:BaselineMm='30' d:NewThing='x'/>", n));
	CHECK(n.version == 7 && n.baselineMm == 30.0);
	// Garbage never crashes.
	const char* junk[] = {"", "<", "<<<>>>", "<a b=", "<a b='", "<a xmlns:dxr='http://ns.displayxr.org/stereo/1.0/' dxr:Version='1",
	                      "&#xFFFFFFFF;", "<dxr:Version>", "<a xmlns:dxr='http://ns.displayxr.org/stereo/1.0/'><dxr:Version>1"};
	for (const char* j : junk) {
		StereoMeta z;
		xmp_parse(j, z);
	}
	// Bad values are ignored, not fatal.
	CHECK(xmp_parse("<a xmlns:d='http://ns.displayxr.org/stereo/1.0/' d:Version='1' d:Convergence='NaN' d:EyeWidth='1e3' d:Rectified='yes'/>", n));
	CHECK(!n.convergence && !n.eyeWidth && !n.rectified);
}

int main() {
	numbers();
	json_basics();
	calibration();
	xmp_roundtrip();
	xmp_foreign_forms();
	return test_finish("xmp_test");
}
