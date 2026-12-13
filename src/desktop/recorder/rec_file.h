// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The little the recorder needs of the file system, the same on every
 *         platform. Paths are UTF-8.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dxrcam {
namespace desktop {

/*!
 * An open recording, held exclusively: while one process has it open, open()
 * fails everywhere else. That is how an interrupted recording is told from a
 * running one (the system lets go when a process dies).
 */
class RecFile
{
public:
	RecFile() = default;
	~RecFile();
	RecFile(const RecFile &) = delete;
	RecFile &
	operator=(const RecFile &) = delete;

	//! A new file; fails when the name is taken.
	bool
	create(const std::string &path, std::string *why);
	//! An existing one, to read and write.
	bool
	open(const std::string &path, std::string *why);
	void
	close();
	bool
	is_open() const;
	bool
	read_at(uint64_t offset, void *data, size_t size) const;
	//! On failure @p why says it in words ("the disk is full").
	bool
	write_at(uint64_t offset, const void *data, size_t size, std::string *why);
	//! What was written is on the disk, not only in memory, when this returns.
	bool
	sync();
	uint64_t
	size() const;

private:
#ifdef _WIN32
	void *h_ = nullptr;
#else
	int fd_ = -1;
#endif
};

bool
rec_exists(const std::string &path);
bool
rec_remove(const std::string &path);
//! Never replaces an existing file.
bool
rec_rename(const std::string &from, const std::string &to);
bool
rec_read_all(const std::string &path, std::string *out);
bool
rec_write_all(const std::string &path, const std::string &data);
//! File names (not paths) in a folder.
std::vector<std::string>
rec_list(const std::string &folder);
//! Free space where @p path lies; UINT64_MAX when the system does not say.
uint64_t
rec_free_space(const std::string &path);

} // namespace desktop
} // namespace dxrcam
