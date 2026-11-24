// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

extern int g_failures;
extern int g_checks;

#define CHECK(cond)                                                                    \
	do {                                                                               \
		++g_checks;                                                                    \
		if (!(cond)) {                                                                 \
			std::fprintf(stderr, "  FAIL: %s  (%s:%d)\n", #cond, __FILE__, __LINE__);  \
			++g_failures;                                                              \
		}                                                                              \
	} while (0)

#define CHECK_MSG(cond, msg)                                                                  \
	do {                                                                                      \
		++g_checks;                                                                           \
		if (!(cond)) {                                                                        \
			std::fprintf(stderr, "  FAIL: %s — %s  (%s:%d)\n", #cond, std::string(msg).c_str(), \
			             __FILE__, __LINE__);                                                 \
			++g_failures;                                                                     \
		}                                                                                     \
	} while (0)

int test_finish(const char* name);

// A textured RGB (or grey when channels == 1) JPEG made with stb_image_write.
// `phase` shifts the pattern horizontally (a fake disparity).
std::vector<uint8_t> make_jpeg(int w, int h, int phase, int channels = 3, int quality = 90);

bool write_file(const std::string& path, const std::vector<uint8_t>& b);
std::vector<uint8_t> read_file(const std::string& path);
std::string out_path(const std::string& name);
