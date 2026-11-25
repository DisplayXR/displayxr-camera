// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Start-up sweep, see capture_sweep.h.
 */

#include "capture_sweep.h"
#include "capture_list.h"

#include "dxrmedia/stills.h"
#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace dxrcam {

namespace {

bool
ends_with(const std::string &s, const std::string &x)
{
	return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}

bool
exists(const std::string &p)
{
	struct stat st;
	return stat(p.c_str(), &st) == 0;
}

int64_t
mtime_ms(const std::string &p)
{
	struct stat st;
	if (stat(p.c_str(), &st) != 0) {
		return 0;
	}
#ifdef __APPLE__
	return (int64_t)st.st_mtimespec.tv_sec * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
	return (int64_t)st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
}

bool
read_text(const std::string &p, std::string *out)
{
	std::ifstream f(p, std::ios::binary);
	if (!f) {
		return false;
	}
	std::ostringstream ss;
	ss << f.rdbuf();
	*out = ss.str();
	return true;
}

bool
quarantine(const std::string &dir, const std::string &name)
{
	const std::string bdir = dir + "/broken";
	mkdir(bdir.c_str(), 0755);
	return std::rename((dir + "/" + name).c_str(), (bdir + "/" + name).c_str()) == 0;
}

// Finished = carries its XMP. mp4_finalize_fd with an XMP returns OK only after
// that box is written and synced (dxrmedia video.cpp, execute(): xmpWritten is set
// after the appended write + sync); st3d is a SHOULD (FORMAT.md 3.2) and an entry
// already tagged, or one the post-pass cannot tag, legitimately has no new one.
bool
finalised(const dxrmedia::Mp4Info &info)
{
	return info.hasXmp;
}

} // namespace

std::vector<SweepItem>
SweepResult::to_publish() const
{
	std::vector<SweepItem> v;
	for (const SweepItem &i : items) {
		if (i.action == "publish" || i.action == "finalized+publish") {
			v.push_back(i);
		}
	}
	return v;
}

std::vector<std::string>
capture_dir_snapshot(const std::string &dir)
{
	std::vector<std::string> names;
	if (DIR *d = opendir(dir.c_str())) {
		while (struct dirent *e = readdir(d)) {
			const std::string n = e->d_name;
			if (n != "." && n != ".." && n != "broken") {
				names.push_back(n);
			}
		}
		closedir(d);
	}
	return names;
}

SweepResult
sweep_captures(const std::string &dir, const std::vector<std::string> &snapshot)
{
	SweepResult r;
	std::vector<std::string> names = snapshot;
	std::sort(names.begin(), names.end());
	for (const std::string &n : names) {
		const std::string p = dir + "/" + n;
		SweepItem it;
		it.name = n;
		it.mtime_ms = mtime_ms(p);
		if (!exists(p)) {
			continue; // gone since the snapshot (moved with its clip)
		}
		// Deleted in Review while it was being published, and the process died
		// before the publisher reported: the capture goes, never to the gallery.
		if (ends_with(n, ".deleted")) {
			const std::string base = p.substr(0, p.size() - 8);
			if (exists(base)) {
				std::remove(base.c_str());
				std::remove((base + ".xmp").c_str());
				it.name = n.substr(0, n.size() - 8);
				it.action = "removed";
				it.why = "deleted in Review before it was published";
				r.items.push_back(it);
			}
			std::remove(p.c_str());
			continue;
		}
		if (exists(capture_tombstone(p))) {
			continue; // removed with its tombstone (above or below in the listing)
		}
		if (ends_with(n, ".mp4.xmp")) {
			if (!exists(p.substr(0, p.size() - 4))) {
				std::remove(p.c_str());
				it.action = "removed";
				it.why = "a sidecar whose clip is gone";
				r.items.push_back(it);
			}
			continue; // handled with its clip
		}
		if (ends_with(n, ".jpg")) {
			const dxrmedia::StillFile f = dxrmedia::read_still_file(p);
			if (f.status == dxrmedia::ReadStatus::Ours) {
				it.action = "publish";
				it.why = "a finished still";
			} else {
				quarantine(dir, n);
				it.action = "quarantined";
				it.why = std::string("not a complete still (") + dxrmedia::to_string(f.status) +
				         (f.error.empty() ? "" : ": " + f.error) + ")";
			}
			r.items.push_back(it);
			continue;
		}
		if (ends_with(n, ".mp4")) {
			it.video = true;
			dxrmedia::Mp4Info info;
			std::string err;
			const std::string side = sidecar_path(p);
			if (!dxrmedia::mp4_probe(p, info, &err)) {
				quarantine(dir, n);
				if (exists(side)) {
					quarantine(dir, n + ".xmp");
				}
				it.action = "quarantined";
				it.why = "the clip does not parse (" + err + "): the muxer never closed it";
			} else if (finalised(info)) {
				std::remove(side.c_str());
				it.action = "publish";
				it.why = "a finished clip";
			} else {
				std::string packet;
				dxrmedia::StereoMeta meta;
				if (!read_text(side, &packet) || !dxrmedia::xmp_parse(packet, meta)) {
					quarantine(dir, n);
					it.action = "quarantined";
					it.why = "a closed clip without its sidecar XMP: cannot be finalised truthfully";
				} else {
					dxrmedia::Mp4FinalizeOptions opt;
					opt.addSt3d = true;
					opt.xmp = &meta;
					dxrmedia::Mp4FinalizeResult res;
					dxrmedia::Mp4Info after;
					const bool ok = dxrmedia::mp4_finalize(p, opt, &res, &err);
					if (ok && dxrmedia::mp4_probe(p, after, &err) && finalised(after)) {
						std::remove(side.c_str()); // only once the XMP is really in the file
						it.action = "finalized+publish";
						it.why = "finalisation completed at start-up";
					} else if (ok) {
						// OK without the XMP readable (not expected, see finalised()): keep the
						// clip and its sidecar where they are for the next start, never broken/.
						it.action = "kept";
						it.why = "finalised but its XMP does not read back: left for the next start";
					} else {
						quarantine(dir, n);
						quarantine(dir, n + ".xmp");
						it.action = "quarantined";
						it.why = "mp4_finalize failed: " + err;
					}
				}
			}
			r.items.push_back(it);
			continue;
		}
		quarantine(dir, n);
		it.action = "quarantined";
		it.why = "not a capture file";
		r.items.push_back(it);
	}
	return r;
}

} // namespace dxrcam
