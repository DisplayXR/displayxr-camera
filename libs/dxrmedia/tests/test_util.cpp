// SPDX-License-Identifier: Apache-2.0
#include "test_util.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <cmath>
#include <fstream>
#include <iterator>

int g_failures = 0;
int g_checks = 0;

int test_finish(const char* name) {
	if (g_failures) {
		std::fprintf(stderr, "%s: %d of %d checks FAILED\n", name, g_failures, g_checks);
		return 1;
	}
	std::printf("%s: all %d checks passed\n", name, g_checks);
	return 0;
}

static void sink(void* ctx, void* data, int size) {
	auto* out = static_cast<std::vector<uint8_t>*>(ctx);
	const uint8_t* p = static_cast<const uint8_t*>(data);
	out->insert(out->end(), p, p + size);
}

std::vector<uint8_t> make_jpeg(int w, int h, int phase, int channels, int quality) {
	std::vector<uint8_t> px((size_t)w * h * channels);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			const float fx = (float)(x + phase), fy = (float)y;
			float v = 128.0f + 50.0f * std::sin(fx * 0.05f + fy * 0.02f) +
			          35.0f * std::sin(fx * 0.17f - fy * 0.09f);
			const uint8_t c = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
			uint8_t* p = &px[((size_t)y * w + x) * channels];
			for (int k = 0; k < channels; ++k) p[k] = (uint8_t)(c + 20 * k);
		}
	std::vector<uint8_t> out;
	stbi_write_jpg_to_func(sink, &out, w, h, channels, px.data(), quality);
	return out;
}

bool write_file(const std::string& path, const std::vector<uint8_t>& b) {
	std::ofstream o(path, std::ios::binary | std::ios::trunc);
	o.write(reinterpret_cast<const char*>(b.data()), (std::streamsize)b.size());
	return (bool)o;
}

std::vector<uint8_t> read_file(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string out_path(const std::string& name) { return std::string(DXRMEDIA_TEST_OUT) + "/" + name; }
