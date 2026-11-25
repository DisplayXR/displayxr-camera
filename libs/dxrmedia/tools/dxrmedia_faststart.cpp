// SPDX-License-Identifier: Apache-2.0
// dxrmedia-faststart <in.mp4> <out.mp4>: write a fast-start copy (moov before mdat).
#include "dxrmedia/video.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
	if (argc != 3) {
		std::fprintf(stderr, "usage: dxrmedia-faststart <in.mp4> <out.mp4>\n");
		return 2;
	}
	dxrmedia::Mp4FastStartResult r;
	std::string e;
	if (!dxrmedia::mp4_copy_faststart(argv[1], argv[2], &r, &e)) {
		std::fprintf(stderr, "%s: %s\n", argv[1], e.c_str());
		return 1;
	}
	std::printf("%s -> %s: %llu bytes, moov %llu B%s%s\n", argv[1], argv[2], (unsigned long long)r.bytesWritten,
	            (unsigned long long)r.moovBytes, r.copiedAsIs ? ", already fast start (copied as is)" : "",
	            r.co64Promoted ? ", stco promoted to co64" : "");
	return 0;
}
