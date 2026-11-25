// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Review #2: the start-up sweep on real files: finished files are published, a
// closed but unfinalised clip with its sidecar is finalised and published, a
// broken file goes to broken/ (never to the gallery, never silently deleted),
// an orphan sidecar is removed.
#include "capture_meta.h"
#include "capture_sweep.h"
#include "check.h"
#include "jpeg_encode.h"
#include "mp4_builder.h"

#include "dxrmedia/stills.h"
#include "dxrmedia/xmp.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dxrcam;

static void
put(const std::string &p, const std::vector<uint8_t> &b)
{
	FILE *f = std::fopen(p.c_str(), "wb");
	std::fwrite(b.data(), 1, b.size(), f);
	std::fclose(f);
}

static void
put_text(const std::string &p, const std::string &s)
{
	FILE *f = std::fopen(p.c_str(), "wb");
	std::fwrite(s.data(), 1, s.size(), f);
	std::fclose(f);
}

static bool
there(const std::string &p)
{
	struct stat st;
	return stat(p.c_str(), &st) == 0;
}

static const SweepItem *
find(const SweepResult &r, const std::string &n)
{
	for (const SweepItem &i : r.items) {
		if (i.name == n) {
			return &i;
		}
	}
	return nullptr;
}

int
main()
{
	char tmpl[] = "/tmp/dxrcam-sweep-XXXXXX";
	const std::string dir = mkdtemp(tmpl);

	// A finished still.
	std::vector<uint8_t> px((size_t)2 * 32 * 24 * 4, 128), l, r, still;
	encode_jpeg(px.data(), 32, 24, 32 * 2 * 4, 90, &l);
	encode_jpeg(px.data() + 32 * 4, 32, 24, 32 * 2 * 4, 90, &r);
	dxrmedia::StillInputs in;
	in.left = l;
	in.right = r;
	dxrmedia::StillMeta meta;
	meta.stereo.convergence = 0.01;
	CHECK(dxrmedia::write_still(in, meta, still));
	put(dir + "/DXR_20261124_100000.jpg", still);
	// The same still cut short (a crash while writing).
	put(dir + "/DXR_20261124_100001.jpg", std::vector<uint8_t>(still.begin(), still.begin() + (long)still.size() / 2));
	// A closed but unfinalised clip (MediaMuxer stopped; the process died before mp4_finalize) + its sidecar.
	const std::vector<uint8_t> mp4 = mp4b::build_mp4(mp4b::two_tracks(), mp4b::LayoutSpec());
	put(dir + "/DXR_20261124_100002_sbs.mp4", mp4);
	dxrmedia::StereoMeta xm;
	xm.convergence = 0.015;
	xm.eyeWidth = 320;
	xm.eyeHeight = 180;
	std::string packet;
	CHECK(dxrmedia::xmp_serialize(xm, packet));
	put_text(dir + "/DXR_20261124_100002_sbs.mp4.xmp", packet);
	// A closed clip WITHOUT its sidecar.
	put(dir + "/DXR_20261124_100003_sbs.mp4", mp4);
	// A clip the muxer never closed (no moov).
	put(dir + "/DXR_20261124_100004_sbs.mp4", mp4b::box("mdat", std::vector<uint8_t>(4096, 7)));
	put_text(dir + "/DXR_20261124_100004_sbs.mp4.xmp", packet);
	// An orphan sidecar; and a stray file.
	put_text(dir + "/DXR_20261124_100005_sbs.mp4.xmp", packet);
	put_text(dir + "/junk.tmp", "x");

	// Review 2 #10: the sweep runs on a snapshot taken before any capture starts;
	// a file a capture creates afterwards (here: a clip being recorded) is untouched.
	const std::vector<std::string> snap = capture_dir_snapshot(dir);
	put(dir + "/DXR_20261124_100009_sbs.mp4", mp4b::box("mdat", std::vector<uint8_t>(64, 1))); // "in progress"
	const SweepResult res = sweep_captures(dir, snap);
	CHECK(there(dir + "/DXR_20261124_100009_sbs.mp4") && find(res, "DXR_20261124_100009_sbs.mp4") == nullptr);
	std::remove((dir + "/DXR_20261124_100009_sbs.mp4").c_str());
	for (const SweepItem &i : res.items) {
		std::printf("  %-38s %-18s %s\n", i.name.c_str(), i.action.c_str(), i.why.c_str());
	}
	const SweepItem *a = find(res, "DXR_20261124_100000.jpg");
	CHECK(a && a->action == "publish" && !a->video);
	a = find(res, "DXR_20261124_100001.jpg");
	CHECK(a && a->action == "quarantined");
	CHECK(there(dir + "/broken/DXR_20261124_100001.jpg") && !there(dir + "/DXR_20261124_100001.jpg"));
	a = find(res, "DXR_20261124_100002_sbs.mp4");
	CHECK(a && a->action == "finalized+publish" && a->video);
	dxrmedia::Mp4Info info;
	CHECK(dxrmedia::mp4_probe(dir + "/DXR_20261124_100002_sbs.mp4", info));
	CHECK(info.hasXmp && info.tracks.size() >= 1 && info.tracks[0].hasSt3d);
	dxrmedia::StereoMeta back;
	CHECK(dxrmedia::xmp_parse(info.xmpPacket, back) && back.convergence && *back.convergence == 0.015);
	CHECK(!there(dir + "/DXR_20261124_100002_sbs.mp4.xmp"));
	a = find(res, "DXR_20261124_100003_sbs.mp4");
	CHECK(a && a->action == "quarantined" && there(dir + "/broken/DXR_20261124_100003_sbs.mp4"));
	a = find(res, "DXR_20261124_100004_sbs.mp4");
	CHECK(a && a->action == "quarantined" && there(dir + "/broken/DXR_20261124_100004_sbs.mp4") &&
	      there(dir + "/broken/DXR_20261124_100004_sbs.mp4.xmp"));
	CHECK(find(res, "DXR_20261124_100004_sbs.mp4.xmp") == nullptr); // moved with its clip, not "removed"
	a = find(res, "DXR_20261124_100005_sbs.mp4.xmp");
	CHECK(a && a->action == "removed" && !there(dir + "/DXR_20261124_100005_sbs.mp4.xmp"));
	CHECK(find(res, "junk.tmp") && find(res, "junk.tmp")->action == "quarantined");
	CHECK(res.to_publish().size() == 2);

	// PR #12 review #3: a capture deleted in Review while it was being published,
	// the process killed before the publisher reported: its tombstone makes the
	// sweep REMOVE it (file, sidecar, marker), never publish it. An orphan marker
	// (the capture already gone) is cleaned up.
	{
		const std::string d2 = dir + "/tomb";
		mkdir(d2.c_str(), 0700);
		put(d2 + "/DXR_20261124_110000.jpg", still);
		put_text(d2 + "/DXR_20261124_110000.jpg.deleted", "");
		put(d2 + "/DXR_20261124_110001_sbs.mp4", mp4);
		put_text(d2 + "/DXR_20261124_110001_sbs.mp4.xmp", packet);
		put_text(d2 + "/DXR_20261124_110001_sbs.mp4.deleted", "");
		put_text(d2 + "/DXR_20261124_110002.jpg.deleted", ""); // orphan
		put(d2 + "/DXR_20261124_110003.jpg", still);           // not deleted: published as usual
		const SweepResult t = sweep_captures(d2, capture_dir_snapshot(d2));
		CHECK(t.to_publish().size() == 1 && t.to_publish()[0].name == "DXR_20261124_110003.jpg");
		const SweepItem *x = find(t, "DXR_20261124_110000.jpg");
		CHECK(x && x->action == "removed");
		x = find(t, "DXR_20261124_110001_sbs.mp4");
		CHECK(x && x->action == "removed");
		CHECK(!there(d2 + "/DXR_20261124_110000.jpg") && !there(d2 + "/DXR_20261124_110000.jpg.deleted"));
		CHECK(!there(d2 + "/DXR_20261124_110001_sbs.mp4") && !there(d2 + "/DXR_20261124_110001_sbs.mp4.xmp") &&
		      !there(d2 + "/DXR_20261124_110001_sbs.mp4.deleted"));
		CHECK(!there(d2 + "/DXR_20261124_110002.jpg.deleted"));
		CHECK(!there(d2 + "/broken")); // nothing quarantined
	}

	// Review 2 #10: a clip finished WITHOUT st3d (already tagged / untaggable entry) but
	// with its XMP is finished: published, never quarantined once its sidecar is gone.
	{
		dxrmedia::Mp4FinalizeOptions xo;
		xo.addSt3d = false;
		xo.xmp = &xm;
		const std::string p = dir + "/DXR_20261124_100006_sbs.mp4";
		put(p, mp4);
		CHECK(dxrmedia::mp4_finalize(p, xo));
		const SweepResult r2 = sweep_captures(dir);
		const SweepItem *x = find(r2, "DXR_20261124_100006_sbs.mp4");
		CHECK(x && x->action == "publish");
		std::remove(p.c_str());
	}

	// A second sweep: the published files are still there (the host deletes them
	// after the copy), finished now, and published again; nothing else moves.
	const SweepResult again = sweep_captures(dir);
	CHECK(again.to_publish().size() == 2);
	CHECK(find(again, "DXR_20261124_100002_sbs.mp4")->action == "publish");

	std::string cmd = "rm -rf '" + dir + "'";
	(void)std::system(cmd.c_str());
	return CHECK_DONE();
}
