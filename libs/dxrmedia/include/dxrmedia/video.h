// SPDX-License-Identifier: Apache-2.0
//
// dxrmedia — video side of the format (FORMAT.md 3): the 32-byte timed-metadata
// sample, and MP4 post-passes on a finished file (XMP uuid box, st3d box).
// The muxing itself is the app's (MediaMuxer); demuxing is the consumers'
// (MediaExtractor / FFmpeg). The readers here are for tests and debugging.
#pragma once

#include "dxrmedia/metadata.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dxrmedia {

constexpr const char* kMetadataMime = "application/x-displayxr-stereo";
constexpr size_t kFrameSampleSize = 32;

enum class ConvergenceSource : uint8_t { Auto = 0, Tap = 1, Manual = 2 };

// FORMAT.md 3.3 flags word.
enum FrameFlags : uint16_t {
	kFlagConvergenceValid = 1u << 0,          // convergence (offset 4)
	kFlagFocusValid = 1u << 1,                // focusDistanceMm (offset 20)
	kFlagSceneCut = 1u << 2,                  // a scene cut at this frame
	kFlagDisparityRangeValid = 1u << 3,       // disparityNear + disparityFar (12, 16)
	kFlagExposureValid = 1u << 4,             // exposureMs + iso (24, 28)
	kFlagConvergenceDistanceValid = 1u << 5,  // convergenceDistanceMm (8)
	kFlagsKnown = 0x3F,
};

// FORMAT.md 3.3. Set a *Valid bool only when the value is real: the encoder writes 0
// in every field whose bit is clear, and the decoder zeroes such fields so a reader
// cannot use them by accident.
struct FrameMeta {
	uint8_t version = 1;
	ConvergenceSource convergenceSource = ConvergenceSource::Auto;
	bool convergenceValid = false;          // bit 0
	bool focusValid = false;                // bit 1
	bool sceneCut = false;                  // bit 2
	bool disparityRangeValid = false;       // bit 3
	bool exposureValid = false;             // bit 4 (exposure and ISO)
	bool convergenceDistanceValid = false;  // bit 5
	// Decode: the raw flags word, including bits this version does not know.
	// Encode: ignored; the word is built from the bools above (unknown bits are 0).
	uint16_t flags = 0;
	float convergence = 0;
	float convergenceDistanceMm = 0;
	float disparityNear = 0;
	float disparityFar = 0;
	float focusDistanceMm = 0;
	float exposureMs = 0;
	uint16_t iso = 0;
	int16_t rightMinusLeftUs = 0;           // no validity bit
};

// Exactly 32 bytes, little-endian, version field forced to 1.
std::array<uint8_t, kFrameSampleSize> encode_frame_meta(const FrameMeta& m);
// Accepts samples of >= 32 bytes with version >= 1 (later versions append). Fields
// whose validity bit is clear come back 0.
bool decode_frame_meta(const uint8_t* data, size_t size, FrameMeta& out);
// Saturating conversion for the i16 field: (right - left) ns -> us.
int16_t saturate_delta_us(int64_t rightMinusLeftNs);

// XMP UUID BE7ACFCB-97A9-42E8-9C71-999491E3AFAC.
extern const uint8_t kXmpUuid[16];

// FORMAT.md 3.2: put `meta` (layout forced to "sbs-lr") as a top-level XMP uuid box
// into a finished MP4, in place. Appended at end of file (after moov). An existing
// top-level XMP uuid box is replaced: truncated off if it is the last box, otherwise
// turned into a `free` box of the same size. Never moves media data, so no chunk
// offset changes.
bool mp4_write_xmp(const std::string& path, const StereoMeta& meta, std::string* error = nullptr);
// Same with a ready-made packet.
bool mp4_write_xmp_packet(const std::string& path, const std::string& packet,
                          std::string* error = nullptr);

// FORMAT.md 3.2 (SHOULD): add `st3d` (stereo_mode 2 = left-right) to every video
// track's visual sample entry. moov grows by 13 bytes per entry. If moov is followed
// by a `free`/`skip` box large enough, the free box absorbs it (in place, no offsets
// change); otherwise the file is rewritten to `<path>.dxrtmp` and renamed, with
// stco/co64 chunk offsets that point past moov shifted. A sample entry that already
// has st3d is left alone (returns true, *added = 0).
bool mp4_add_st3d(const std::string& path, std::string* error = nullptr, int* added = nullptr);

struct Mp4Track {
	uint32_t trackId = 0;
	std::string handler;       // 'vide', 'soun', 'meta', ...
	std::string sampleEntry;   // 'hvc1', 'mp4a', 'mett', ...
	std::string mime;          // mett mime_format, if any
	bool hasSt3d = false;
	int st3dMode = -1;
	uint32_t sampleCount = 0;
};

struct Mp4Info {
	std::vector<std::string> topLevel;  // box types in file order
	std::vector<Mp4Track> tracks;
	bool hasXmp = false;
	std::string xmpPacket;
	int metadataTrack = -1;             // index into tracks of the dxr metadata track
};

// Walks the box tree (bounded). False on a structurally broken file.
bool mp4_probe(const std::string& path, Mp4Info& out, std::string* error = nullptr);

// Raw samples of track `trackId` via stsz/stsc/stco/co64 (at most `maxSamples`).
bool mp4_read_samples(const std::string& path, uint32_t trackId, size_t maxSamples,
                      std::vector<std::vector<uint8_t>>& samples, std::string* error = nullptr);

}  // namespace dxrmedia
