// SPDX-License-Identifier: Apache-2.0
//
// dxrmedia — a fast-start COPY of a finished MP4 (see video.h, mp4_copy_faststart_fd).
//
// The source is never modified. The destination is written front to back:
//   [boxes that came before the media, minus free/skip]  (ftyp, ...)
//   moov, with every chunk offset (stco / co64) moved to where its sample lands
//   [boxes that came after the media, minus free/skip]   (the XMP uuid, ...)
//   [the media data boxes, in their source order]         (mdat, streamed)
// Only moov is held in memory; media data goes through a 1 MiB buffer.
#include "dxrmedia/video.h"

#include "fileio.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <vector>

namespace dxrmedia {

namespace detail {
uint64_t g_stcoLimit = 0xFFFFFFFFull;
}  // namespace detail

namespace {

using detail::Fd;

constexpr size_t kChunk = 1u << 20;

bool fail(std::string* e, const std::string& m) {
	if (e) *e = m;
	return false;
}

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
void put32(std::vector<uint8_t>& o, uint32_t v) {
	o.push_back((uint8_t)(v >> 24)); o.push_back((uint8_t)(v >> 16)); o.push_back((uint8_t)(v >> 8)); o.push_back((uint8_t)v);
}
void put64(std::vector<uint8_t>& o, uint64_t v) { put32(o, (uint32_t)(v >> 32)); put32(o, (uint32_t)v); }

struct Top {
	char type[5] = {0, 0, 0, 0, 0};
	uint64_t pos = 0, size = 0;  // size: whole box (a size-0 last box: to the end of the file)
	uint32_t hdr = 8;            // 8, or 16 with a largesize
	bool is(const char* t) const { return std::memcmp(type, t, 4) == 0; }
	bool filler() const { return is("free") || is("skip") || is("wide"); }
	bool media() const { return is("mdat"); }
};

bool top_level(const Fd& f, uint64_t fileSize, std::vector<Top>& out, std::string* e) {
	uint64_t pos = 0;
	while (pos < fileSize) {
		if (fileSize - pos < 8) break;  // a few trailing bytes (< 8): not a box, ignored
		uint8_t h[16];
		if (!f.read(pos, h, 8)) return fail(e, "read error");
		Top t;
		std::memcpy(t.type, h + 4, 4);
		t.pos = pos;
		uint64_t size = be32(h);
		if (size == 1) {
			if (fileSize - pos < 16 || !f.read(pos + 8, h + 8, 8)) return fail(e, "truncated largesize header");
			size = be64(h + 8);
			t.hdr = 16;
		} else if (size == 0) {
			size = fileSize - pos;  // to the end of the file
		}
		if (size < t.hdr || size > fileSize - pos) return fail(e, std::string("broken top-level box '") + t.type + "'");
		t.size = size;
		out.push_back(t);
		pos += size;
	}
	return true;
}

// A box in moov, as parsed (offsets relative to the moov buffer).
struct Child {
	char type[5] = {0, 0, 0, 0, 0};
	size_t pos = 0, size = 0;
	uint32_t hdr = 8;
};

bool children(const std::vector<uint8_t>& b, size_t from, size_t to, std::vector<Child>& out, std::string* e) {
	size_t p = from;
	while (p < to) {
		if (to - p < 8) return fail(e, "moov: truncated child box");
		Child c;
		std::memcpy(c.type, &b[p + 4], 4);
		c.pos = p;
		uint64_t size = be32(&b[p]);
		if (size == 1) {
			if (to - p < 16) return fail(e, "moov: truncated largesize");
			size = be64(&b[p + 8]);
			c.hdr = 16;
		} else if (size == 0) {
			return fail(e, "moov: a size-0 child box");
		}
		if (size < c.hdr || size > to - p) return fail(e, std::string("moov: broken box '") + c.type + "'");
		c.size = (size_t)size;
		out.push_back(c);
		p += c.size;
	}
	return true;
}

bool container(const char* t) {
	return !std::memcmp(t, "moov", 4) || !std::memcmp(t, "trak", 4) || !std::memcmp(t, "mdia", 4) ||
	       !std::memcmp(t, "minf", 4) || !std::memcmp(t, "stbl", 4);
}

void header(std::vector<uint8_t>& o, const char* type, uint64_t payload) {
	if (payload + 8 <= 0xFFFFFFFFull) {
		put32(o, (uint32_t)(payload + 8));
		o.insert(o.end(), type, type + 4);
	} else {
		put32(o, 1);
		o.insert(o.end(), type, type + 4);
		put64(o, payload + 16);
	}
}

struct Relocate {
	// Source media boxes and where their bytes land in the destination.
	struct Span {
		uint64_t srcBegin, srcEnd, dstBegin;
	};
	std::vector<Span> spans;
	bool map(uint64_t off, uint64_t* out) const {
		for (const Span& s : spans) {
			if (off >= s.srcBegin && off <= s.srcEnd) {
				*out = off - s.srcBegin + s.dstBegin;
				return true;
			}
		}
		return false;
	}
};

// Rebuild a box tree with every stco / co64 relocated. `promote`: stco tables (by order
// of appearance) that must become co64 because a moved offset no longer fits 32 bits.
// `overflow` collects the stco tables that would overflow with this layout.
bool rebuild(const std::vector<uint8_t>& b, const Child& box, const Relocate& r, const std::vector<bool>& promote,
             size_t& tableIndex, std::vector<bool>& overflow, std::vector<uint8_t>& o, std::string* e) {
	const size_t body = box.pos + box.hdr, end = box.pos + box.size;
	if (container(box.type)) {
		std::vector<Child> kids;
		if (!children(b, body, end, kids, e)) return false;
		std::vector<uint8_t> inner;
		for (const Child& k : kids)
			if (!rebuild(b, k, r, promote, tableIndex, overflow, inner, e)) return false;
		header(o, box.type, inner.size());
		o.insert(o.end(), inner.begin(), inner.end());
		return true;
	}
	const bool stco = !std::memcmp(box.type, "stco", 4), co64 = !std::memcmp(box.type, "co64", 4);
	if (!stco && !co64) {
		o.insert(o.end(), b.begin() + (long)box.pos, b.begin() + (long)end);
		return true;
	}
	const size_t idx = tableIndex++;
	if (end - body < 8) return fail(e, "chunk offset table: truncated");
	const uint32_t n = be32(&b[body + 4]);
	const size_t w = co64 ? 8 : 4;
	if ((uint64_t)n * w > end - body - 8) return fail(e, "chunk offset table: more entries than bytes");
	const bool to64 = co64 || (idx < promote.size() && promote[idx]);
	std::vector<uint8_t> payload(b.begin() + (long)body, b.begin() + (long)body + 8);  // version/flags + count
	for (uint32_t i = 0; i < n; ++i) {
		const uint8_t* p = &b[body + 8 + (size_t)i * w];
		const uint64_t off = co64 ? be64(p) : be32(p);
		uint64_t moved;
		if (!r.map(off, &moved)) return fail(e, "a chunk offset points outside every media data box");
		if (to64) {
			put64(payload, moved);
		} else {
			if (moved > detail::g_stcoLimit) {
				if (overflow.size() <= idx) overflow.resize(idx + 1, false);
				overflow[idx] = true;
			}
			put32(payload, (uint32_t)moved);
		}
	}
	header(o, to64 ? "co64" : "stco", payload.size());
	o.insert(o.end(), payload.begin(), payload.end());
	return true;
}

bool copy_range(const Fd& src, Fd& dst, uint64_t from, uint64_t n, uint64_t& at, std::vector<uint8_t>& buf,
                std::string* e) {
	while (n > 0) {
		const size_t k = (size_t)std::min<uint64_t>(n, buf.size());
		if (!src.read(from, buf.data(), k)) return fail(e, "read error");
		if (!dst.write(at, buf.data(), k)) return fail(e, "write error on the destination");
		from += k;
		at += k;
		n -= k;
	}
	return true;
}

}  // namespace

bool mp4_copy_faststart_fd(int srcFd, int dstFd, Mp4FastStartResult* result, std::string* error) {
	Mp4FastStartResult res;
	if (result) *result = res;
	Fd src(srcFd), dst(dstFd);
	uint64_t fileSize = 0;
	if (!src.size(fileSize)) return fail(error, "cannot size the source");
	std::vector<Top> top;
	if (!top_level(src, fileSize, top, error)) return false;
	int moovIdx = -1, firstMedia = -1;
	for (size_t i = 0; i < top.size(); ++i) {
		if (top[i].is("moov")) {
			if (moovIdx >= 0) return fail(error, "more than one moov");
			moovIdx = (int)i;
		}
		if (top[i].is("moof")) return fail(error, "a fragmented MP4 (moof): not handled");
		if (top[i].media() && firstMedia < 0) firstMedia = (int)i;
	}
	if (moovIdx < 0) return fail(error, "no moov");
	if (top.empty() || !top[0].is("ftyp")) return fail(error, "the file does not start with ftyp");
	std::vector<uint8_t> buf(kChunk);
	uint64_t at = 0;

	if (firstMedia < 0 || moovIdx < firstMedia) {
		// moov is already in front of the media: the file is fast start as it is.
		if (!copy_range(src, dst, 0, fileSize, at, buf, error)) return false;
		if (!dst.sync()) return fail(error, "sync failed on the destination");
		res.copiedAsIs = true;
		res.moovBytes = top[(size_t)moovIdx].size;
		res.bytesWritten = at;
		if (result) *result = res;
		return true;
	}

	// The plan.
	std::vector<size_t> head, tail, media;
	for (size_t i = 0; i < top.size(); ++i) {
		if ((int)i == moovIdx || top[i].filler()) continue;
		if (top[i].media()) media.push_back(i);
		else if ((int)i < firstMedia) head.push_back(i);
		else tail.push_back(i);
	}
	const Top& mv = top[(size_t)moovIdx];
	if (mv.size > (64u << 20)) return fail(error, "moov larger than 64 MiB");
	std::vector<uint8_t> moov((size_t)mv.size);
	if (!src.read(mv.pos, moov.data(), moov.size())) return fail(error, "read error (moov)");
	Child root;
	std::memcpy(root.type, "moov", 4);
	root.pos = 0;
	root.size = moov.size();
	root.hdr = mv.hdr;

	uint64_t headBytes = 0, tailBytes = 0;
	for (size_t i : head) headBytes += top[i].size;
	for (size_t i : tail) tailBytes += top[i].size;
	std::vector<bool> promote;
	std::vector<uint8_t> newMoov;
	for (int pass = 0; pass < 4; ++pass) {
		// Where the media will land, given the moov size of this pass.
		const uint64_t moovGuess = pass == 0 ? mv.size : newMoov.size();
		Relocate r;
		uint64_t p = headBytes + moovGuess + tailBytes;
		for (size_t i : media) {
			r.spans.push_back({top[i].pos, top[i].pos + top[i].size, p});
			p += top[i].size;
		}
		std::vector<bool> overflow;
		size_t tables = 0;
		std::vector<uint8_t> built;
		if (!rebuild(moov, root, r, promote, tables, overflow, built, error)) return false;
		bool more = false;
		for (size_t t = 0; t < overflow.size(); ++t) {
			if (overflow[t] && (t >= promote.size() || !promote[t])) {
				if (promote.size() <= t) promote.resize(t + 1, false);
				promote[t] = true;
				more = true;
			}
		}
		const bool stable = !more && built.size() == moovGuess;
		newMoov.swap(built);
		if (more) res.co64Promoted = true;
		if (stable) break;
		if (pass == 3) return fail(error, "the moov layout did not settle");
	}

	// Write.
	for (size_t i : head)
		if (!copy_range(src, dst, top[i].pos, top[i].size, at, buf, error)) return false;
	if (!dst.write(at, newMoov.data(), newMoov.size())) return fail(error, "write error on the destination");
	at += newMoov.size();
	for (size_t i : tail)
		if (!copy_range(src, dst, top[i].pos, top[i].size, at, buf, error)) return false;
	for (size_t i : media)
		if (!copy_range(src, dst, top[i].pos, top[i].size, at, buf, error)) return false;
	if (!dst.sync()) return fail(error, "sync failed on the destination");
	res.moovBytes = newMoov.size();
	res.bytesWritten = at;
	if (result) *result = res;
	return true;
}

bool mp4_copy_faststart(const std::string& src, const std::string& dst, Mp4FastStartResult* result,
                        std::string* error) {
	const int s = detail::open_path(src, false, error);
	if (s < 0) return false;
	// The destination is created, or emptied, for writing.
	int d;
	do {
		d = ::open(dst.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	} while (d < 0 && errno == EINTR);
	if (d < 0) {
		detail::close_fd(s);
		return fail(error, "cannot create " + dst + ": " + std::strerror(errno));
	}
	const bool ok = mp4_copy_faststart_fd(s, d, result, error);
	detail::close_fd(s);
	detail::close_fd(d);
	return ok;
}

}  // namespace dxrmedia
