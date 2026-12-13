// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  File calls, see file_util.h.
 */

#include "file_util.h"

#include <algorithm>
#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <share.h>
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace dxrcam {

#ifdef _WIN32

namespace {
std::wstring
wide(const std::string &s)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)std::max(0, n), L'\0');
	if (n > 0) {
		MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
	}
	return w;
}
} // namespace

bool
file_exists(const std::string &path)
{
	return GetFileAttributesW(wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool
write_new_file(const std::string &path, const std::vector<uint8_t> &bytes, bool *exists)
{
	if (exists != nullptr) {
		*exists = false;
	}
	const std::wstring w = wide(path);
	int fd = -1;
	const errno_t e =
	    _wsopen_s(&fd, w.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _SH_DENYWR, _S_IREAD | _S_IWRITE);
	if (e != 0 || fd < 0) {
		if (exists != nullptr) {
			*exists = e == EEXIST;
		}
		return false;
	}
	size_t done = 0;
	bool ok = true;
	while (ok && done < bytes.size()) {
		const unsigned n = (unsigned)std::min<size_t>(bytes.size() - done, 1u << 30);
		const int wrote = _write(fd, bytes.data() + done, n);
		ok = wrote > 0;
		done += ok ? (size_t)wrote : 0;
	}
	ok = ok && _commit(fd) == 0;
	_close(fd);
	if (!ok) {
		_wunlink(w.c_str());
	}
	return ok;
}

#else

bool
file_exists(const std::string &path)
{
	return access(path.c_str(), F_OK) == 0;
}

bool
write_new_file(const std::string &path, const std::vector<uint8_t> &bytes, bool *exists)
{
	if (exists != nullptr) {
		*exists = false;
	}
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) {
		if (exists != nullptr) {
			*exists = errno == EEXIST;
		}
		return false;
	}
	size_t done = 0;
	while (done < bytes.size()) {
		const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
		if (n <= 0) {
			close(fd);
			unlink(path.c_str());
			return false;
		}
		done += (size_t)n;
	}
	const bool ok = fsync(fd) == 0;
	close(fd);
	if (!ok) {
		unlink(path.c_str());
	}
	return ok;
}

#endif

} // namespace dxrcam
