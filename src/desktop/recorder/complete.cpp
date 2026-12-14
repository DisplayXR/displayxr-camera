// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See complete.h.
 */

#include "complete.h"

#include "mp4_file.h"
#include "recorder_test_hooks.h"

#include "dxrmedia/xmp.h"

#include <algorithm>

namespace dxrcam {
namespace desktop {

namespace {

const char kRecording[] = ".recording.mp4";

bool
ends_with(const std::string &s, const std::string &end)
{
	return s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

//! @p clip, or the next free name like it: the number goes before "_sbs" (docs/FORMAT.md 1.1).
std::string
free_name(const std::string &clip)
{
	const std::string end = ends_with(clip, "_sbs.mp4") ? "_sbs.mp4" : ".mp4";
	std::string name = clip;
	for (int n = 1; rec_exists(name); n++) {
		name = clip.substr(0, clip.size() - end.size()) + "_" + std::to_string(n) + end;
	}
	return name;
}

} // namespace

std::string
recording_of(const std::string &clip)
{
	return clip.substr(0, clip.size() - 4) + kRecording;
}

std::string
sidecar_of(const std::string &recording)
{
	return recording.substr(0, recording.size() - 4) + ".xmp";
}

dxrmedia::StereoMeta
clip_meta(const dxrmedia::StereoMeta &base, uint32_t eye_w, uint32_t eye_h)
{
	dxrmedia::StereoMeta m = base;
	m.layout = "sbs-lr";
	m.eyeWidth = (int)eye_w;
	m.eyeHeight = (int)eye_h;
	m.pixelSource = "stream";
	if (!m.rectified) {
		m.rectified = true;
	}
	if (*m.rectified && m.alignment.empty()) {
		m.alignment = "parallel";
	}
	m.convergence.reset(); // the clip's own, at the end
	m.convergenceSource.clear();
	m.convergenceDistanceMm.reset();
	m.disparityMapIndex.reset(); // stills only
	m.disparityMapNear.reset();
	m.disparityMapFar.reset();
	m.disparityMapEye.clear();
	m.rawIndex.reset();
	return m;
}

RecorderResult
complete_recording(RecFile *f, const std::string &recording, const std::string &clip,
                   const dxrmedia::StereoMeta *base, bool *empty)
{
	RecorderResult r;
	r.path = recording;
	*empty = false;
	Mp4Recording rec;
	if (!mp4_read_recording(*f, base == nullptr, &rec, &r.error)) {
		*empty = rec.moov_at == 0 ? f->size() == 0 : true;
		return r;
	}
	r.codec = rec.hevc ? "hevc" : "h264";
	r.fast_start = true;
	if (!rec.complete) {
		const Mp4Recording::Track &v = rec.tracks[kVideoTrack];
		r.frames = v.sizes.size();
		r.duration_s = (double)v.duration / v.timescale;
		r.has_audio = rec.tracks[kAudioTrack].present;
		dxrmedia::StereoMeta m;
		if (base != nullptr) {
			m = *base;
		} else {
			std::string packet;
			if (!rec_read_all(sidecar_of(recording), &packet) || !dxrmedia::xmp_parse(packet, m)) {
				m = dxrmedia::StereoMeta();
				r.warning = "What the camera was is not known any more";
			}
			m = clip_meta(m, rec.width / 2, rec.height);
		}
		if (!rec.convergences.empty()) { // 3.2: the median of the clip
			std::vector<float> &c = rec.convergences;
			std::nth_element(c.begin(), c.begin() + (int64_t)(c.size() / 2), c.end());
			static const char *const source[] = {"auto", "tap", "manual"};
			m.convergence = c[c.size() / 2];
			m.convergenceSource = source[std::min<uint32_t>(rec.convergence_source, 2)];
		}
		std::string xmp, why;
		if (!dxrmedia::xmp_serialize(m, xmp, &why) || xmp.size() > dxrmedia::kMaxVideoXmpPacket) {
			// The calibration is not worth the clip.
			m.calibration.reset();
			m.calibrationJson.clear();
			r.warning = "The camera's calibration could not be stored";
			if (!dxrmedia::xmp_serialize(m, xmp, &why)) {
				r.error = "its metadata cannot be written: " + why;
				return r;
			}
		}
		if (!mp4_complete(f, rec, xmp, &r.fast_start, &why)) {
			r.error = why.empty() ? "it could not be completed" : why;
			return r;
		}
	}
	r.file_bytes = f->size();
	if (!rec.complete && !r.fast_start) {
		// Longer than the room in front: a copy with the index there (3.2), when it fits.
		const std::string copy = recording + ".tmp";
		f->close();
		if (rec_free_space(recording) > r.file_bytes + (64u << 20) &&
		    dxrmedia::mp4_copy_faststart(recording, copy)) {
			const std::string name = free_name(clip);
			if (rec_rename(copy, name)) {
				rec_remove(recording);
				rec_remove(sidecar_of(recording));
				r.fast_start = true;
				r.path = name;
				r.ok = true;
				return r;
			}
		}
		rec_remove(copy);
	}
	const std::string name = free_name(clip);
#ifdef _WIN32
	f->close(); // an open file keeps its name there
#endif
	if (!rec_rename(recording, name)) {
		r.error = "it could not be given its name";
		f->close();
		return r;
	}
	f->close();
	rec_remove(sidecar_of(recording));
	r.path = name;
	r.ok = true;
	return r;
}

// ---------------------------------------------------------------------------

std::vector<std::string>
find_interrupted(const std::string &folder)
{
	std::vector<std::string> out;
	for (const std::string &name : rec_list(folder)) {
		if (!ends_with(name, kRecording)) {
			continue;
		}
		const std::string path = folder + "/" + name;
		RecFile f;
		if (!f.open(path, nullptr)) {
			continue; // being recorded
		}
		if (f.size() == 0) { // cut off before its first picture: nothing to keep
			f.close();
			rec_remove(path);
			rec_remove(sidecar_of(path));
			continue;
		}
		out.push_back(path);
	}
	std::sort(out.begin(), out.end());
	return out;
}

RecorderResult
recover(const std::string &recording)
{
	RecorderResult r;
	r.path = recording;
	RecFile f;
	if (!ends_with(recording, kRecording)) {
		r.error = "it is not an interrupted recording";
	} else if (f.open(recording, &r.error)) {
		bool empty;
		const std::string clip = recording.substr(0, recording.size() - (sizeof(kRecording) - 1)) + ".mp4";
		r = complete_recording(&f, recording, clip, nullptr, &empty);
	}
	return r;
}

} // namespace desktop
} // namespace dxrcam
