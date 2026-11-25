// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  JPEG encoding, see jpeg_encode.h.
 */

#include "jpeg_encode.h"

#define STB_IMAGE_WRITE_STATIC // another file of the app has its own copy (the debug dumps)
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x) ((void)0)
#include "stb_image_write.h"

#ifdef __ANDROID__
#include <android/bitmap.h>
#include <android/data_space.h>
#include <dlfcn.h>
#endif

namespace dxrcam {

namespace {

#ifdef __ANDROID__
typedef int (*CompressFn)(const AndroidBitmapInfo *, int32_t, const void *, int32_t, int32_t, void *,
                          bool (*)(void *, const void *, size_t));

CompressFn
platform_compress()
{
	static CompressFn fn = []() -> CompressFn {
		void *lib = dlopen("libjnigraphics.so", RTLD_NOW | RTLD_LOCAL);
		return lib != nullptr ? (CompressFn)dlsym(lib, "AndroidBitmap_compress") : nullptr;
	}();
	return fn;
}

bool
append(void *ctx, const void *data, size_t size)
{
	auto *v = static_cast<std::vector<uint8_t> *>(ctx);
	v->insert(v->end(), (const uint8_t *)data, (const uint8_t *)data + size);
	return true;
}
#endif

void
stb_append(void *ctx, void *data, int size)
{
	auto *v = static_cast<std::vector<uint8_t> *>(ctx);
	v->insert(v->end(), (uint8_t *)data, (uint8_t *)data + size);
}

} // namespace

bool
encode_jpeg(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, int quality, std::vector<uint8_t> *out,
            bool *used_platform)
{
	out->clear();
	if (used_platform != nullptr) {
		*used_platform = false;
	}
	if (rgba == nullptr || w == 0 || h == 0 || stride < w * 4) {
		return false;
	}
#ifdef __ANDROID__
	if (CompressFn fn = platform_compress()) {
		AndroidBitmapInfo info = {};
		info.width = w;
		info.height = h;
		info.stride = stride;
		info.format = ANDROID_BITMAP_FORMAT_RGBA_8888;
		info.flags = ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE;
		out->reserve((size_t)w * h / 2);
		if (fn(&info, ADATASPACE_SRGB, rgba, ANDROID_BITMAP_COMPRESS_FORMAT_JPEG, quality, out, append) ==
		        ANDROID_BITMAP_RESULT_SUCCESS &&
		    !out->empty()) {
			if (used_platform != nullptr) {
				*used_platform = true;
			}
			return true;
		}
		out->clear();
	}
#endif
	// stb wants packed rows; drop alpha (3 components) row by row.
	std::vector<uint8_t> rgb((size_t)w * h * 3);
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *s = rgba + (size_t)y * stride;
		uint8_t *d = &rgb[(size_t)y * w * 3];
		for (uint32_t x = 0; x < w; x++) {
			d[3 * x] = s[4 * x];
			d[3 * x + 1] = s[4 * x + 1];
			d[3 * x + 2] = s[4 * x + 2];
		}
	}
	return stbi_write_jpg_to_func(stb_append, out, (int)w, (int)h, 3, rgb.data(), quality) != 0 && !out->empty();
}

} // namespace dxrcam
