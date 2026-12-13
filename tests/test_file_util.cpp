// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// A capture never overwrites another file (file_util.h), in a path with
// characters outside ASCII.
#include "check.h"
#include "file_util.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace dxrcam;
namespace fs = std::filesystem;

int
main()
{
	const fs::path dir = fs::temp_directory_path() / fs::u8path("dxrcam_t\xC3\xA9st_file_util");
	fs::create_directories(dir);
	const fs::path p = dir / "a.bin";
	fs::remove(p);
	const std::string path = p.u8string();
	const std::vector<uint8_t> one = {1, 2, 13, 10, 0, 26, 5}, two = {9, 9};
	CHECK(!file_exists(path));
	bool exists = true;
	CHECK(write_new_file(path, one, &exists) && !exists);
	CHECK(file_exists(path));
	CHECK(!write_new_file(path, two, &exists) && exists); // refused, and says why
	CHECK(fs::file_size(p) == one.size());              // untouched, no text-mode translation
	{
		std::ifstream in(p, std::ios::binary);
		std::vector<uint8_t> got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		CHECK(got == one);
	}
	CHECK(!write_new_file((dir / "missing" / "b.bin").u8string(), one, &exists) && !exists);
	fs::remove_all(dir);
	return CHECK_DONE();
}
