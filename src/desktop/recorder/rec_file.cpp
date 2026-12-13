// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Files for the recorder, see rec_file.h.
 */

#include "rec_file.h"

#include "recorder_test_hooks.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace dxrcam {
namespace desktop {

TestHooks &
test_hooks()
{
	static TestHooks h;
	return h;
}

RecFile::~RecFile()
{
	close();
}

#ifdef _WIN32

namespace {

std::wstring
wide(const std::string &s)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
	if (n > 0) {
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
	}
	return w;
}

std::string
narrow(const wchar_t *w)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s((size_t)(n > 1 ? n - 1 : 0), '\0');
	if (n > 1) {
		WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	}
	return s;
}

std::string
words(DWORD e)
{
	switch (e) {
	case ERROR_DISK_FULL:
	case ERROR_HANDLE_DISK_FULL: return "the disk is full";
	case ERROR_ACCESS_DENIED: return "no permission to write there";
	case ERROR_PATH_NOT_FOUND: return "the folder does not exist";
	case ERROR_FILE_EXISTS: return "a file of that name exists";
	case ERROR_SHARING_VIOLATION: return "the file is in use";
	default: return "system error " + std::to_string(e);
	}
}

// Others may read it while it is recorded, not write it: the exclusive part.
void *
open_file(const std::string &path, DWORD how, std::string *why)
{
	HANDLE h = CreateFileW(wide(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, how,
	                       FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		if (why != nullptr) {
			*why = words(GetLastError());
		}
		return nullptr;
	}
	return h;
}

OVERLAPPED
at(uint64_t offset)
{
	OVERLAPPED o = {};
	o.Offset = (DWORD)offset;
	o.OffsetHigh = (DWORD)(offset >> 32);
	return o;
}

} // namespace

bool
RecFile::create(const std::string &path, std::string *why)
{
	close();
	h_ = open_file(path, CREATE_NEW, why);
	return h_ != nullptr;
}

bool
RecFile::open(const std::string &path, std::string *why)
{
	close();
	h_ = open_file(path, OPEN_EXISTING, why);
	return h_ != nullptr;
}

void
RecFile::close()
{
	if (h_ != nullptr) {
		CloseHandle(h_);
		h_ = nullptr;
	}
}

bool
RecFile::is_open() const
{
	return h_ != nullptr;
}

bool
RecFile::read_at(uint64_t offset, void *data, size_t size) const
{
	uint8_t *p = (uint8_t *)data;
	while (size > 0) {
		OVERLAPPED o = at(offset);
		DWORD got = 0;
		const DWORD want = (DWORD)(size < (1u << 30) ? size : (1u << 30));
		if (!ReadFile(h_, p, want, &got, &o) || got == 0) {
			return false;
		}
		p += got;
		offset += got;
		size -= got;
	}
	return true;
}

static bool
write_some(void *h, uint64_t offset, const uint8_t *p, size_t size, std::string *why)
{
	while (size > 0) {
		OVERLAPPED o = at(offset);
		DWORD put = 0;
		const DWORD want = (DWORD)(size < (1u << 30) ? size : (1u << 30));
		if (!WriteFile(h, p, want, &put, &o) || put == 0) {
			if (why != nullptr) {
				*why = words(GetLastError());
			}
			return false;
		}
		p += put;
		offset += put;
		size -= put;
	}
	return true;
}

bool
RecFile::sync()
{
	return FlushFileBuffers(h_) != 0;
}

uint64_t
RecFile::size() const
{
	LARGE_INTEGER n;
	return GetFileSizeEx(h_, &n) ? (uint64_t)n.QuadPart : 0;
}

bool
rec_exists(const std::string &path)
{
	return GetFileAttributesW(wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool
rec_remove(const std::string &path)
{
	return DeleteFileW(wide(path).c_str()) != 0;
}

bool
rec_rename(const std::string &from, const std::string &to)
{
	return MoveFileExW(wide(from).c_str(), wide(to).c_str(), MOVEFILE_WRITE_THROUGH) != 0;
}

static FILE *
open_stdio(const std::string &path, const char *mode)
{
	return _wfopen(wide(path).c_str(), wide(mode).c_str());
}

std::vector<std::string>
rec_list(const std::string &folder)
{
	std::vector<std::string> out;
	WIN32_FIND_DATAW d;
	HANDLE h = FindFirstFileW(wide(folder + "/*").c_str(), &d);
	if (h == INVALID_HANDLE_VALUE) {
		return out;
	}
	do {
		if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
			out.push_back(narrow(d.cFileName));
		}
	} while (FindNextFileW(h, &d));
	FindClose(h);
	return out;
}

uint64_t
rec_free_space(const std::string &path)
{
	const size_t slash = path.find_last_of("/\\");
	const std::string folder = slash == std::string::npos ? "." : path.substr(0, slash + 1);
	ULARGE_INTEGER n;
	return GetDiskFreeSpaceExW(wide(folder).c_str(), &n, nullptr, nullptr) ? n.QuadPart : UINT64_MAX;
}

#else // POSIX

namespace {

std::string
words(int e)
{
	switch (e) {
	case ENOSPC:
	case EDQUOT: return "the disk is full";
	case EACCES:
	case EPERM:
	case EROFS: return "no permission to write there";
	case ENOENT: return "the folder does not exist";
	case EEXIST: return "a file of that name exists";
	case EWOULDBLOCK: return "the file is in use";
	default: return std::strerror(e);
	}
}

int
open_file(const std::string &path, int flags, std::string *why)
{
#ifdef O_EXLOCK
	flags |= O_EXLOCK | O_NONBLOCK; // opened and locked in one step
#endif
	int fd = ::open(path.c_str(), flags | O_RDWR | O_CLOEXEC, 0644);
	if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
		::close(fd);
		fd = -1;
		errno = EWOULDBLOCK;
	}
	if (fd < 0 && why != nullptr) {
		*why = words(errno);
	}
	return fd;
}

} // namespace

bool
RecFile::create(const std::string &path, std::string *why)
{
	close();
	fd_ = open_file(path, O_CREAT | O_EXCL, why);
	return fd_ >= 0;
}

bool
RecFile::open(const std::string &path, std::string *why)
{
	close();
	fd_ = open_file(path, 0, why);
	return fd_ >= 0;
}

void
RecFile::close()
{
	if (fd_ >= 0) {
		::close(fd_);
		fd_ = -1;
	}
}

bool
RecFile::is_open() const
{
	return fd_ >= 0;
}

bool
RecFile::read_at(uint64_t offset, void *data, size_t size) const
{
	uint8_t *p = (uint8_t *)data;
	while (size > 0) {
		const ssize_t got = pread(fd_, p, size < (1u << 30) ? size : (1u << 30), (off_t)offset);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			return false;
		}
		p += got;
		offset += (uint64_t)got;
		size -= (size_t)got;
	}
	return true;
}

static bool
write_some(int fd, uint64_t offset, const uint8_t *p, size_t size, std::string *why)
{
	while (size > 0) {
		const ssize_t put = pwrite(fd, p, size < (1u << 30) ? size : (1u << 30), (off_t)offset);
		if (put < 0 && errno == EINTR) {
			continue;
		}
		if (put <= 0) {
			if (why != nullptr) {
				*why = words(put == 0 ? ENOSPC : errno);
			}
			return false;
		}
		p += put;
		offset += (uint64_t)put;
		size -= (size_t)put;
	}
	return true;
}

bool
RecFile::sync()
{
#ifdef __APPLE__
	if (fcntl(fd_, F_FULLFSYNC) == 0) { // fsync() stops at the drive's own cache
		return true;
	}
#endif
	return fsync(fd_) == 0;
}

uint64_t
RecFile::size() const
{
	struct stat st;
	return fstat(fd_, &st) == 0 ? (uint64_t)st.st_size : 0;
}

bool
rec_exists(const std::string &path)
{
	struct stat st;
	return lstat(path.c_str(), &st) == 0;
}

bool
rec_remove(const std::string &path)
{
	return unlink(path.c_str()) == 0;
}

bool
rec_rename(const std::string &from, const std::string &to)
{
#ifdef __APPLE__
	if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) {
		return true;
	}
	if (errno != ENOTSUP && errno != EINVAL) {
		return false;
	}
#endif
	// A file system without the exclusive form (exFAT): a check and a rename.
	return !rec_exists(to) && rename(from.c_str(), to.c_str()) == 0;
}

static FILE *
open_stdio(const std::string &path, const char *mode)
{
	return fopen(path.c_str(), mode);
}

std::vector<std::string>
rec_list(const std::string &folder)
{
	std::vector<std::string> out;
	DIR *d = opendir(folder.c_str());
	if (d == nullptr) {
		return out;
	}
	while (const dirent *e = readdir(d)) {
		out.push_back(e->d_name);
	}
	closedir(d);
	return out;
}

uint64_t
rec_free_space(const std::string &path)
{
	const size_t slash = path.find_last_of('/');
	const std::string folder = slash == std::string::npos ? "." : path.substr(0, slash + 1);
	struct statvfs v;
	return statvfs(folder.c_str(), &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : UINT64_MAX;
}

#endif

bool
RecFile::write_at(uint64_t offset, const void *data, size_t size, std::string *why)
{
#ifdef _WIN32
	void *const h = h_;
#else
	const int h = fd_;
#endif
	const uint64_t limit = test_hooks().file_limit;
	if (limit != 0 && offset + size > limit) {
		// As a disk does it: what fits is written, then the error comes.
		if (offset < limit) {
			write_some(h, offset, (const uint8_t *)data, (size_t)(limit - offset), nullptr);
		}
		if (why != nullptr) {
			*why = "the disk is full";
		}
		return false;
	}
	return write_some(h, offset, (const uint8_t *)data, size, why);
}

bool
rec_read_all(const std::string &path, std::string *out)
{
	FILE *f = open_stdio(path, "rb");
	if (f == nullptr) {
		return false;
	}
	out->clear();
	char buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
		out->append(buf, n);
	}
	const bool ok = ferror(f) == 0;
	fclose(f);
	return ok;
}

bool
rec_write_all(const std::string &path, const std::string &data)
{
	FILE *f = open_stdio(path, "wb");
	if (f == nullptr) {
		return false;
	}
	const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
	return (fclose(f) == 0) && ok;
}

} // namespace desktop
} // namespace dxrcam
