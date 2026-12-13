// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The clip's MP4 (displayxr-media docs/FORMAT.md section 3), written so
 *         that a recording cut off at any moment can be completed.
 *
 * While recording the file is a fragmented MP4:
 *
 *     ftyp | moov (no samples) | free (room) | moof mdat | moof mdat | ...
 *
 * one moof + mdat a second, each written whole. Completing it, after stop() or
 * after a crash alike, reads the fragments back and puts the ordinary index
 * (every sample of the clip) and the metadata into the room:
 *
 *     ftyp | free | moov | uuid (XMP) | free | mdat (the fragments, as they are)
 *
 * No picture or sound is copied, so this takes no time and no disk space, and
 * the file is "fast start". It is written to the room first and then switched
 * to by ONE 8-byte write (the old moov's header becomes a free box that ends
 * where the new moov begins): before it the file is the recording, after it
 * the clip. A clip too long for the room gets the index at its end in the same
 * way; complete_recording() (complete.h) then makes the fast-start copy.
 *
 * Why not FFmpeg's muxer: it has no `mett` track (the format's per-frame
 * metadata) and completes a fragmented file by copying it.
 */

#pragma once

#include "rec_file.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {
namespace desktop {

constexpr uint32_t kVideoTimescale = 90000;
constexpr uint32_t kAudioTimescale = 48000;
constexpr uint32_t kMetaSample = 32; //!< bytes, dxrmedia::kFrameSampleSize
constexpr uint32_t kIndexRoom = 1u << 20;

enum TrackKind
{
	kVideoTrack,
	kAudioTrack,
	kMetaTrack,
	kTracks,
};

struct Mp4Setup
{
	bool hevc = true;
	uint32_t width = 0, height = 0;    //!< the whole side-by-side frame
	std::vector<uint8_t> video_config; //!< hvcC / avcC content
	bool audio = false;
	std::vector<uint8_t> audio_config; //!< AudioSpecificConfig
	uint32_t audio_priming = 0;        //!< samples the decoder throws away in front
	uint32_t audio_bitrate = 0;
	uint32_t room = kIndexRoom;
};

struct Mp4Sample
{
	std::vector<uint8_t> data;
	uint32_t duration = 0; //!< in the track's timescale
	bool key = true;
};

struct Mp4Fragment
{
	std::array<std::vector<Mp4Sample>, kTracks> tracks;
};

//! What comes before the first fragment.
std::vector<uint8_t>
mp4_header(const Mp4Setup &setup);

//! Makes the fragments of one recording, in order.
class Mp4Fragmenter
{
public:
	std::vector<uint8_t>
	fragment(const Mp4Fragment &f);

private:
	uint32_t sequence_ = 0;
	uint64_t time_[kTracks] = {};
};

//! A recording (or a finished clip of ours) as it is on the disk.
struct Mp4Recording
{
	struct Chunk
	{
		uint64_t offset;
		uint32_t samples;
	};
	struct Track
	{
		bool present = false;
		uint32_t timescale = 0;
		uint32_t media_time = 0;         //!< the edit list's start
		std::vector<uint8_t> entry;      //!< the stsd box
		std::vector<uint32_t> sizes, durations, keys;
		std::vector<Chunk> chunks;
		uint64_t duration = 0;
	};
	bool complete = false; //!< already a finished clip: nothing to do but to name it
	uint32_t width = 0, height = 0;
	bool hevc = true;
	Track tracks[kTracks];
	uint64_t created = 0;
	std::vector<float> convergences;     //!< the valid ones
	uint32_t convergence_source = 0;     //!< of the first valid one
	uint64_t moov_at = 0, data_at = 0;   //!< the old moov; the first fragment
	uint64_t end = 0;                    //!< of the last whole fragment
};

/*!
 * Reads @p f up to its last whole fragment. @p check: also that the pictures of
 * the last fragments are there and not a hole (after a power cut). false, with
 * @p why, when it is not one of our recordings or has no picture.
 */
bool
mp4_read_recording(const RecFile &f, bool check, Mp4Recording *out, std::string *why);

//! Completes it in place as described above. @p xmp: the packet. @p front: the index
//! went to the front. On failure the file is still the recording.
bool
mp4_complete(RecFile *f, const Mp4Recording &rec, const std::string &xmp, bool *front, std::string *why);

} // namespace desktop
} // namespace dxrcam
