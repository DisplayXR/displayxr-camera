// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "capture_list.h"

#include <algorithm>

namespace dxrcam {

void
CaptureList::set_pending_thumbnail(std::vector<uint8_t> rgba, uint32_t w, uint32_t h)
{
	std::lock_guard<std::mutex> lk(mutex_);
	pending_thumb_ = std::move(rgba);
	pending_w_ = w;
	pending_h_ = h;
}

uint64_t
CaptureList::add(const std::string &path, const std::string &name, bool video, int64_t taken_ms)
{
	std::lock_guard<std::mutex> lk(mutex_);
	CaptureEntry e;
	e.id = next_id_++;
	e.name = name;
	e.path = path;
	e.video = video;
	e.taken_ms = taken_ms;
	e.where = CaptureWhere::Queued;
	if (!pending_thumb_.empty()) {
		e.thumb = std::move(pending_thumb_);
		e.thumb_w = pending_w_;
		e.thumb_h = pending_h_;
		pending_thumb_.clear();
	}
	entries_.push_back(std::move(e));
	return entries_.back().id;
}

bool
CaptureList::publish_started(const std::string &path)
{
	std::lock_guard<std::mutex> lk(mutex_);
	for (CaptureEntry &e : entries_) {
		if (e.path == path && e.where == CaptureWhere::Queued) {
			e.where = CaptureWhere::Publishing;
		}
	}
	return std::find(deleted_queued_.begin(), deleted_queued_.end(), path) == deleted_queued_.end();
}

std::string
CaptureList::published(const std::string &path, const std::string &name, const std::string &uri, bool ok)
{
	std::lock_guard<std::mutex> lk(mutex_);
	auto pending = std::find(delete_after_publish_.begin(), delete_after_publish_.end(), path);
	if (pending != delete_after_publish_.end()) {
		delete_after_publish_.erase(pending);
		// Deleted while it was being copied: the row (if one was made) goes now.
		return ok ? uri : std::string();
	}
	for (CaptureEntry &e : entries_) {
		if (e.path != path || e.where == CaptureWhere::Published) {
			continue;
		}
		if (ok) {
			e.where = CaptureWhere::Published;
			e.uri = uri;
			if (!name.empty()) {
				e.name = name;
			}
		} else {
			e.where = CaptureWhere::PrivateOnly;
		}
	}
	return std::string();
}

DeleteAction
CaptureList::remove(uint64_t id)
{
	std::lock_guard<std::mutex> lk(mutex_);
	DeleteAction a;
	auto it = std::find_if(entries_.begin(), entries_.end(), [&](const CaptureEntry &e) { return e.id == id; });
	if (it == entries_.end()) {
		return a;
	}
	a.found = true;
	switch (it->where) {
	case CaptureWhere::Queued:
		a.dequeue = true;
		a.unlink_path = it->path;
		deleted_queued_.push_back(it->path);      // the publisher must not take it now
		delete_after_publish_.push_back(it->path); // ... and if it already did, its row goes
		break;
	case CaptureWhere::Publishing:
		a.after_publish = true;
		delete_after_publish_.push_back(it->path);
		break;
	case CaptureWhere::Published: a.delete_uri = it->uri; break;
	case CaptureWhere::PrivateOnly: a.unlink_path = it->path; break;
	}
	entries_.erase(it);
	return a;
}

std::vector<CaptureEntry>
CaptureList::newest_first() const
{
	std::vector<CaptureEntry> v;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		v = entries_;
	}
	std::stable_sort(v.begin(), v.end(), [](const CaptureEntry &a, const CaptureEntry &b) {
		if (a.taken_ms != b.taken_ms) {
			return a.taken_ms > b.taken_ms;
		}
		return a.id > b.id;
	});
	return v;
}

bool
CaptureList::get(uint64_t id, CaptureEntry *out) const
{
	std::lock_guard<std::mutex> lk(mutex_);
	for (const CaptureEntry &e : entries_) {
		if (e.id == id) {
			*out = e;
			return true;
		}
	}
	return false;
}

size_t
CaptureList::size() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return entries_.size();
}

uint64_t
id_after_delete(const std::vector<CaptureEntry> &before, uint64_t deleted)
{
	for (size_t i = 0; i < before.size(); i++) {
		if (before[i].id != deleted) {
			continue;
		}
		if (i + 1 < before.size()) {
			return before[i + 1].id; // the next older
		}
		if (i > 0) {
			return before[i - 1].id; // the oldest went: the next newer
		}
		return 0;
	}
	return before.empty() ? 0 : before.front().id;
}

} // namespace dxrcam
