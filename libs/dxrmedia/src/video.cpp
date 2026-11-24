// SPDX-License-Identifier: Apache-2.0
#include "dxrmedia/video.h"

#include "dxrmedia/xmp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace dxrmedia {

const uint8_t kXmpUuid[16] = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                              0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};

// ------------------------------------------------------------ timed metadata

namespace {

void le16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void le32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
void lef(uint8_t* p, float f) {
	uint32_t u;
	std::memcpy(&u, &f, 4);
	le32(p, u);
}
float rdf(const uint8_t* p) {
	const uint32_t u = rd32(p);
	float f;
	std::memcpy(&f, &u, 4);
	return f;
}

}  // namespace

std::array<uint8_t, kFrameSampleSize> encode_frame_meta(const FrameMeta& m) {
	std::array<uint8_t, kFrameSampleSize> o{};
	o[0] = 1;
	o[1] = (uint8_t)m.convergenceSource;
	uint16_t flags = 0;
	if (m.convergenceValid) flags |= kFlagConvergenceValid;
	if (m.focusValid) flags |= kFlagFocusValid;
	if (m.sceneCut) flags |= kFlagSceneCut;
	if (m.disparityRangeValid) flags |= kFlagDisparityRangeValid;
	if (m.exposureValid) flags |= kFlagExposureValid;
	if (m.convergenceDistanceValid) flags |= kFlagConvergenceDistanceValid;
	le16(&o[2], flags);
	// A field whose bit is clear is written 0 (FORMAT.md 3.3).
	lef(&o[4], m.convergenceValid ? m.convergence : 0.f);
	lef(&o[8], m.convergenceDistanceValid ? m.convergenceDistanceMm : 0.f);
	lef(&o[12], m.disparityRangeValid ? m.disparityNear : 0.f);
	lef(&o[16], m.disparityRangeValid ? m.disparityFar : 0.f);
	lef(&o[20], m.focusValid ? m.focusDistanceMm : 0.f);
	lef(&o[24], m.exposureValid ? m.exposureMs : 0.f);
	le16(&o[28], m.exposureValid ? m.iso : 0);
	le16(&o[30], (uint16_t)m.rightMinusLeftUs);
	return o;
}

bool decode_frame_meta(const uint8_t* p, size_t n, FrameMeta& m) {
	if (!p || n < kFrameSampleSize || p[0] < 1) return false;
	m = FrameMeta();
	m.version = p[0];
	m.convergenceSource = (ConvergenceSource)p[1];
	m.flags = rd16(p + 2);
	m.convergenceValid = (m.flags & kFlagConvergenceValid) != 0;
	m.focusValid = (m.flags & kFlagFocusValid) != 0;
	m.sceneCut = (m.flags & kFlagSceneCut) != 0;
	m.disparityRangeValid = (m.flags & kFlagDisparityRangeValid) != 0;
	m.exposureValid = (m.flags & kFlagExposureValid) != 0;
	m.convergenceDistanceValid = (m.flags & kFlagConvergenceDistanceValid) != 0;
	// A reader ignores a field whose bit is clear (FORMAT.md 3.3): zero it.
	if (m.convergenceValid) m.convergence = rdf(p + 4);
	if (m.convergenceDistanceValid) m.convergenceDistanceMm = rdf(p + 8);
	if (m.disparityRangeValid) {
		m.disparityNear = rdf(p + 12);
		m.disparityFar = rdf(p + 16);
	}
	if (m.focusValid) m.focusDistanceMm = rdf(p + 20);
	if (m.exposureValid) {
		m.exposureMs = rdf(p + 24);
		m.iso = rd16(p + 28);
	}
	m.rightMinusLeftUs = (int16_t)rd16(p + 30);
	return true;
}

int16_t saturate_delta_us(int64_t ns) {
	// Round to nearest microsecond, then clamp to i16.
	// No negation of ns (INT64_MIN), no overflow from the rounding term.
	int64_t us = ns / 1000;
	const int64_t rem = ns % 1000;  // same sign as ns
	if (rem >= 500) ++us;
	else if (rem <= -500) --us;
	if (us > INT16_MAX) return INT16_MAX;
	if (us < INT16_MIN) return INT16_MIN;
	return (int16_t)us;
}

// ------------------------------------------------------------ MP4 helpers

namespace {

namespace fs = std::filesystem;

void fail(std::string* e, const std::string& m) {
	if (e) *e = m;
}

uint32_t be32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
uint64_t be64(const uint8_t* p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
void put_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
void put_be64(uint8_t* p, uint64_t v) {
	put_be32(p, (uint32_t)(v >> 32));
	put_be32(p + 4, (uint32_t)v);
}

struct Box {
	uint64_t pos = 0;    // header start
	uint64_t size = 0;   // whole box
	uint32_t hdr = 8;    // header bytes (8, 16 with largesize, +16 for uuid)
	char type[5] = {0, 0, 0, 0, 0};
	uint8_t uuid[16] = {0};
	bool largesize = false;
	bool toEnd = false;  // size field was 0
	uint64_t end() const { return pos + size; }
	uint64_t body() const { return pos + hdr; }
	bool is(const char* t) const { return std::memcmp(type, t, 4) == 0; }
};

// Parse a box header from memory [p, p+avail) located at absolute position `pos`.
bool parseHeader(const uint8_t* p, uint64_t avail, uint64_t pos, uint64_t limit, Box& b) {
	if (avail < 8) return false;
	b = Box();
	b.pos = pos;
	uint64_t size = be32(p);
	std::memcpy(b.type, p + 4, 4);
	b.hdr = 8;
	if (size == 1) {
		if (avail < 16) return false;
		size = be64(p + 8);
		b.hdr = 16;
		b.largesize = true;
	} else if (size == 0) {
		size = limit - pos;
		b.toEnd = true;
	}
	if (b.is("uuid")) {
		if (avail < (uint64_t)b.hdr + 16) return false;
		std::memcpy(b.uuid, p + b.hdr, 16);
		b.hdr += 16;
	}
	if (size < b.hdr || size > limit - pos) return false;
	b.size = size;
	return true;
}

// Top-level walk of a file.
bool topLevel(std::fstream& f, uint64_t fileSize, std::vector<Box>& boxes, std::string* error) {
	boxes.clear();
	uint64_t pos = 0;
	while (pos < fileSize) {
		uint8_t h[32];
		const uint64_t want = std::min<uint64_t>(32, fileSize - pos);
		f.seekg((std::streamoff)pos);
		f.read(reinterpret_cast<char*>(h), (std::streamsize)want);
		if ((uint64_t)f.gcount() != want) { fail(error, "read error"); return false; }
		Box b;
		if (!parseHeader(h, want, pos, fileSize, b)) {
			fail(error, "broken top-level box at offset " + std::to_string(pos));
			return false;
		}
		boxes.push_back(b);
		pos = b.end();
		if (boxes.size() > 100000) { fail(error, "too many boxes"); return false; }
	}
	return true;
}

bool openFile(const std::string& path, std::fstream& f, uint64_t& size, bool write, std::string* error) {
	f.open(path, std::ios::binary | std::ios::in | (write ? std::ios::out : std::ios::openmode(0)));
	if (!f) { fail(error, "cannot open " + path); return false; }
	f.seekg(0, std::ios::end);
	const std::streamoff s = f.tellg();
	if (s < 0) { fail(error, "cannot size " + path); return false; }
	size = (uint64_t)s;
	return true;
}

bool readAt(std::fstream& f, uint64_t pos, uint64_t n, std::vector<uint8_t>& out) {
	out.resize((size_t)n);
	f.seekg((std::streamoff)pos);
	f.read(reinterpret_cast<char*>(out.data()), (std::streamsize)n);
	return (uint64_t)f.gcount() == n;
}

// In-memory tree over a buffer whose byte 0 is at absolute file position `base`.
struct Mem {
	const std::vector<uint8_t>& b;
	uint64_t base;
	// Children of the box spanning [from, to) (absolute positions).
	bool children(uint64_t from, uint64_t to, std::vector<Box>& out) const {
		out.clear();
		uint64_t pos = from;
		while (pos + 8 <= to) {
			Box c;
			const uint64_t rel = pos - base;
			if (!parseHeader(b.data() + rel, b.size() - rel, pos, to, c)) return false;
			if (c.toEnd) return false;  // only legal at top level
			out.push_back(c);
			pos = c.end();
			if (out.size() > 100000) return false;
		}
		return pos == to;
	}
	const uint8_t* at(uint64_t abs) const { return b.data() + (abs - base); }
	static const Box* find(const std::vector<Box>& v, const char* t) {
		for (const auto& x : v)
			if (x.is(t)) return &x;
		return nullptr;
	}
};

constexpr uint64_t kMaxMoov = 256ull << 20;

struct TrackRef {
	Mp4Track info;
	std::vector<Box> path;      // moov, trak, mdia, minf, stbl, stsd
	std::vector<Box> entries;   // stsd sample entries
	Box stbl;
	bool hasStbl = false;
};

// Parse every trak of a moov held in `mem`.
bool parseTracks(const Mem& mem, const Box& moov, std::vector<TrackRef>& tracks, std::string* error) {
	tracks.clear();
	std::vector<Box> top;
	if (!mem.children(moov.body(), moov.end(), top)) { fail(error, "broken moov"); return false; }
	for (const Box& trak : top) {
		if (!trak.is("trak")) continue;
		TrackRef t;
		std::vector<Box> tk;
		if (!mem.children(trak.body(), trak.end(), tk)) { fail(error, "broken trak"); return false; }
		if (const Box* tkhd = Mem::find(tk, "tkhd")) {
			const uint8_t* p = mem.at(tkhd->body());
			const uint64_t n = tkhd->size - tkhd->hdr;
			const uint64_t idAt = n >= 1 && p[0] == 1 ? 20 : 12;
			if (n >= idAt + 4) t.info.trackId = be32(p + idAt);
		}
		const Box* mdia = Mem::find(tk, "mdia");
		if (!mdia) { tracks.push_back(t); continue; }
		std::vector<Box> md;
		if (!mem.children(mdia->body(), mdia->end(), md)) { fail(error, "broken mdia"); return false; }
		if (const Box* hdlr = Mem::find(md, "hdlr"); hdlr && hdlr->size - hdlr->hdr >= 12)
			t.info.handler.assign(reinterpret_cast<const char*>(mem.at(hdlr->body() + 8)), 4);
		const Box* minf = Mem::find(md, "minf");
		std::vector<Box> mi, st;
		if (minf && mem.children(minf->body(), minf->end(), mi)) {
			if (const Box* stbl = Mem::find(mi, "stbl"); stbl && mem.children(stbl->body(), stbl->end(), st)) {
				t.stbl = *stbl;
				t.hasStbl = true;
				if (const Box* stsd = Mem::find(st, "stsd"); stsd && stsd->size - stsd->hdr >= 8) {
					t.path = {moov, trak, *mdia, *minf, *stbl, *stsd};
					if (!mem.children(stsd->body() + 8, stsd->end(), t.entries)) {
						fail(error, "broken stsd");
						return false;
					}
				}
				if (const Box* stsz = Mem::find(st, "stsz"); stsz && stsz->size - stsz->hdr >= 12)
					t.info.sampleCount = be32(mem.at(stsz->body() + 8));
			}
		}
		if (!t.entries.empty()) {
			const Box& e = t.entries[0];
			t.info.sampleEntry.assign(e.type, 4);
			if (t.info.handler == "vide" && e.size >= (uint64_t)e.hdr + 78) {
				std::vector<Box> ec;
				if (mem.children(e.body() + 78, e.end(), ec))
					if (const Box* s3 = Mem::find(ec, "st3d"); s3 && s3->size - s3->hdr >= 5) {
						t.info.hasSt3d = true;
						t.info.st3dMode = mem.at(s3->body())[4];
					}
			}
			if (e.is("mett") && e.size > (uint64_t)e.hdr + 8) {
				// SampleEntry (6 reserved + 2 index), content_encoding\0, mime_format\0
				const char* p = reinterpret_cast<const char*>(mem.at(e.body() + 8));
				const size_t n = (size_t)(e.size - e.hdr - 8);
				const size_t z1 = strnlen(p, n);
				if (z1 < n) t.info.mime.assign(p + z1 + 1, strnlen(p + z1 + 1, n - z1 - 1));
			}
		}
		tracks.push_back(t);
	}
	return true;
}

bool loadMoov(std::fstream& f, const std::vector<Box>& top, Box& moov, std::vector<uint8_t>& buf,
              std::string* error) {
	const Box* m = nullptr;
	for (const auto& b : top)
		if (b.is("moov")) {
			if (m) { fail(error, "more than one moov"); return false; }
			m = &b;
		}
	if (!m) { fail(error, "no moov box"); return false; }
	if (m->size > kMaxMoov) { fail(error, "moov too large"); return false; }
	moov = *m;
	if (!readAt(f, moov.pos, moov.size, buf)) { fail(error, "read error"); return false; }
	return true;
}

bool writeAt(std::fstream& f, uint64_t pos, const uint8_t* p, size_t n) {
	f.seekp((std::streamoff)pos);
	f.write(reinterpret_cast<const char*>(p), (std::streamsize)n);
	return (bool)f;
}

}  // namespace

// ------------------------------------------------------------ XMP uuid box

bool mp4_write_xmp_packet(const std::string& path, const std::string& packet, std::string* error) {
	uint64_t fileSize = 0;
	std::vector<Box> top;
	{
		std::fstream f;
		if (!openFile(path, f, fileSize, true, error)) return false;
		if (!topLevel(f, fileSize, top, error)) return false;
		bool hasMoov = false;
		for (const auto& b : top) hasMoov |= b.is("moov");
		if (!hasMoov) { fail(error, "not a finished MP4 (no moov)"); return false; }
		// A trailing size-0 box (runs to EOF) must get an explicit size before we append.
		Box& last = top.back();
		if (last.toEnd) {
			if (last.size > 0xFFFFFFFFull) { fail(error, "trailing size-0 box over 4 GB"); return false; }
			uint8_t s[4];
			put_be32(s, (uint32_t)last.size);
			if (!writeAt(f, last.pos, s, 4)) { fail(error, "write error"); return false; }
			last.toEnd = false;
		}
		// Retire existing XMP boxes that are not last: rename to 'free'.
		for (size_t i = 0; i + 1 < top.size(); ++i)
			if (top[i].is("uuid") && std::memcmp(top[i].uuid, kXmpUuid, 16) == 0)
				if (!writeAt(f, top[i].pos + 4, reinterpret_cast<const uint8_t*>("free"), 4)) {
					fail(error, "write error");
					return false;
				}
	}
	uint64_t appendAt = fileSize;
	const Box& last = top.back();
	if (last.is("uuid") && std::memcmp(last.uuid, kXmpUuid, 16) == 0) appendAt = last.pos;
	std::error_code ec;
	if (appendAt != fileSize) {
		fs::resize_file(path, appendAt, ec);
		if (ec) { fail(error, "truncate failed: " + ec.message()); return false; }
	}
	const uint64_t boxSize = 8 + 16 + (uint64_t)packet.size();
	if (boxSize > 0xFFFFFFFFull) { fail(error, "packet too large"); return false; }
	std::vector<uint8_t> box(24);
	put_be32(box.data(), (uint32_t)boxSize);
	std::memcpy(box.data() + 4, "uuid", 4);
	std::memcpy(box.data() + 8, kXmpUuid, 16);
	box.insert(box.end(), packet.begin(), packet.end());
	std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
	if (!f || !writeAt(f, appendAt, box.data(), box.size())) { fail(error, "write error"); return false; }
	return true;
}

bool mp4_write_xmp(const std::string& path, const StereoMeta& meta, std::string* error) {
	StereoMeta m = meta;
	m.layout = "sbs-lr";
	m.disparityMapIndex.reset();  // stills-only attributes (FORMAT.md 1.3, 1.4)
	m.disparityMapNear.reset();
	m.disparityMapFar.reset();
	m.disparityMapEye.clear();
	m.rawIndex.reset();
	return mp4_write_xmp_packet(path, xmp_serialize(m), error);
}

// ------------------------------------------------------------ st3d

bool mp4_add_st3d(const std::string& path, std::string* error, int* added) {
	if (added) *added = 0;
	uint64_t fileSize = 0;
	std::vector<Box> top;
	Box moov;
	std::vector<uint8_t> buf;
	std::fstream f;
	if (!openFile(path, f, fileSize, true, error)) return false;
	if (!topLevel(f, fileSize, top, error)) return false;
	for (const auto& b : top)
		if (b.is("moof") || b.is("sidx") || b.is("mfra")) {
			fail(error, "fragmented MP4 not supported");
			return false;
		}
	if (!loadMoov(f, top, moov, buf, error)) return false;

	std::vector<TrackRef> tracks;
	{
		Mem mem{buf, moov.pos};
		if (!parseTracks(mem, moov, tracks, error)) return false;
	}

	struct Ins {
		uint64_t at;                 // absolute insertion position (old layout)
		std::vector<Box> ancestors;  // boxes whose size grows
	};
	std::vector<Ins> ins;
	for (const TrackRef& t : tracks) {
		if (t.info.handler != "vide") continue;
		for (const Box& e : t.entries) {
			if (e.size < (uint64_t)e.hdr + 78) continue;  // not a visual sample entry
			Mem mem{buf, moov.pos};
			std::vector<Box> ec;
			if (!mem.children(e.body() + 78, e.end(), ec)) { fail(error, "broken sample entry"); return false; }
			if (Mem::find(ec, "st3d")) continue;
			Ins i;
			i.at = e.end();
			i.ancestors = t.path;
			i.ancestors.push_back(e);
			ins.push_back(i);
		}
	}
	if (ins.empty()) {
		bool anyVideo = false;
		for (const auto& t : tracks) anyVideo |= t.info.handler == "vide";
		if (!anyVideo) { fail(error, "no video track"); return false; }
		return true;  // already tagged
	}
	std::sort(ins.begin(), ins.end(), [](const Ins& a, const Ins& b) { return a.at > b.at; });

	const uint8_t st3d[13] = {0, 0, 0, 13, 's', 't', '3', 'd', 0, 0, 0, 0, 2};
	for (const Ins& i : ins) {
		for (const Box& a : i.ancestors) {
			uint8_t* p = buf.data() + (a.pos - moov.pos);
			if (a.largesize) put_be64(p + 8, be64(p + 8) + 13);
			else {
				const uint64_t s = (uint64_t)be32(p) + 13;
				if (s > 0xFFFFFFFFull) { fail(error, "box size overflow"); return false; }
				put_be32(p, (uint32_t)s);
			}
		}
		buf.insert(buf.begin() + (std::ptrdiff_t)(i.at - moov.pos), st3d, st3d + 13);
	}
	const uint64_t delta = 13ull * ins.size();
	const uint64_t oldMoovEnd = moov.end();

	// Where does moov's growth go?
	size_t mi = 0;
	while (!top[mi].is("moov")) ++mi;
	const bool hasNext = mi + 1 < top.size();
	const Box* next = hasNext ? &top[mi + 1] : nullptr;
	const bool absorb = next && (next->is("free") || next->is("skip")) && !next->largesize &&
	                    !next->toEnd && next->size >= delta + 8;

	if (!hasNext || absorb) {
		// In place: nothing after moov moves (or nothing is after it).
		if (!writeAt(f, moov.pos, buf.data(), buf.size())) { fail(error, "write error"); return false; }
		if (absorb) {
			uint8_t h[8];
			put_be32(h, (uint32_t)(next->size - delta));
			std::memcpy(h + 4, next->type, 4);
			if (!writeAt(f, oldMoovEnd + delta, h, 8)) { fail(error, "write error"); return false; }
		}
		f.close();
		if (added) *added = (int)ins.size();
		return true;
	}

	// Rewrite: everything after moov shifts by delta, so do chunk offsets into it.
	{
		Box nm;
		Mem mem{buf, moov.pos};
		if (!parseHeader(buf.data(), buf.size(), moov.pos, moov.pos + buf.size(), nm)) {
			fail(error, "internal: moov reparse");
			return false;
		}
		std::vector<TrackRef> nt;
		if (!parseTracks(mem, nm, nt, error)) return false;
		for (const TrackRef& t : nt) {
			if (!t.hasStbl) continue;
			std::vector<Box> st;
			if (!mem.children(t.stbl.body(), t.stbl.end(), st)) { fail(error, "broken stbl"); return false; }
			for (const Box& b : st) {
				const bool co64 = b.is("co64");
				if (!co64 && !b.is("stco")) continue;
				uint8_t* p = buf.data() + (b.body() - moov.pos);
				const uint64_t avail = b.size - b.hdr;
				if (avail < 8) { fail(error, "broken chunk offset box"); return false; }
				const uint32_t n = be32(p + 4);
				const uint64_t w = co64 ? 8 : 4;
				if ((uint64_t)n > (avail - 8) / w) { fail(error, "broken chunk offset box"); return false; }
				for (uint32_t k = 0; k < n; ++k) {
					uint8_t* q = p + 8 + k * w;
					if (co64) {
						const uint64_t v = be64(q);
						if (v >= oldMoovEnd) put_be64(q, v + delta);
					} else {
						const uint64_t v = be32(q);
						if (v >= oldMoovEnd) {
							if (v + delta > 0xFFFFFFFFull) { fail(error, "stco overflow"); return false; }
							put_be32(q, (uint32_t)(v + delta));
						}
					}
				}
			}
		}
	}
	const std::string tmp = path + ".dxrtmp";
	{
		std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
		if (!o) { fail(error, "cannot create " + tmp); return false; }
		std::vector<char> chunk(1 << 20);
		auto copy = [&](uint64_t from, uint64_t to) {
			f.seekg((std::streamoff)from);
			while (from < to) {
				const size_t n = (size_t)std::min<uint64_t>(chunk.size(), to - from);
				f.read(chunk.data(), (std::streamsize)n);
				if ((size_t)f.gcount() != n) return false;
				o.write(chunk.data(), (std::streamsize)n);
				from += n;
			}
			return (bool)o;
		};
		bool ok = copy(0, moov.pos);
		o.write(reinterpret_cast<const char*>(buf.data()), (std::streamsize)buf.size());
		ok = ok && (bool)o && copy(oldMoovEnd, fileSize);
		o.close();
		if (!ok || !o) {
			std::error_code ec;
			fs::remove(tmp, ec);
			fail(error, "copy failed");
			return false;
		}
	}
	f.close();
	std::error_code ec;
	fs::rename(tmp, path, ec);
	if (ec) {
		fs::remove(tmp, ec);
		fail(error, "rename failed: " + ec.message());
		return false;
	}
	if (added) *added = (int)ins.size();
	return true;
}

// ------------------------------------------------------------ probe / samples

bool mp4_probe(const std::string& path, Mp4Info& out, std::string* error) {
	out = Mp4Info();
	std::fstream f;
	uint64_t fileSize = 0;
	std::vector<Box> top;
	if (!openFile(path, f, fileSize, false, error)) return false;
	if (!topLevel(f, fileSize, top, error)) return false;
	for (const Box& b : top) {
		out.topLevel.emplace_back(b.type, 4);
		if (b.is("uuid") && std::memcmp(b.uuid, kXmpUuid, 16) == 0 && !out.hasXmp) {
			if (b.size - b.hdr > (64ull << 20)) { fail(error, "XMP box too large"); return false; }
			std::vector<uint8_t> p;
			if (!readAt(f, b.body(), b.size - b.hdr, p)) { fail(error, "read error"); return false; }
			out.hasXmp = true;
			out.xmpPacket.assign(p.begin(), p.end());
		}
	}
	Box moov;
	std::vector<uint8_t> buf;
	if (!loadMoov(f, top, moov, buf, error)) return false;
	Mem mem{buf, moov.pos};
	std::vector<TrackRef> tracks;
	if (!parseTracks(mem, moov, tracks, error)) return false;
	for (const auto& t : tracks) {
		if (t.info.mime == kMetadataMime && out.metadataTrack < 0) out.metadataTrack = (int)out.tracks.size();
		out.tracks.push_back(t.info);
	}
	return true;
}

bool mp4_read_samples(const std::string& path, uint32_t trackId, size_t maxSamples,
                      std::vector<std::vector<uint8_t>>& samples, std::string* error) {
	samples.clear();
	std::fstream f;
	uint64_t fileSize = 0;
	std::vector<Box> top;
	if (!openFile(path, f, fileSize, false, error)) return false;
	if (!topLevel(f, fileSize, top, error)) return false;
	Box moov;
	std::vector<uint8_t> buf;
	if (!loadMoov(f, top, moov, buf, error)) return false;
	Mem mem{buf, moov.pos};
	std::vector<TrackRef> tracks;
	if (!parseTracks(mem, moov, tracks, error)) return false;
	const TrackRef* t = nullptr;
	for (const auto& x : tracks)
		if (x.info.trackId == trackId) t = &x;
	if (!t || !t->hasStbl) { fail(error, "track not found"); return false; }
	std::vector<Box> st;
	if (!mem.children(t->stbl.body(), t->stbl.end(), st)) { fail(error, "broken stbl"); return false; }
	const Box* stsz = Mem::find(st, "stsz");
	const Box* stsc = Mem::find(st, "stsc");
	const Box* stco = Mem::find(st, "stco");
	const Box* co64 = Mem::find(st, "co64");
	if (!stsz || !stsc || (!stco && !co64)) { fail(error, "missing sample tables"); return false; }

	auto body = [&](const Box* b, uint64_t& n) { n = b->size - b->hdr; return mem.at(b->body()); };
	uint64_t n = 0;
	const uint8_t* z = body(stsz, n);
	if (n < 12) { fail(error, "broken stsz"); return false; }
	const uint32_t fixed = be32(z + 4), count = be32(z + 8);
	if (fixed == 0 && (uint64_t)count > (n - 12) / 4) { fail(error, "broken stsz"); return false; }
	const uint8_t* c = body(stsc, n);
	if (n < 8) { fail(error, "broken stsc"); return false; }
	const uint32_t scn = be32(c + 4);
	if ((uint64_t)scn > (n - 8) / 12) { fail(error, "broken stsc"); return false; }
	const Box* cb = co64 ? co64 : stco;
	const uint8_t* o = body(cb, n);
	if (n < 8) { fail(error, "broken chunk offsets"); return false; }
	const uint32_t chunks = be32(o + 4);
	const uint64_t w = co64 ? 8 : 4;
	if ((uint64_t)chunks > (n - 8) / w) { fail(error, "broken chunk offsets"); return false; }

	uint32_t sample = 0;
	for (uint32_t ci = 0; ci < chunks && sample < count && samples.size() < maxSamples; ++ci) {
		// samples_per_chunk from the last stsc run whose first_chunk <= ci+1
		uint32_t spc = 0;
		for (uint32_t r = 0; r < scn; ++r)
			if (be32(c + 8 + r * 12) <= ci + 1) spc = be32(c + 8 + r * 12 + 4);
		uint64_t off = co64 ? be64(o + 8 + ci * 8) : be32(o + 8 + ci * 4);
		for (uint32_t k = 0; k < spc && sample < count && samples.size() < maxSamples; ++k, ++sample) {
			const uint32_t sz = fixed ? fixed : be32(z + 12 + (uint64_t)sample * 4);
			if (off > fileSize || sz > fileSize - off || sz > (64u << 20)) {
				fail(error, "sample outside the file");
				return false;
			}
			std::vector<uint8_t> s;
			if (!readAt(f, off, sz, s)) { fail(error, "read error"); return false; }
			samples.push_back(std::move(s));
			off += sz;
		}
	}
	return true;
}

}  // namespace dxrmedia
