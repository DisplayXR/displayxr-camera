// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Loading captures for the Review screen, on real files made with the app's
// own writer (dxrmedia + the JPEG encoder).
#include "check.h"

#include "jpeg_encode.h"
#include "review_media.h"

#include "dxrmedia/stills.h"

#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

using namespace dxrcam;

// A flat-colour eye with a marker block, so the two views are told apart.
static std::vector<uint8_t>
eye_jpeg(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
	std::vector<uint8_t> px((size_t)w * h * 4);
	for (uint32_t y = 0; y < h; y++) {
		for (uint32_t x = 0; x < w; x++) {
			uint8_t *p = &px[((size_t)y * w + x) * 4];
			p[0] = r;
			p[1] = g;
			p[2] = b;
			p[3] = 255;
		}
	}
	std::vector<uint8_t> jpg;
	encode_jpeg(px.data(), w, h, w * 4, 92, &jpg);
	return jpg;
}

static std::vector<uint8_t>
make_still(uint32_t w, uint32_t h, bool with_meta)
{
	const std::vector<uint8_t> l = eye_jpeg(w, h, 200, 40, 40), r = eye_jpeg(w, h, 40, 40, 200);
	dxrmedia::StillInputs in;
	in.left = l;
	in.right = r;
	dxrmedia::StillMeta meta;
	if (with_meta) {
		meta.stereo.convergence = 0.031;
		meta.stereo.focalFrac = 0.82;
		meta.stereo.baselineMm = 48.5;
		meta.stereo.facing = "rear";
		meta.stereo.cameraName = "Built-in 3D camera";
		meta.stereo.rectified = true;
	}
	std::vector<uint8_t> out;
	std::string err;
	CHECK(dxrmedia::write_still(in, meta, out, &err));
	return out;
}

static void
test_still_decodes_both_views()
{
	const std::vector<uint8_t> file = make_still(640, 480, true);
	ReviewStill s;
	std::string err;
	CHECK(load_review_still(file, 4096, &s, &err));
	CHECK(s.w == 640 && s.h == 480 && s.left.size() == 640u * 480 * 4 && s.right.size() == s.left.size());
	CHECK(s.media.stereo && !s.media.video);
	// Left is red, right is blue (JPEG tolerance).
	CHECK(s.left[0] > 150 && s.left[2] < 90);
	CHECK(s.right[2] > 150 && s.right[0] < 90);
	// The XMP: convergence (file sign, used as is), scale, the camera's own label.
	CHECK(s.media.has_convergence);
	CHECK_NEAR(s.media.as_shot, 0.031, 1e-6);
	CHECK(s.media.has_scale);
	CHECK_NEAR(s.media.focal_frac, 0.82, 1e-6);
	CHECK_NEAR(s.media.baseline_mm, 48.5, 1e-5);
	CHECK(s.media.camera_label == "Built-in 3D camera");
	CHECK(s.media.eye_w == 640 && s.media.eye_h == 480); // the writer fills the eye size
	// The rail's thumbnail of this capture.
	CHECK(s.thumb_w == 256 && s.thumb_h == 192 && s.thumb.size() == 256u * 192 * 4);
}

static void
test_still_scaled_to_display()
{
	const std::vector<uint8_t> file = make_still(1600, 1200, true);
	ReviewStill s;
	std::string err;
	CHECK(load_review_still(file, 800, &s, &err));
	CHECK(s.w == 800 && s.h == 600);
	CHECK(s.right.size() == 800u * 600 * 4);
	// The media keeps the FILE's eye size (the info line), not the displayed one.
	CHECK(s.media.eye_w == 1600 && s.media.eye_h == 1200);
}

static void
test_mono_and_foreign_files()
{
	// A plain JPEG (not ours, one view): shown in 2D, no metadata.
	const std::vector<uint8_t> mono = eye_jpeg(320, 240, 10, 200, 10);
	ReviewStill s;
	std::string err;
	CHECK(load_review_still(mono, 4096, &s, &err));
	CHECK(!s.media.stereo && s.right.empty() && !s.media.has_convergence && s.media.eye_w == 320);
	// An MPF pair without our XMP: stereo, but no suggested convergence.
	const std::vector<uint8_t> bare = make_still(320, 240, false);
	CHECK(load_review_still(bare, 4096, &s, &err));
	CHECK(s.media.stereo && !s.media.has_scale);
	// Damaged: truncated in the middle of the left view.
	std::vector<uint8_t> cut(bare.begin(), bare.begin() + (long)(bare.size() / 3));
	err.clear();
	CHECK(!load_review_still(cut, 4096, &s, &err) && !err.empty());
	// Not a JPEG at all.
	std::vector<uint8_t> junk(1000, 0x42);
	CHECK(!load_review_still(junk, 4096, &s, &err));
}

static void
test_read_fd()
{
	const std::vector<uint8_t> file = make_still(320, 240, true);
	char path[] = "/tmp/dxrcam_review_XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0);
	CHECK(write(fd, file.data(), file.size()) == (ssize_t)file.size());
	lseek(fd, 0, SEEK_SET);
	std::vector<uint8_t> back;
	CHECK(read_fd_fully(fd, &back, 1 << 26) && back == file);
	lseek(fd, 0, SEEK_SET);
	CHECK(!read_fd_fully(fd, &back, 100)); // over the cap
	close(fd);
	unlink(path);
}

int
main()
{
	test_still_decodes_both_views();
	test_still_scaled_to_display();
	test_mono_and_foreign_files();
	test_read_fd();
	return CHECK_DONE();
}
