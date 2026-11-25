// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  What a crash or a killed process left in the app-private capture
 *         directory, put right at start-up (review #2). Pure C++ (POSIX
 *         files + libs/dxrmedia); host-tested on real files.
 *
 * The capture stage writes there first and publishes only finished files.
 * A clip keeps a sidecar `<name>.xmp` (its static XMP) from its start until it
 * is published, so its finalisation can be run again. At start-up, once per
 * process and before any capture:
 *  - a `.jpg` that reads as ours: publish it;
 *  - a `.mp4` that parses and carries st3d + its XMP: publish it;
 *  - a `.mp4` that parses but is not finalised, with its sidecar: run
 *    mp4_finalize again (the library guarantees a re-run completes it), then
 *    publish it;
 *  - anything else (truncated, unparseable, a clip without its sidecar): move
 *    it to `broken/` (never into the gallery; never silently deleted);
 *  - a sidecar whose clip is gone: remove it.
 * One log line per file.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {

struct SweepItem
{
	std::string name;   //!< file name in the directory
	std::string action; //!< publish | finalized+publish | quarantined | removed
	std::string why;
	bool video = false;
	int64_t mtime_ms = 0;
};

struct SweepResult
{
	std::vector<SweepItem> items;
	//! Files to publish now (full paths, in the directory).
	std::vector<SweepItem>
	to_publish() const;
};

//! Sidecar of a clip: "<clip>.xmp".
inline std::string
sidecar_path(const std::string &clip_path)
{
	return clip_path + ".xmp";
}

//! The directory's entries now (cheap: one readdir). Take it BEFORE any capture
//! can start, then sweep exactly these on any thread (review 2 #10): a file a
//! capture creates afterwards is never looked at.
std::vector<std::string>
capture_dir_snapshot(const std::string &dir);

//! Sweep the entries @p names of @p dir (a snapshot).
SweepResult
sweep_captures(const std::string &dir, const std::vector<std::string> &names);

//! Snapshot + sweep (tests, tools).
inline SweepResult
sweep_captures(const std::string &dir)
{
	return sweep_captures(dir, capture_dir_snapshot(dir));
}

} // namespace dxrcam
