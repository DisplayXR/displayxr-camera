// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
#include "capture_list.h"

#include <algorithm>

namespace dxrcam {

void
CaptureList::set_pending_thumbnail(const std::string &path, std::vector<uint8_t> rgba, uint32_t w, uint32_t h)
{
	std::lock_guard<std::mutex> lk(mutex_);
	auto px = std::make_shared<const std::vector<uint8_t>>(std::move(rgba));
	for (CaptureEntry &e : entries_) {
		if (!path.empty() && e.path == path) {
			e.thumb = px; // already in the list
			e.thumb_w = w;
			e.thumb_h = h;
			return;
		}
	}
	pending_thumbs_.push_back({path, px, w, h});
	while (pending_thumbs_.size() > 4) {
		pending_thumbs_.pop_front(); // a capture that never came (a failed finalisation)
	}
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
	for (auto it = pending_thumbs_.begin(); it != pending_thumbs_.end(); ++it) {
		if (it->path == path) {
			e.thumb = it->px;
			e.thumb_w = it->w;
			e.thumb_h = it->h;
			pending_thumbs_.erase(it);
			break;
		}
	}
	entries_.push_back(std::move(e));
	return entries_.back().id;
}

uint64_t
CaptureList::add_gallery(const std::string &uri, const std::string &name, bool video, int64_t taken_ms)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (uri.empty()) {
		return 0;
	}
	for (const CaptureEntry &e : entries_) {
		if (e.uri == uri) {
			return 0;
		}
	}
	CaptureEntry e;
	e.id = next_id_++;
	e.name = name;
	e.uri = uri;
	e.video = video;
	e.taken_ms = taken_ms;
	e.where = CaptureWhere::Published;
	e.from_gallery = true;
	entries_.push_back(std::move(e));
	return entries_.back().id;
}

void
CaptureList::set_thumbnail(uint64_t id, std::vector<uint8_t> rgba, uint32_t w, uint32_t h)
{
	std::lock_guard<std::mutex> lk(mutex_);
	for (CaptureEntry &e : entries_) {
		if (e.id == id) {
			e.thumb = std::make_shared<const std::vector<uint8_t>>(std::move(rgba));
			e.thumb_w = w;
			e.thumb_h = h;
			return;
		}
	}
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

PublishOutcome
CaptureList::published(const std::string &path, const std::string &name, const std::string &uri, bool ok)
{
	std::lock_guard<std::mutex> lk(mutex_);
	PublishOutcome out;
	auto pending = std::find(delete_after_publish_.begin(), delete_after_publish_.end(), path);
	if (pending != delete_after_publish_.end()) {
		delete_after_publish_.erase(pending);
		// Deleted while it was being copied: the row goes now; a failed copy
		// left the private file, which goes too (else the sweep republishes it).
		if (ok) {
			out.delete_uri = uri;
		} else {
			out.unlink_path = path;
		}
		out.tombstone = capture_tombstone(path);
		return out;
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
	if (ok && !uri.empty()) {
		// The start-up scan may have listed the same row already: one entry (the session's).
		const bool session = std::any_of(entries_.begin(), entries_.end(),
		                                 [&](const CaptureEntry &o) { return !o.from_gallery && o.uri == uri; });
		for (auto it = entries_.begin(); session && it != entries_.end();) {
			it = (it->from_gallery && it->uri == uri) ? entries_.erase(it) : it + 1;
		}
	}
	return out;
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
		a.tombstone = capture_tombstone(it->path);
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
