// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
#include "uvc_desc.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace uvcprobe {
namespace {

std::string
fmt(const char *f, ...)
{
	char b[512];
	va_list a;
	va_start(a, f);
	vsnprintf(b, sizeof b, f, a);
	va_end(a);
	return b;
}

const char *
className(uint8_t c)
{
	switch (c) {
	case 0x00: return "per interface";
	case 0x01: return "Audio";
	case 0x02: return "Communications (serial)";
	case 0x03: return "HID";
	case 0x06: return "Still Image (PTP/MTP)";
	case 0x08: return "Mass Storage";
	case 0x09: return "Hub";
	case 0x0A: return "CDC Data (serial)";
	case 0x0E: return "Video";
	case 0xEF: return "Miscellaneous";
	case 0xFE: return "Application Specific";
	case 0xFF: return "Vendor Specific";
	default: return "other";
	}
}

const char *
terminalName(uint32_t t)
{
	switch (t) {
	case 0x0100: return "USB vendor specific";
	case 0x0101: return "USB streaming";
	case 0x0200: return "input, vendor specific";
	case 0x0201: return "camera or microphone"; // same code in the video and audio classes
	case 0x0202: return "media transport or desktop microphone";
	case 0x0205: return "microphone array";
	case 0x0301: return "display or speaker";
	default: return "other";
	}
}

struct BitName {
	uint8_t bit;
	const char *name;
};
const BitName kCameraBits[] = {{0, "scanning mode"},        {1, "auto-exposure mode"},   {2, "auto-exposure priority"},
                               {3, "exposure time (abs)"},  {4, "exposure time (rel)"},  {5, "focus (abs)"},
                               {6, "focus (rel)"},          {7, "iris (abs)"},           {8, "iris (rel)"},
                               {9, "zoom (abs)"},           {10, "zoom (rel)"},          {11, "pan/tilt (abs)"},
                               {12, "pan/tilt (rel)"},      {13, "roll (abs)"},          {14, "roll (rel)"},
                               {17, "focus auto"},          {18, "privacy"},             {19, "focus simple"},
                               {20, "digital window"},      {21, "region of interest"}};
const BitName kProcBits[] = {{0, "brightness"},
                             {1, "contrast"},
                             {2, "hue"},
                             {3, "saturation"},
                             {4, "sharpness"},
                             {5, "gamma"},
                             {6, "white balance temperature"},
                             {7, "white balance component"},
                             {8, "backlight compensation"},
                             {9, "gain"},
                             {10, "power line frequency"},
                             {11, "hue auto"},
                             {12, "white balance temperature auto"},
                             {13, "white balance component auto"},
                             {14, "digital multiplier"},
                             {15, "digital multiplier limit"},
                             {16, "analog video standard"},
                             {17, "analog video lock"},
                             {18, "contrast auto"}};

template <size_t N>
std::string
bitNames(const Unit &u, const BitName (&t)[N])
{
	std::string s;
	for (unsigned b = 0; b < u.controls.size() * 8; b++) {
		if (!u.bit(b)) {
			continue;
		}
		std::string n = fmt("reserved bit %u", b);
		for (const BitName &e : t) {
			if (e.bit == b) {
				n = e.name;
			}
		}
		s += (s.empty() ? "" : ", ") + n;
	}
	return s.empty() ? "none" : s;
}

std::string
hex(const uint8_t *p, size_t n)
{
	std::string s;
	for (size_t i = 0; i < n; i++) {
		s += fmt(i ? " %02x" : "%02x", p[i]);
	}
	return s;
}

//! One descriptor. Reads past its end give 0 and mark it short.
class Desc
{
public:
	Desc(const uint8_t *p, size_t n) : p_(p), n_(n) {}
	uint8_t
	u8(size_t i)
	{
		if (i >= n_) {
			missing = true;
			return 0;
		}
		return p_[i];
	}
	uint32_t u16(size_t i) { return u8(i) | (uint32_t(u8(i + 1)) << 8); }
	uint32_t u24(size_t i) { return u16(i) | (uint32_t(u8(i + 2)) << 16); }
	uint32_t u32(size_t i) { return u16(i) | (u16(i + 2) << 16); }
	Bytes
	bytes(size_t i, size_t n)
	{
		Bytes b;
		for (size_t k = 0; k < n && i + k < n_; k++) {
			b.push_back(p_[i + k]);
		}
		if (b.size() < n) {
			missing = true;
		}
		return b;
	}
	size_t size() const { return n_; }
	const uint8_t *data() const { return p_; }
	bool missing = false;

private:
	const uint8_t *p_;
	size_t n_;
};

std::string
guidText(const uint8_t *g)
{
	return fmt("{%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x}", g[3], g[2], g[1], g[0], g[5],
	           g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

std::string
formatFromGuid(const Bytes &g)
{
	if (g.size() < 16) {
		return "unknown (truncated)";
	}
	std::string s;
	for (int i = 0; i < 4; i++) {
		if (g[i] < 0x20 || g[i] > 0x7e) {
			return guidText(g.data());
		}
		s += char(g[i]);
	}
	return s;
}

class Decoder
{
public:
	Decoded out;

	void
	device(const Bytes &b)
	{
		if (b.empty()) {
			warn("no device descriptor");
			return;
		}
		Desc d(b.data(), b.size());
		out.deviceClass = d.u8(4);
		line(0, fmt("Device: USB %x.%02x, class 0x%02x (%s), id %04x:%04x, device release %x.%02x, %u configuration(s)",
		            d.u8(3), d.u8(2), d.u8(4), className(d.u8(4)), d.u16(8), d.u16(10), d.u8(13), d.u8(12), d.u8(17)));
		if (d.u8(1) != 1) {
			warn(fmt("device descriptor has type 0x%02x, expected 0x01", d.u8(1)));
		}
		check(d, "device descriptor");
	}

	void
	config(int index, const Bytes &b)
	{
		config_ = index;
		cls_ = sub_ = proto_ = 0;
		ifaceValid_ = false;
		formatName_.clear();
		size_t off = 0;
		size_t end = b.size();
		if (b.size() >= 4) {
			size_t total = b[2] | (size_t(b[3]) << 8);
			if (total > b.size()) {
				warn(fmt("configuration %d says wTotalLength %zu but only %zu bytes were read", index, total, b.size()));
			} else if (total < b.size()) {
				warn(fmt("configuration %d says wTotalLength %zu; %zu extra bytes decoded anyway", index, total,
				         b.size() - total));
			}
		}
		if (b.empty()) {
			warn(fmt("configuration %d is empty", index));
		}
		while (off < end) {
			offset_ = off;
			if (end - off < 2) {
				warn(fmt("configuration %d: 1 stray byte at offset %zu", index, off));
				break;
			}
			size_t len = b[off];
			if (len < 2) {
				// No way to find the next descriptor after this.
				warn(fmt("configuration %d: bLength %zu at offset %zu; the remaining %zu bytes were not decoded", index, len,
				         off, end - off));
				break;
			}
			if (len > end - off) {
				warn(fmt("configuration %d: descriptor at offset %zu says %zu bytes but %zu remain (truncated)", index, off,
				         len, end - off));
				len = end - off;
			}
			Desc d(b.data() + off, len);
			one(d);
			check(d, fmt("descriptor type 0x%02x", d.u8(1)));
			off += len;
		}
	}

private:
	int config_ = 0;
	size_t offset_ = 0;
	uint8_t cls_ = 0, sub_ = 0, proto_ = 0, num_ = 0;
	bool ifaceValid_ = false;
	std::string formatName_;
	uint8_t formatIndex_ = 0;

	void line(int indent, const std::string &s) { out.lines.push_back(std::string(size_t(indent) * 2, ' ') + s); }
	void warn(const std::string &s) { out.warnings.push_back(s); }
	void
	check(const Desc &d, const std::string &what)
	{
		if (d.missing) {
			warn(fmt("configuration %d offset %zu: %s is too short (%zu bytes); missing fields read as 0", config_, offset_,
			         what.c_str(), d.size()));
		}
	}

	void
	one(Desc &d)
	{
		switch (d.u8(1)) {
		case 0x02:
			line(0, fmt("Configuration %u: %u interface(s), %u mA (USB 2 units), attributes 0x%02x", d.u8(5), d.u8(4),
			            d.u8(8) * 2, d.u8(7)));
			break;
		case 0x0B:
			line(1, fmt("Function: interfaces %u to %d, class 0x%02x (%s) subclass 0x%02x", d.u8(2), d.u8(2) + d.u8(3) - 1,
			            d.u8(4), className(d.u8(4)), d.u8(5)));
			break;
		case 0x04: interfaceDesc(d); break;
		case 0x05: endpointDesc(d); break;
		case 0x21:
			if (cls_ == 0x03) {
				line(2, fmt("HID: version %x.%02x, report descriptor %u bytes", d.u8(3), d.u8(2), d.u16(7)));
			} else if (cls_ == 0xFE) {
				line(2, "Firmware update (DFU) functional descriptor; this tool never uses it");
			} else {
				unknown(d);
			}
			break;
		case 0x24:
			if (cls_ == 0x0E && sub_ == 1) {
				videoControl(d);
			} else if (cls_ == 0x0E && sub_ == 2) {
				videoStreaming(d);
			} else if (cls_ == 0x01 && sub_ == 1) {
				audioControl(d);
			} else if (cls_ == 0x01 && sub_ == 2) {
				audioStreaming(d);
			} else {
				unknown(d);
			}
			break;
		case 0x25:
			if (cls_ == 0x0E && sub_ == 1 && d.u8(2) == 3) {
				line(3, fmt("Status interrupt: up to %u bytes per event", d.u16(3)));
			} else {
				unknown(d);
			}
			break;
		case 0x30: line(3, fmt("SuperSpeed companion: burst %u, attributes 0x%02x, %u bytes/interval", d.u8(2), d.u8(3), d.u16(4))); break;
		default: unknown(d); break;
		}
	}

	void
	unknown(Desc &d)
	{
		size_t n = d.size() < 64 ? d.size() : 64;
		line(2, fmt("Descriptor 0x%02x, %zu bytes: ", d.u8(1), d.size()) + hex(d.data(), n) + (n < d.size() ? " ..." : ""));
	}

	void
	interfaceDesc(Desc &d)
	{
		Interface i;
		i.config = config_;
		i.number = num_ = d.u8(2);
		i.alt = d.u8(3);
		i.cls = cls_ = d.u8(5);
		i.sub = sub_ = d.u8(6);
		i.proto = proto_ = d.u8(7);
		ifaceValid_ = true;
		const char *part = "";
		if (cls_ == 0x0E || cls_ == 0x01) {
			part = sub_ == 1 ? ", control" : sub_ == 2 ? ", streaming" : "";
		}
		if (cls_ == 0xFE && sub_ == 1) {
			part = ", firmware update (DFU)";
		}
		line(1, fmt("Interface %u alt %u: class 0x%02x (%s%s) subclass 0x%02x protocol 0x%02x, %u endpoint(s)", i.number,
		            i.alt, cls_, className(cls_), part, sub_, proto_, d.u8(4)));
		out.interfaces.push_back(i);
	}

	void
	endpointDesc(Desc &d)
	{
		static const char *kTypes[] = {"control", "isochronous", "bulk", "interrupt"};
		Endpoint e;
		e.address = d.u8(2);
		e.attributes = d.u8(3);
		e.maxPacket = uint16_t(d.u16(4));
		e.interval = d.u8(6);
		line(2, fmt("Endpoint 0x%02x %s %s, max packet %u x %u, interval %u", e.address, (e.address & 0x80) ? "IN" : "OUT",
		            kTypes[e.attributes & 3], e.maxPacket & 0x7FF, ((e.maxPacket >> 11) & 3) + 1, e.interval));
		if (ifaceValid_) {
			out.interfaces.back().endpoints.push_back(e);
		} else {
			warn(fmt("endpoint 0x%02x appears before any interface", e.address));
		}
	}

	void
	videoControl(Desc &d)
	{
		switch (d.u8(2)) {
		case 0x01: line(2, fmt("Video control header: UVC %x.%02x, %u streaming interface(s)", d.u8(4), d.u8(3), d.u8(11))); break;
		case 0x02: {
			uint32_t type = d.u16(4);
			line(2, fmt("Input terminal %u: type 0x%04x (%s)", d.u8(3), type, terminalName(type)));
			if (type == 0x0201) {
				Unit u;
				u.kind = UnitKind::Camera;
				u.id = d.u8(3);
				u.vcInterface = num_;
				u.controls = d.bytes(15, d.u8(14));
				line(3, fmt("optical focal length min %u max %u, ocular %u (0 = not given)", d.u16(8), d.u16(10), d.u16(12)));
				line(3, "controls: " + bitNames(u, kCameraBits) + "  [bmControls " + hex(u.controls.data(), u.controls.size()) +
				            "]");
				out.units.push_back(u);
			}
			break;
		}
		case 0x03:
			line(2, fmt("Output terminal %u: type 0x%04x (%s), fed by %u", d.u8(3), d.u16(4), terminalName(d.u16(4)), d.u8(7)));
			break;
		case 0x04: {
			Bytes src = d.bytes(5, d.u8(4));
			line(2, fmt("Selector unit %u: inputs ", d.u8(3)) + hex(src.data(), src.size()));
			break;
		}
		case 0x05: {
			Unit u;
			u.kind = UnitKind::Processing;
			u.id = d.u8(3);
			u.vcInterface = num_;
			u.controls = d.bytes(8, d.u8(7));
			line(2, fmt("Processing unit %u: fed by %u, max digital multiplier %.2f", u.id, d.u8(4), d.u16(5) / 100.0));
			line(3, "controls: " + bitNames(u, kProcBits) + "  [bmControls " + hex(u.controls.data(), u.controls.size()) + "]");
			out.units.push_back(u);
			break;
		}
		case 0x06: {
			Unit u;
			u.kind = UnitKind::Extension;
			u.id = d.u8(3);
			u.vcInterface = num_;
			Bytes g = d.bytes(4, 16);
			for (size_t i = 0; i < g.size(); i++) {
				u.guidRaw[i] = g[i];
			}
			u.guid = guidText(u.guidRaw);
			u.numControls = d.u8(20);
			unsigned pins = d.u8(21);
			Bytes src = d.bytes(22, pins);
			u.controls = d.bytes(23 + pins, d.u8(22 + pins));
			line(2, fmt("Extension unit %u: %s, %u control(s), fed by ", u.id, u.guid.c_str(), u.numControls) +
			            hex(src.data(), src.size()) + "  [bmControls " + hex(u.controls.data(), u.controls.size()) + "]");
			out.units.push_back(u);
			break;
		}
		case 0x07: line(2, fmt("Encoding unit %u: fed by %u", d.u8(3), d.u8(4))); break;
		default: unknown(d); break;
		}
	}

	void
	frameDesc(Desc &d, bool frameBased)
	{
		VideoFrame f;
		f.iface = num_;
		f.formatIndex = formatIndex_;
		f.format = formatName_.empty() ? "unknown" : formatName_;
		f.frameIndex = d.u8(3);
		f.still = d.u8(4) & 1;
		f.width = d.u16(5);
		f.height = d.u16(7);
		unsigned type = d.u8(frameBased ? 21 : 25);
		f.continuous = type == 0;
		unsigned n = type ? type : 3;
		for (unsigned i = 0; i < n; i++) {
			if (26 + size_t(i) * 4 + 4 > d.size()) {
				d.missing = true;
				break;
			}
			f.intervals.push_back(d.u32(26 + size_t(i) * 4));
		}
		std::string rates;
		for (size_t i = 0; i < f.intervals.size() && i < (f.continuous ? 2u : 255u); i++) {
			uint32_t v = f.intervals[i];
			rates += (i ? (f.continuous ? " down to " : ", ") : "") +
			         (v ? fmt("%.3g fps (%u)", 1e7 / v, v) : std::string("interval 0 (invalid)"));
		}
		line(3, fmt("Frame %u: %ux%u, ", f.frameIndex, f.width, f.height) + (rates.empty() ? "no rates" : rates) +
		            (f.still ? ", method 1 still allowed" : ""));
		out.frames.push_back(f);
	}

	void
	videoStreaming(Desc &d)
	{
		switch (d.u8(2)) {
		case 0x01: {
			StreamHeader s;
			s.iface = num_;
			s.endpoint = d.u8(6);
			s.stillMethod = d.u8(9);
			s.triggerSupport = d.u8(10);
			s.triggerUsage = d.u8(11);
			s.complete = !d.missing;
			line(2, fmt("Video input header: %u format(s), endpoint 0x%02x, output terminal %u", d.u8(3), s.endpoint, d.u8(8)));
			line(3, fmt("still capture method %u (%s), hardware trigger %s, trigger usage %u (%s)", s.stillMethod,
			            s.stillMethod == 0   ? "none"
			            : s.stillMethod == 1 ? "a frame of the running stream"
			            : s.stillMethod == 2 ? "still frame inside the video pipe"
			            : s.stillMethod == 3 ? "still frame on its own bulk pipe"
			                                 : "invalid",
			            s.triggerSupport ? "supported" : "not supported", s.triggerUsage,
			            s.triggerUsage ? "general purpose button" : "starts a still"));
			out.streams.push_back(s);
			break;
		}
		case 0x02: line(2, "Video output header (the device accepts video)"); break;
		case 0x03: {
			unsigned n = d.u8(4);
			line(2, fmt("Still image frame: endpoint 0x%02x, %u size(s)", d.u8(3), n));
			for (unsigned i = 0; i < n; i++) {
				if (5 + size_t(i) * 4 + 4 > d.size()) {
					d.missing = true;
					break;
				}
				StillSize s;
				s.iface = num_;
				s.width = d.u16(5 + size_t(i) * 4);
				s.height = d.u16(7 + size_t(i) * 4);
				line(3, fmt("%ux%u", s.width, s.height));
				out.stills.push_back(s);
			}
			break;
		}
		case 0x04:
		case 0x10:
			formatIndex_ = d.u8(3);
			formatName_ = formatFromGuid(d.bytes(5, 16));
			line(2, fmt("Format %u: %s %s, %u bits/pixel, %u frame size(s)", formatIndex_,
			            d.u8(2) == 0x04 ? "uncompressed" : "frame based", formatName_.c_str(), d.u8(21), d.u8(4)));
			break;
		case 0x06:
			formatIndex_ = d.u8(3);
			formatName_ = "MJPEG";
			line(2, fmt("Format %u: MJPEG, %u frame size(s), fixed sample size %s", formatIndex_, d.u8(4),
			            (d.u8(5) & 1) ? "yes" : "no"));
			break;
		case 0x05:
		case 0x07: frameDesc(d, false); break;
		case 0x11: frameDesc(d, true); break;
		case 0x0D:
			line(3, fmt("Color: primaries %u, transfer %u, matrix %u", d.u8(3), d.u8(4), d.u8(5)));
			break;
		case 0x0A:
		case 0x0C:
		case 0x12:
		case 0x13:
			formatIndex_ = d.u8(3);
			formatName_ = d.u8(2) == 0x13 ? "H264" : d.u8(2) == 0x0C ? "DV" : "stream";
			line(2, fmt("Format %u: %s (frames not decoded)", formatIndex_, formatName_.c_str()));
			break;
		default: unknown(d); break;
		}
	}

	void
	audioControl(Desc &d)
	{
		bool v2 = proto_ == 0x20;
		switch (d.u8(2)) {
		case 0x01: line(2, fmt("Audio control header: UAC %x.%02x", d.u8(4), d.u8(3))); break;
		case 0x02:
			line(2, fmt("Audio input terminal %u: type 0x%04x (%s), %u channel(s)", d.u8(3), d.u16(4), terminalName(d.u16(4)),
			            d.u8(v2 ? 8 : 7)));
			break;
		case 0x03: line(2, fmt("Audio output terminal %u: type 0x%04x (%s)", d.u8(3), d.u16(4), terminalName(d.u16(4)))); break;
		case 0x06: line(2, fmt("Audio feature unit %u (mute/volume), fed by %u", d.u8(3), d.u8(4))); break;
		case 0x0A:
			if (v2) {
				line(2, fmt("Audio clock source %u (rates are not in the descriptors for UAC2)", d.u8(3)));
				break;
			}
			unknown(d);
			break;
		default: unknown(d); break;
		}
	}

	void
	audioStreaming(Desc &d)
	{
		bool v2 = proto_ == 0x20;
		if (d.u8(2) == 0x01) {
			if (v2) {
				line(2, fmt("Audio stream: terminal %u, formats 0x%08x, %u channel(s)", d.u8(3), d.u32(6), d.u8(10)));
			} else {
				line(2, fmt("Audio stream: terminal %u, format tag 0x%04x%s", d.u8(3), d.u16(5), d.u16(5) == 1 ? " (PCM)" : ""));
			}
		} else if (d.u8(2) == 0x02 && v2) {
			line(2, fmt("Audio format: %u bytes/sample, %u bits; rates come from the clock source", d.u8(4), d.u8(5)));
		} else if (d.u8(2) == 0x02) {
			unsigned n = d.u8(7);
			std::string r;
			for (unsigned i = 0; i < (n ? n : 2u); i++) {
				if (8 + size_t(i) * 3 + 3 > d.size()) {
					d.missing = true;
					break;
				}
				r += fmt(i ? (n ? ", %u" : " to %u") : "%u", d.u24(8 + size_t(i) * 3));
			}
			line(2, fmt("Audio format: %u channel(s), %u bits, rates ", d.u8(4), d.u8(6)) + r + " Hz");
		} else {
			unknown(d);
		}
	}
};

} // namespace

bool
Decoded::hasVideoControl() const
{
	for (const Interface &i : interfaces) {
		if (i.cls == 0x0E && i.sub == 1) {
			return true;
		}
	}
	return false;
}

const Endpoint *
Decoded::statusEndpoint() const
{
	for (const Interface &i : interfaces) {
		if (i.cls != 0x0E || i.sub != 1) {
			continue;
		}
		for (const Endpoint &e : i.endpoints) {
			if (e.isInterruptIn()) {
				return &e;
			}
		}
	}
	return nullptr;
}

Decoded
decodeDescriptors(const Bytes &device, const std::vector<Bytes> &configs)
{
	Decoder d;
	d.device(device);
	if (configs.empty()) {
		d.out.warnings.push_back("no configuration descriptor");
	}
	for (size_t i = 0; i < configs.size(); i++) {
		d.config(int(i), configs[i]);
	}
	return d.out;
}

const char *
verdictName(Verdict v)
{
	return v == Verdict::Yes ? "YES" : v == Verdict::No ? "NO" : "UNKNOWN";
}

std::vector<Answer>
summarize(const Decoded &d)
{
	std::vector<Answer> out;
	const bool video = d.hasVideoControl();
	const bool damaged = !d.warnings.empty();
	// "Absent" is only a NO when the descriptors were read completely.
	const Verdict absent = damaged ? Verdict::Unknown : Verdict::No;
	const std::string damagedNote = damaged ? " (descriptors were incomplete or malformed)" : "";
	auto add = [&](char g, const std::string &w, Verdict v, const std::string &b) { out.push_back({g, w, v, b}); };

	struct Want {
		const char *what;
		UnitKind kind;
		std::vector<BitName> bits;
	};
	const Want wants[] = {
	    {"exposure", UnitKind::Camera, {{3, "exposure time (abs)"}, {4, "exposure time (rel)"}}},
	    {"auto-exposure mode", UnitKind::Camera, {{1, "auto-exposure mode"}}},
	    {"gain", UnitKind::Processing, {{9, "gain"}}},
	    {"focus", UnitKind::Camera, {{5, "focus (abs)"}, {6, "focus (rel)"}, {17, "focus auto"}, {19, "focus simple"}}},
	    {"white balance",
	     UnitKind::Processing,
	     {{6, "temperature"}, {7, "component"}, {12, "temperature auto"}, {13, "component auto"}}},
	    {"zoom", UnitKind::Camera, {{9, "zoom (abs)"}, {10, "zoom (rel)"}}},
	};
	for (const Want &w : wants) {
		const char *unit = w.kind == UnitKind::Camera ? "camera terminal" : "processing unit";
		std::string hits;
		bool any = false;
		for (const Unit &u : d.units) {
			if (u.kind != w.kind) {
				continue;
			}
			any = true;
			for (const BitName &b : w.bits) {
				if (u.bit(b.bit)) {
					hits += fmt("%s%s = bit %u of %s %u bmControls", hits.empty() ? "" : "; ", b.name, b.bit, unit, u.id);
				}
			}
		}
		if (!video) {
			add('a', w.what, Verdict::Unknown, "no video class control interface found" + damagedNote);
		} else if (!hits.empty()) {
			add('a', w.what, Verdict::Yes, hits);
		} else {
			add('a', w.what, absent,
			    (any ? fmt("the %s bmControls bits for it are 0", unit) : fmt("there is no %s", unit)) + damagedNote);
		}
	}

	// (b) the camera's own shutter
	if (d.streams.empty()) {
		add('b', "USB video class still capture", Verdict::Unknown, "no video streaming input header found" + damagedNote);
	}
	uint32_t vw = 0, vh = 0;
	for (const VideoFrame &f : d.frames) {
		if (uint64_t(f.width) * f.height > uint64_t(vw) * vh) {
			vw = f.width;
			vh = f.height;
		}
	}
	for (const StreamHeader &s : d.streams) {
		std::string field = fmt("bStillCaptureMethod = %u on interface %u", s.stillMethod, s.iface);
		std::string sizes;
		uint32_t sw = 0, sh = 0;
		for (const StillSize &z : d.stills) {
			if (z.iface == s.iface) {
				sizes += fmt("%s%ux%u", sizes.empty() ? "" : ", ", z.width, z.height);
				if (uint64_t(z.width) * z.height > uint64_t(sw) * sh) {
					sw = z.width;
					sh = z.height;
				}
			}
		}
		Verdict v = Verdict::Unknown;
		if (!s.complete || s.stillMethod > 3) {
			field += " (header incomplete or value invalid)";
		} else if (s.stillMethod == 0) {
			v = Verdict::No;
			field += ": none";
		} else if (s.stillMethod == 1) {
			v = Verdict::No;
			field += ": a still is just a frame of the running stream, no separate shutter";
		} else {
			v = Verdict::Yes;
			field += "; still sizes " + (sizes.empty() ? std::string("not listed") : sizes);
			if (sw && vw) {
				field += uint64_t(sw) * sh > uint64_t(vw) * vh ? "; LARGER than the biggest video size"
				                                               : "; not larger than the biggest video size";
				field += fmt(" (%ux%u)", vw, vh);
			}
		}
		add('b', "USB video class still capture", v, field);
	}
	std::string xus;
	for (const Unit &u : d.units) {
		if (u.kind == UnitKind::Extension) {
			xus += fmt("%sunit %u %s with %u control(s)", xus.empty() ? "" : "; ", u.id, u.guid.c_str(), u.numControls);
		}
	}
	add('b', "vendor extension unit", xus.empty() ? absent : Verdict::Unknown,
	    xus.empty() ? "no extension unit descriptor" + damagedNote
	                : xus + ". What the controls do is not in the descriptors; it needs the vendor's documentation");
	std::string hid, ptp, serial, vendor;
	for (const Interface &i : d.interfaces) {
		std::string n = fmt(" interface %u", i.number);
		if (i.alt) {
			continue;
		}
		if (i.cls == 0x03) {
			hid += n;
		} else if (i.cls == 0x06) {
			ptp += n;
		} else if (i.cls == 0x02 || i.cls == 0x0A) {
			serial += n;
		} else if (i.cls == 0xFF) {
			vendor += n;
		}
	}
	auto iface = [&](const char *what, const std::string &hit, const char *cls, const char *why) {
		add('b', what, hit.empty() ? absent : Verdict::Unknown,
		    hit.empty() ? fmt("no interface with class %s", cls) + damagedNote : fmt("class %s on", cls) + hit + "; " + why);
	};
	iface("HID", hid, "0x03", "the report descriptor says whether a shutter exists");
	iface("PTP/MTP", ptp, "0x06", "the channel exists; whether it accepts a capture command has to be asked");
	iface("serial port", serial, "0x02/0x0A", "commands are vendor specific");
	iface("vendor interface", vendor, "0xFF", "commands are vendor specific");

	// (c) the physical button
	const Endpoint *ep = d.statusEndpoint();
	bool trig = false;
	unsigned usage = 0;
	bool headerOk = !d.streams.empty();
	for (const StreamHeader &s : d.streams) {
		headerOk = headerOk && s.complete;
		if (s.triggerSupport && !trig) {
			trig = true;
			usage = s.triggerUsage;
		}
	}
	std::string epText = ep ? fmt("status interrupt endpoint 0x%02x present", ep->address) : "no status interrupt endpoint";
	if (trig && ep) {
		add('c', "button through the video class", Verdict::Yes,
		    fmt("bTriggerSupport = 1, bTriggerUsage = %u (%s), ", usage,
		        usage ? "general purpose button event" : "starts a still capture") +
		        epText);
	} else if (trig) {
		add('c', "button through the video class", Verdict::Unknown, "bTriggerSupport = 1 but " + epText);
	} else if (!headerOk) {
		add('c', "button through the video class", Verdict::Unknown, "video streaming input header missing; " + epText);
	} else {
		add('c', "button through the video class", absent, "bTriggerSupport = 0; " + epText + damagedNote);
	}
	add('c', "button through HID", hid.empty() ? absent : Verdict::Unknown,
	    hid.empty() ? "no interface with class 0x03" + damagedNote : "class 0x03 on" + hid + "; run 'listen' and press it");
	return out;
}

const std::vector<StdControl> &
standardControls()
{
	const UnitKind C = UnitKind::Camera, P = UnitKind::Processing;
	static const std::vector<StdControl> t = {
	    {"scanning-mode", C, 0, 0x01, 1, false, true},
	    {"ae-mode", C, 1, 0x02, 1, false, true},
	    {"ae-priority", C, 2, 0x03, 1, false, true},
	    {"exposure-absolute", C, 3, 0x04, 4, false, true},
	    {"exposure-relative", C, 4, 0x05, 1, true, false},
	    {"focus-absolute", C, 5, 0x06, 2, false, true},
	    {"focus-relative", C, 6, 0x07, 2, false, false},
	    {"iris-absolute", C, 7, 0x09, 2, false, true},
	    {"iris-relative", C, 8, 0x0A, 1, false, false},
	    {"zoom-absolute", C, 9, 0x0B, 2, false, true},
	    {"zoom-relative", C, 10, 0x0C, 3, false, false},
	    {"pan-tilt-absolute", C, 11, 0x0D, 8, false, false},
	    {"pan-tilt-relative", C, 12, 0x0E, 4, false, false},
	    {"roll-absolute", C, 13, 0x0F, 2, true, false},
	    {"roll-relative", C, 14, 0x10, 2, false, false},
	    {"focus-auto", C, 17, 0x08, 1, false, true},
	    {"privacy", C, 18, 0x11, 1, false, false},
	    {"focus-simple", C, 19, 0x12, 1, false, true},
	    {"digital-window", C, 20, 0x13, 12, false, false},
	    {"region-of-interest", C, 21, 0x14, 10, false, false},
	    {"brightness", P, 0, 0x02, 2, true, true},
	    {"contrast", P, 1, 0x03, 2, false, true},
	    {"hue", P, 2, 0x06, 2, true, true},
	    {"saturation", P, 3, 0x07, 2, false, true},
	    {"sharpness", P, 4, 0x08, 2, false, true},
	    {"gamma", P, 5, 0x09, 2, false, true},
	    {"wb-temperature", P, 6, 0x0A, 2, false, true},
	    {"wb-component", P, 7, 0x0C, 4, false, false},
	    {"backlight-compensation", P, 8, 0x01, 2, false, true},
	    {"gain", P, 9, 0x04, 2, false, true},
	    {"power-line-frequency", P, 10, 0x05, 1, false, true},
	    {"hue-auto", P, 11, 0x10, 1, false, true},
	    {"wb-temperature-auto", P, 12, 0x0B, 1, false, true},
	    {"wb-component-auto", P, 13, 0x0D, 1, false, true},
	    {"digital-multiplier", P, 14, 0x0E, 2, false, true},
	    {"digital-multiplier-limit", P, 15, 0x0F, 2, false, true},
	    {"analog-video-standard", P, 16, 0x11, 1, false, false},
	    {"analog-video-lock", P, 17, 0x12, 1, false, false},
	    {"contrast-auto", P, 18, 0x13, 1, false, true},
	};
	return t;
}

const StdControl *
findControl(const std::string &name)
{
	for (const StdControl &c : standardControls()) {
		if (name == c.name) {
			return &c;
		}
	}
	return nullptr;
}

std::string
describeStatusPacket(const uint8_t *p, size_t n)
{
	std::string raw = "  [" + hex(p, n) + "]";
	if (n < 3) {
		return "status packet too short" + raw;
	}
	if ((p[0] & 0x0F) == 2) { // VideoStreaming
		if (p[2] == 0) {
			if (n < 4) {
				return "BUTTON event without a value" + raw;
			}
			return fmt("BUTTON %s (video interface %u)", p[3] ? "PRESSED" : "RELEASED", p[1]) + raw;
		}
		return fmt("video streaming event 0x%02x on interface %u", p[2], p[1]) + raw;
	}
	if ((p[0] & 0x0F) == 1) { // VideoControl
		if (n < 5) {
			return "control event too short" + raw;
		}
		const char *attr = p[4] == 0 ? "value" : p[4] == 1 ? "info" : p[4] == 2 ? "failure" : p[4] == 3 ? "min" : p[4] == 4 ? "max" : "other";
		return fmt("control change: unit %u selector 0x%02x (%s)", p[1], p[3], attr) + raw;
	}
	return fmt("unknown status type 0x%02x", p[0]) + raw;
}

static const char kBegin[] = "BEGIN UVC_PROBE DUMP";
static const char kEnd[] = "END UVC_PROBE DUMP";

std::string
formatDump(const Bytes &device, const std::vector<Bytes> &configs)
{
	std::string s = std::string(kBegin) + "\n";
	auto block = [&](const std::string &title, const Bytes &b) {
		s += title + "\n";
		for (size_t o = 0; o < b.size(); o += 16) {
			s += fmt("%04zx: ", o) + hex(&b[o], b.size() - o < 16 ? b.size() - o : 16) + "\n";
		}
	};
	block("device:", device);
	for (size_t i = 0; i < configs.size(); i++) {
		block(fmt("config %zu:", i), configs[i]);
	}
	return s + kEnd + "\n";
}

bool
parseDump(const std::string &text, Bytes &device, std::vector<Bytes> &configs, std::string &err)
{
	device.clear();
	configs.clear();
	size_t b = text.find(kBegin);
	std::istringstream in(b == std::string::npos ? text : text.substr(b + sizeof kBegin - 1));
	std::string l;
	int section = -1; // 0 = device, 1 = configuration
	int n = 0;
	while (std::getline(in, l)) {
		n++;
		size_t cut = l.find_first_of("#\r");
		if (cut != std::string::npos) {
			l.resize(cut);
		}
		if (l.find(kEnd) == 0) {
			break;
		}
		std::istringstream ls(l);
		std::string w;
		if (!(ls >> w)) {
			continue;
		}
		if (w == "device:") {
			section = 0;
			continue;
		}
		if (w == "config") {
			configs.emplace_back();
			section = 1;
			continue;
		}
		if (section < 0) {
			err = fmt("line %d: bytes before 'device:' or 'config N:'", n);
			return false;
		}
		Bytes &dst = section == 0 ? device : configs.back();
		bool first = true;
		do {
			if (first && w.back() == ':') {
				first = false;
				continue;
			}
			first = false;
			if (w.size() != 2 || w.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
				err = fmt("line %d: '%.20s' is not a hex byte", n, w.c_str());
				return false;
			}
			dst.push_back(uint8_t(strtoul(w.c_str(), nullptr, 16)));
		} while (ls >> w);
	}
	if (device.empty() && configs.empty()) {
		err = "no descriptor bytes found";
		return false;
	}
	return true;
}

} // namespace uvcprobe
