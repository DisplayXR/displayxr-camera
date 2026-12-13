// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See mp4_file.h. Box layouts: ISO/IEC 14496-12, -14 and -15; st3d:
 *         Spherical Video V2; mett and uuid: docs/FORMAT.md section 3.
 */

#include "mp4_file.h"

#include "recorder_test_hooks.h"

#include "dxrmedia/video.h"
#include "nal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

namespace dxrcam {
namespace desktop {

namespace {

constexpr uint32_t kMovieTimescale = kVideoTimescale;
constexpr uint32_t kTrackId[kTracks] = {1, 2, 3};
constexpr uint32_t kKeyFlags = 0x02000000, kOtherFlags = 0x01010000;

constexpr uint32_t
tag(const char (&t)[5])
{
	return (uint32_t)(uint8_t)t[0] << 24 | (uint32_t)(uint8_t)t[1] << 16 | (uint32_t)(uint8_t)t[2] << 8 | (uint8_t)t[3];
}

// ------------------------------------------------------------------- writing

class Boxes
{
public:
	std::vector<uint8_t> d;

	void
	u8(uint32_t v)
	{
		d.push_back((uint8_t)v);
	}
	void
	u16(uint32_t v)
	{
		u8(v >> 8);
		u8(v);
	}
	void
	u32(uint32_t v)
	{
		u16(v >> 16);
		u16(v);
	}
	void
	u64(uint64_t v)
	{
		u32((uint32_t)(v >> 32));
		u32((uint32_t)v);
	}
	void
	zeros(size_t n)
	{
		d.insert(d.end(), n, 0);
	}
	void
	bytes(const void *p, size_t n)
	{
		d.insert(d.end(), (const uint8_t *)p, (const uint8_t *)p + n);
	}
	void
	bytes(const std::vector<uint8_t> &v)
	{
		d.insert(d.end(), v.begin(), v.end());
	}
	void
	set32(size_t at, uint32_t v)
	{
		for (int i = 0; i < 4; i++) {
			d[at + (size_t)i] = (uint8_t)(v >> (24 - 8 * i));
		}
	}
	//! box(type, content): its size is filled in afterwards.
	template <typename F>
	void
	box(uint32_t type, F content)
	{
		const size_t at = d.size();
		u32(0);
		u32(type);
		content();
		set32(at, (uint32_t)(d.size() - at));
	}
	template <typename F>
	void
	full(uint32_t type, uint32_t version, uint32_t flags, F content)
	{
		box(type, [&] {
			u32(version << 24 | flags);
			content();
		});
	}
};

void
matrix(Boxes &b)
{
	for (const uint32_t v : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) {
		b.u32(v);
	}
}

//! stsd of each track.
std::vector<uint8_t>
sample_description(const Mp4Setup &s, int track)
{
	Boxes b;
	b.full(tag("stsd"), 0, 0, [&] {
		b.u32(1);
		if (track == kVideoTrack) {
			b.box(s.hevc ? tag("hvc1") : tag("avc1"), [&] {
				b.zeros(6);
				b.u16(1);
				b.zeros(16);
				b.u16(s.width);
				b.u16(s.height);
				b.u32(0x00480000); // 72 dpi
				b.u32(0x00480000);
				b.u32(0);
				b.u16(1);
				b.zeros(32);
				b.u16(0x18);
				b.u16(0xFFFF);
				b.box(s.hevc ? tag("hvcC") : tag("avcC"), [&] { b.bytes(s.video_config); });
				b.box(tag("colr"), [&] { // BT.709, limited range (3.1)
					b.u32(tag("nclx"));
					b.u16(1);
					b.u16(1);
					b.u16(1);
					b.u8(0);
				});
				b.box(tag("pasp"), [&] {
					b.u32(1);
					b.u32(1);
				});
				b.full(tag("st3d"), 0, 0, [&] { b.u8(2); }); // left | right (3.2), last
			});
		} else if (track == kAudioTrack) {
			b.box(tag("mp4a"), [&] {
				b.zeros(6);
				b.u16(1);
				b.zeros(8);
				b.u16(2);
				b.u16(16);
				b.zeros(4);
				b.u32(kAudioTimescale << 16);
				b.full(tag("esds"), 0, 0, [&] {
					const uint32_t asc = (uint32_t)s.audio_config.size();
					b.u8(3); // ES descriptor
					b.u8(3 + 2 + 13 + 2 + asc + 3);
					b.u16(0);
					b.u8(0);
					b.u8(4); // decoder configuration: AAC, an audio stream
					b.u8(13 + 2 + asc);
					b.u8(0x40);
					b.u8(0x15);
					b.zeros(3);
					b.u32(s.audio_bitrate);
					b.u32(s.audio_bitrate);
					b.u8(5);
					b.u8(asc);
					b.bytes(s.audio_config);
					b.u8(6);
					b.u8(1);
					b.u8(2);
				});
			});
		} else {
			b.box(tag("mett"), [&] { // 3.1
				b.zeros(6);
				b.u16(1);
				b.u8(0); // no content encoding
				b.bytes(dxrmedia::kMetadataMime, std::strlen(dxrmedia::kMetadataMime) + 1);
			});
		}
	});
	return b.d;
}

//! moov: without samples, followed by fragments (@p fragmented), or the whole index.
void
write_moov(Boxes &b, const Mp4Recording &r, bool fragmented)
{
	const uint64_t movie = r.tracks[kVideoTrack].duration; // the same timescale
	b.box(tag("moov"), [&] {
		b.full(tag("mvhd"), 1, 0, [&] {
			b.u64(r.created);
			b.u64(r.created);
			b.u32(kMovieTimescale);
			b.u64(movie);
			b.u32(0x10000);
			b.u16(0x100);
			b.zeros(10);
			matrix(b);
			b.zeros(24);
			b.u32(kTracks + 1);
		});
		for (int t = 0; t < kTracks; t++) {
			const Mp4Recording::Track &k = r.tracks[t];
			if (!k.present) {
				continue;
			}
			// The sound lasts as long as the picture, whatever the last block holds.
			uint64_t shown = movie;
			if (t == kAudioTrack) {
				const uint64_t sound = k.duration > k.media_time ? k.duration - k.media_time : 0;
				shown = std::min<uint64_t>(movie, sound * kMovieTimescale / k.timescale);
			}
			b.box(tag("trak"), [&] {
				b.full(tag("tkhd"), 1, t == kMetaTrack ? 1 : 3, [&] {
					b.u64(r.created);
					b.u64(r.created);
					b.u32(kTrackId[t]);
					b.u32(0);
					b.u64(shown);
					b.zeros(8);
					b.u32(0);
					b.u16(t == kAudioTrack ? 0x100 : 0);
					b.u16(0);
					matrix(b);
					b.u32(t == kVideoTrack ? r.width << 16 : 0);
					b.u32(t == kVideoTrack ? r.height << 16 : 0);
				});
				if (k.media_time > 0) {
					b.box(tag("edts"), [&] {
						b.full(tag("elst"), 1, 0, [&] {
							b.u32(1);
							b.u64(shown);
							b.u64(k.media_time);
							b.u32(0x10000);
						});
					});
				}
				b.box(tag("mdia"), [&] {
					b.full(tag("mdhd"), 1, 0, [&] {
						b.u64(r.created);
						b.u64(r.created);
						b.u32(k.timescale);
						b.u64(k.duration);
						b.u16(0x55C4); // "und"
						b.u16(0);
					});
					b.full(tag("hdlr"), 0, 0, [&] {
						static const uint32_t type[kTracks] = {tag("vide"), tag("soun"), tag("meta")};
						static const char *const name[kTracks] = {"Video", "Sound", "Stereo metadata"};
						b.u32(0);
						b.u32(type[t]);
						b.zeros(12);
						b.bytes(name[t], std::strlen(name[t]) + 1);
					});
					b.box(tag("minf"), [&] {
						if (t == kVideoTrack) {
							b.full(tag("vmhd"), 0, 1, [&] { b.zeros(8); });
						} else if (t == kAudioTrack) {
							b.full(tag("smhd"), 0, 0, [&] { b.zeros(4); });
						} else {
							b.full(tag("nmhd"), 0, 0, [] {});
						}
						b.box(tag("dinf"), [&] {
							b.full(tag("dref"), 0, 0, [&] {
								b.u32(1);
								b.full(tag("url "), 0, 1, [] {});
							});
						});
						b.box(tag("stbl"), [&] {
							b.bytes(k.entry);
							b.full(tag("stts"), 0, 0, [&] {
								const size_t count = b.d.size();
								uint32_t runs = 0;
								b.u32(0);
								for (size_t i = 0, j; i < k.durations.size(); i = j) {
									for (j = i; j < k.durations.size() && k.durations[j] == k.durations[i]; j++) {
									}
									b.u32((uint32_t)(j - i));
									b.u32(k.durations[i]);
									runs++;
								}
								b.set32(count, runs);
							});
							if (t == kVideoTrack && !fragmented) {
								b.full(tag("stss"), 0, 0, [&] {
									b.u32((uint32_t)k.keys.size());
									for (const uint32_t n : k.keys) {
										b.u32(n);
									}
								});
							}
							b.full(tag("stsc"), 0, 0, [&] {
								const size_t count = b.d.size();
								uint32_t runs = 0;
								b.u32(0);
								for (size_t i = 0; i < k.chunks.size(); i++) {
									if (i == 0 || k.chunks[i].samples != k.chunks[i - 1].samples) {
										b.u32((uint32_t)i + 1);
										b.u32(k.chunks[i].samples);
										b.u32(1);
										runs++;
									}
								}
								b.set32(count, runs);
							});
							const bool same = t == kMetaTrack && !fragmented;
							b.full(tag("stsz"), 0, 0, [&] {
								b.u32(same ? kMetaSample : 0);
								b.u32((uint32_t)k.sizes.size());
								if (!same) {
									for (const uint32_t n : k.sizes) {
										b.u32(n);
									}
								}
							});
							const bool big = !k.chunks.empty() && k.chunks.back().offset > UINT32_MAX;
							b.full(big ? tag("co64") : tag("stco"), 0, 0, [&] {
								b.u32((uint32_t)k.chunks.size());
								for (const Mp4Recording::Chunk &c : k.chunks) {
									if (big) {
										b.u64(c.offset);
									} else {
										b.u32((uint32_t)c.offset);
									}
								}
							});
						});
					});
				});
			});
		}
		if (fragmented) {
			b.box(tag("mvex"), [&] {
				for (int t = 0; t < kTracks; t++) {
					if (r.tracks[t].present) {
						b.full(tag("trex"), 0, 0, [&] {
							b.u32(kTrackId[t]);
							b.u32(1);
							b.zeros(12);
						});
					}
				}
			});
		}
	});
}

// ------------------------------------------------------------------- reading

//! A range of bytes read with checks: past its end everything is 0 and ok() false.
class In
{
public:
	In(const uint8_t *d, size_t n) : d_(d), n_(n) {}
	uint32_t
	u(int bytes)
	{
		if (n_ - at_ < (size_t)bytes) {
			at_ = n_;
			ok_ = false;
			return 0;
		}
		uint32_t v = 0;
		for (int i = 0; i < bytes; i++) {
			v = v << 8 | d_[at_++];
		}
		return v;
	}
	uint64_t
	u64()
	{
		const uint64_t hi = u(4);
		return hi << 32 | u(4);
	}
	void
	skip(size_t n)
	{
		if (n > n_ - at_) {
			n = n_ - at_;
			ok_ = false;
		}
		at_ += n;
	}
	//! The next box in here. false at the end.
	bool
	next(uint32_t *type, In *content, const uint8_t **whole = nullptr, size_t *size = nullptr)
	{
		if (n_ - at_ < 8) {
			return false;
		}
		const uint8_t *const start = d_ + at_;
		const uint32_t n = u(4);
		*type = u(4);
		if (n < 8 || n - 8 > n_ - at_) {
			ok_ = false;
			return false;
		}
		*content = In(d_ + at_, n - 8);
		at_ += n - 8;
		if (whole != nullptr) {
			*whole = start;
			*size = n;
		}
		return true;
	}
	//! The content of the first box of that type from here on; empty when there is none.
	In
	find(uint32_t type, const uint8_t **whole = nullptr, size_t *size = nullptr) const
	{
		In scan = *this, c(nullptr, 0);
		uint32_t t;
		while (scan.next(&t, &c, whole, size)) {
			if (t == type) {
				return c;
			}
		}
		return In(nullptr, 0);
	}
	bool
	empty() const
	{
		return n_ == 0;
	}
	bool
	ok() const
	{
		return ok_;
	}

private:
	const uint8_t *d_;
	size_t n_, at_ = 0;
	bool ok_ = true;
};

struct BoxAt
{
	uint32_t type = 0;
	uint64_t at = 0, size = 0;
	uint32_t header = 8;
};

//! The box at @p at, which lies wholly before @p end.
bool
box_at(const RecFile &f, uint64_t at, uint64_t end, BoxAt *out)
{
	uint8_t h[16];
	if (end - at < 8 || !f.read_at(at, h, 8)) {
		return false;
	}
	In in(h, 16);
	out->size = in.u(4);
	out->type = in.u(4);
	out->at = at;
	out->header = 8;
	if (out->size == 1) {
		if (end - at < 16 || !f.read_at(at + 8, h + 8, 8)) {
			return false;
		}
		out->size = in.u64();
		out->header = 16;
	}
	return out->size >= out->header && out->size <= end - at;
}

bool
read_moov(const std::vector<uint8_t> &d, Mp4Recording *r)
{
	In moov = In(d.data(), d.size()).find(tag("moov"));
	In mvhd = moov.find(tag("mvhd"));
	if (mvhd.empty() || mvhd.u(4) != 0x01000000) {
		return false; // not written here
	}
	r->created = mvhd.u64();
	r->complete = moov.find(tag("mvex")).empty();
	uint32_t type;
	In trak(nullptr, 0);
	while (moov.next(&type, &trak)) {
		if (type != tag("trak")) {
			continue;
		}
		In mdia = trak.find(tag("mdia"));
		In hdlr = mdia.find(tag("hdlr"));
		hdlr.skip(8);
		const uint32_t h = hdlr.u(4);
		const int t = h == tag("vide") ? kVideoTrack : h == tag("soun") ? kAudioTrack : h == tag("meta") ? kMetaTrack : kTracks;
		if (t == kTracks || r->tracks[t].present) {
			return false;
		}
		Mp4Recording::Track &k = r->tracks[t];
		k.present = true;
		In mdhd = mdia.find(tag("mdhd"));
		mdhd.skip(20);
		k.timescale = mdhd.u(4);
		In elst = trak.find(tag("edts")).find(tag("elst"));
		if (!elst.empty()) {
			elst.skip(16 + 4);
			k.media_time = elst.u(4);
		}
		const uint8_t *entry = nullptr;
		size_t n = 0;
		In stsd = mdia.find(tag("minf")).find(tag("stbl")).find(tag("stsd"), &entry, &n);
		if (stsd.empty() || k.timescale == 0) {
			return false;
		}
		k.entry.assign(entry, entry + n);
		if (t == kVideoTrack) {
			stsd.skip(8 + 4);
			r->hevc = stsd.u(4) == tag("hvc1");
			stsd.skip(24);
			r->width = stsd.u(2);
			r->height = stsd.u(2);
		}
	}
	return r->tracks[kVideoTrack].present;
}

//! One fragment: its samples are added to @p r only when all of it makes sense.
bool
read_moof(const RecFile &f, const BoxAt &moof, const BoxAt &mdat, bool check, Mp4Recording *r)
{
	std::vector<uint8_t> d((size_t)moof.size - moof.header);
	if (!f.read_at(moof.at + moof.header, d.data(), d.size())) {
		return false;
	}
	struct Run
	{
		uint64_t offset = 0, bytes = 0;
		std::vector<uint32_t> sizes, durations;
		std::vector<bool> keys;
	} runs[kTracks];
	In in(d.data(), d.size());
	uint32_t type;
	In traf(nullptr, 0);
	while (in.next(&type, &traf)) {
		if (type != tag("traf")) {
			continue;
		}
		In tfhd = traf.find(tag("tfhd"));
		tfhd.skip(4);
		const uint32_t id = tfhd.u(4);
		In trun = traf.find(tag("trun"));
		if (id < 1 || id > kTracks || !r->tracks[id - 1].present || trun.u(4) != 0x00000701) {
			return false;
		}
		Run &u = runs[id - 1];
		const uint32_t n = trun.u(4);
		u.offset = moof.at + trun.u(4);
		for (uint32_t i = 0; i < n && trun.ok(); i++) {
			u.durations.push_back(trun.u(4));
			u.sizes.push_back(trun.u(4));
			u.keys.push_back(trun.u(4) == kKeyFlags);
			u.bytes += u.sizes.back();
		}
		if (!trun.ok() || u.offset < mdat.at + mdat.header || u.offset + u.bytes > mdat.at + mdat.size) {
			return false;
		}
	}
	if (!in.ok()) {
		return false;
	}
	const Run &meta = runs[kMetaTrack];
	if (meta.sizes.size() != runs[kVideoTrack].sizes.size() || meta.bytes != meta.sizes.size() * kMetaSample) {
		return false;
	}
	if (check) {
		std::vector<uint8_t> s;
		uint64_t at = runs[kVideoTrack].offset;
		for (const uint32_t n : runs[kVideoTrack].sizes) {
			s.resize(n);
			if (!f.read_at(at, s.data(), n) || !sample_is_whole(s.data(), n)) {
				return false;
			}
			at += n;
		}
	}
	std::vector<uint8_t> m((size_t)meta.bytes);
	if (!f.read_at(meta.offset, m.data(), m.size())) {
		return false;
	}
	for (size_t i = 0; i < meta.sizes.size(); i++) {
		dxrmedia::FrameMeta v;
		if (dxrmedia::decode_frame_meta(&m[i * kMetaSample], kMetaSample, v) && v.convergenceValid) {
			if (r->convergences.empty()) {
				r->convergence_source = (uint32_t)v.convergenceSource;
			}
			r->convergences.push_back(v.convergence);
		}
	}
	for (int t = 0; t < kTracks; t++) {
		const Run &u = runs[t];
		if (u.sizes.empty()) {
			continue;
		}
		Mp4Recording::Track &k = r->tracks[t];
		k.chunks.push_back({u.offset, (uint32_t)u.sizes.size()});
		for (size_t i = 0; i < u.sizes.size(); i++) {
			k.sizes.push_back(u.sizes[i]);
			k.durations.push_back(u.durations[i]);
			k.duration += u.durations[i];
			if (u.keys[i]) {
				k.keys.push_back((uint32_t)k.sizes.size());
			}
		}
	}
	return true;
}

} // namespace

std::vector<uint8_t>
mp4_header(const Mp4Setup &s)
{
	Mp4Recording r;
	r.width = s.width;
	r.height = s.height;
	r.created = (uint64_t)std::time(nullptr) + 2082844800u; // since 1904
	for (int t = 0; t < kTracks; t++) {
		Mp4Recording::Track &k = r.tracks[t];
		k.present = t != kAudioTrack || s.audio;
		k.timescale = t == kAudioTrack ? kAudioTimescale : kVideoTimescale;
		k.media_time = t == kAudioTrack ? s.audio_priming : 0;
		k.entry = sample_description(s, t);
	}
	Boxes b;
	b.box(tag("ftyp"), [&] {
		b.u32(tag("mp42"));
		b.u32(0);
		for (const uint32_t v : {tag("mp42"), tag("isom"), tag("iso2"), tag("iso6"), tag("mp41")}) {
			b.u32(v);
		}
		b.u32(s.hevc ? tag("hvc1") : tag("avc1"));
	});
	write_moov(b, r, true);
	b.box(tag("free"), [&] { b.zeros(std::max<uint32_t>(s.room, 64)); });
	return b.d;
}

std::vector<uint8_t>
Mp4Fragmenter::fragment(const Mp4Fragment &f)
{
	Boxes b;
	size_t offset_at[kTracks] = {};
	b.box(tag("moof"), [&] {
		b.full(tag("mfhd"), 0, 0, [&] { b.u32(++sequence_); });
		for (int t = 0; t < kTracks; t++) {
			const std::vector<Mp4Sample> &samples = f.tracks[(size_t)t];
			if (samples.empty()) {
				continue;
			}
			b.box(tag("traf"), [&] {
				b.full(tag("tfhd"), 0, 0x020000, [&] { b.u32(kTrackId[t]); }); // offsets from the moof
				b.full(tag("tfdt"), 1, 0, [&] { b.u64(time_[t]); });
				b.full(tag("trun"), 0, 0x000701, [&] {
					b.u32((uint32_t)samples.size());
					offset_at[t] = b.d.size();
					b.u32(0);
					for (const Mp4Sample &s : samples) {
						b.u32(s.duration);
						b.u32((uint32_t)s.data.size());
						b.u32(s.key ? kKeyFlags : kOtherFlags);
						time_[t] += s.duration;
					}
				});
			});
		}
	});
	b.box(tag("mdat"), [&] {
		for (int t = 0; t < kTracks; t++) {
			if (f.tracks[(size_t)t].empty()) {
				continue;
			}
			b.set32(offset_at[t], (uint32_t)b.d.size());
			for (const Mp4Sample &s : f.tracks[(size_t)t]) {
				b.bytes(s.data);
			}
		}
	});
	return b.d;
}

bool
mp4_read_recording(const RecFile &f, bool check, Mp4Recording *out, std::string *why)
{
	*out = Mp4Recording();
	const uint64_t size = f.size();
	BoxAt x;
	uint64_t at = 0;
	if (size == 0) {
		*why = "there is no picture in it";
		return false;
	}
	for (; at < size && box_at(f, at, size, &x); at += x.size) {
		if (x.type == tag("moov")) {
			break;
		}
		if (x.type != tag("ftyp") && x.type != tag("free") && x.type != tag("mdat")) {
			break;
		}
	}
	if (at >= size || x.at != at || x.type != tag("moov") || x.size > (1u << 30)) {
		*why = "it is not a recording of this app, or its start is damaged";
		return false;
	}
	std::vector<uint8_t> moov((size_t)x.size);
	if (!f.read_at(x.at, moov.data(), moov.size()) || !read_moov(moov, out)) {
		*why = "it is not a recording of this app, or its start is damaged";
		return false;
	}
	out->moov_at = x.at;
	if (out->complete) {
		return true;
	}
	at += x.size;
	if (!box_at(f, at, size, &x) || x.type != tag("free")) {
		*why = "there is no picture in it";
		return false;
	}
	at += x.size;
	out->data_at = out->end = at;
	// Where the fragments lie first, to know the last ones.
	std::vector<std::pair<BoxAt, BoxAt>> parts;
	BoxAt m;
	while (at < size && box_at(f, at, size, &x) && x.type == tag("moof") && x.size < (64u << 20) &&
	       box_at(f, at + x.size, size, &m) && m.type == tag("mdat")) {
		parts.push_back({x, m});
		at = m.at + m.size;
	}
	for (size_t i = 0; i < parts.size(); i++) {
		if (!read_moof(f, parts[i].first, parts[i].second, check && i + 10 >= parts.size(), out)) {
			break;
		}
		out->end = parts[i].second.at + parts[i].second.size;
	}
	if (out->tracks[kVideoTrack].sizes.empty()) {
		*why = "there is no picture in it";
		return false;
	}
	if (out->tracks[kAudioTrack].sizes.empty()) {
		out->tracks[kAudioTrack].present = false;
	}
	return true;
}

bool
mp4_complete(RecFile *f, const Mp4Recording &rec, const std::string &xmp, bool *front, std::string *why)
{
	const int die = test_hooks().die_at_step;
	Boxes index;
	write_moov(index, rec, false);
	index.box(tag("uuid"), [&] {
		index.bytes(dxrmedia::kXmpUuid, 16);
		index.bytes(xmp.data(), xmp.size());
	});
	const uint64_t end = f->size(); // a cut-off fragment at the end stays, inside the mdat
	// The room: what lies between the old moov's free box and the first fragment.
	BoxAt old, room;
	if (!box_at(*f, rec.moov_at, end, &old) || !box_at(*f, rec.moov_at + old.size, end, &room)) {
		*why = "the file cannot be read";
		return false;
	}
	const uint64_t from = room.at + 8, to = rec.data_at;
	*front = index.d.size() + 8 + 16 <= to - from;

	Boxes tail; // ends where the fragments begin
	const uint64_t media = 16 + (end - rec.data_at);
	uint64_t tail_at = to - 16;
	if (*front) {
		tail = index;
		const uint64_t rest = to - from - index.d.size() - 16;
		tail.u32((uint32_t)rest);
		tail.u32(tag("free"));
		tail_at = from;
	} else {
		if (die == 1) {
			f->write_at(end, index.d.data(), index.d.size() / 2, nullptr);
			return false;
		}
		if (!f->write_at(end, index.d.data(), index.d.size(), why)) {
			return false;
		}
	}
	if (*front && die == 1) {
		f->write_at(tail_at, tail.d.data(), tail.d.size() / 2, nullptr);
		return false;
	}
	Boxes mdat;
	mdat.u32(1);
	mdat.u32(tag("mdat"));
	mdat.u64(media);
	if ((*front && !f->write_at(tail_at, tail.d.data(), tail.d.size(), why)) ||
	    !f->write_at(to - 16, mdat.d.data(), 16, why)) {
		return false;
	}
	if (!f->sync()) {
		*why = "the disk did not take it";
		return false;
	}
	if (die == 2) {
		return false;
	}
	// The switch.
	Boxes sw;
	sw.u32((uint32_t)((*front ? from : to - 16) - rec.moov_at));
	sw.u32(tag("free"));
	if (!f->write_at(rec.moov_at, sw.d.data(), 8, why)) {
		return false;
	}
	f->sync();
	return die != 3;
}

} // namespace desktop
} // namespace dxrcam
