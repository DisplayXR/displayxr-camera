// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The session's captures, as the Review screen walks them: every still
 *         and clip this process finished, where each one is now (the private
 *         file waiting for the publisher, being published, or published with
 *         its content:// URI), and the bookkeeping of a delete that may race
 *         the publisher. Pure, thread-safe; host-tested.
 *
 * Life of an entry. The capture stage finishes a file in app-private storage
 * and queues it for the publisher (CaptureHost::publish): add(). The
 * publisher takes it off the queue (publish_started()), copies it into
 * MediaStore (DCIM/DisplayXR), possibly under a variant name, deletes the
 * private file and reports (published()). A publish that fails leaves the
 * private file (the start-up sweep retries in a later process).
 *
 * "The session" is this process: files the start-up sweep publishes (left by an
 * earlier, killed process) are not in the list.
 *
 * Delete (one entry): what the caller must do depends on where the file is.
 *  - queued (the publisher has not taken it): take it off the publish queue,
 *    unlink the private file and its clip sidecar; should the publisher have
 *    taken it in between, publish_started() says no, and a copy that already
 *    started has its gallery row deleted when published() reports it;
 *  - being published: nothing can be undone now; the entry is marked and the
 *    gallery row is deleted the moment published() reports it;
 *  - published: delete the gallery row (the private file is already gone);
 *  - publish failed: unlink the private file.
 * The entry leaves the list at once in every case (the UI never shows a file
 * the user deleted).
 */
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dxrcam {

enum class CaptureWhere : uint32_t
{
	Queued = 0,     //!< private file, waiting for the publisher
	Publishing = 1, //!< the publisher took it (copy in progress)
	Published = 2,  //!< in the gallery (content URI); the private file is gone
	PrivateOnly = 3 //!< the publish failed: only the private file
};

struct CaptureEntry
{
	uint64_t id = 0;          //!< session-unique, increasing in finishing order
	std::string name;         //!< display name (the gallery's, once published)
	std::string path;         //!< the private file (the key the publisher reports with)
	std::string uri;          //!< content:// once published
	bool video = false;
	int64_t taken_ms = 0;     //!< wall clock of the capture (ms since the epoch)
	CaptureWhere where = CaptureWhere::Queued;
	bool from_gallery = false; //!< an earlier capture, found in the gallery (add_gallery)
	//! The rail's thumbnail for this capture (RGBA8, sRGB-encoded), or null.
	//! Shared and immutable: copying the list (every frame) copies no pixels.
	std::shared_ptr<const std::vector<uint8_t>> thumb;
	uint32_t thumb_w = 0, thumb_h = 0;

	//! The file can be read right now: the private path (Queued, Publishing,
	//! PrivateOnly) or the URI (Published).
	bool
	readable() const
	{
		return where == CaptureWhere::Published ? !uri.empty() : !path.empty();
	}
	std::string
	mime() const
	{
		return video ? "video/mp4" : "image/jpeg";
	}
};

//! What a delete asks the caller to do (all of it, in this order).
struct DeleteAction
{
	bool found = false;
	bool dequeue = false;          //!< take `path` off the publish queue first
	std::string unlink_path;       //!< remove this private file (and `<path>.xmp`), if set
	std::string delete_uri;        //!< delete this gallery row, if set
	bool after_publish = false;    //!< the publisher holds it: published() returns the URI to delete
};

class CaptureList
{
public:
	//! The thumbnail of the capture that finishes next (the capture stage makes
	//! it at the shutter, before the file is finished).
	void
	set_pending_thumbnail(std::vector<uint8_t> rgba, uint32_t w, uint32_t h);

	//! A finished file was queued for publishing. Returns its id.
	uint64_t
	add(const std::string &path, const std::string &name, bool video, int64_t taken_ms);

	/*!
	 * An earlier capture this app published (a MediaStore query of its own
	 * items in DCIM/DisplayXR, at start-up). Returns its id, or 0 when the
	 * list already has that URI (a session capture published meanwhile, or a
	 * second scan).
	 */
	uint64_t
	add_gallery(const std::string &uri, const std::string &name, bool video, int64_t taken_ms);

	//! The rail thumbnail of a capture (loaded later for gallery items).
	void
	set_thumbnail(uint64_t id, std::vector<uint8_t> rgba, uint32_t w, uint32_t h);

	/*!
	 * The publisher took @p path off the queue. False: the user deleted it
	 * meanwhile (the delete's dequeue lost the race): do not publish it, unlink
	 * it. Paths the list does not know (the start-up sweep's) are true.
	 */
	bool
	publish_started(const std::string &path);

	/*!
	 * The publisher's report for @p path. Returns a URI the caller must delete
	 * from the gallery now (the user deleted the entry while it was being
	 * published), or "".
	 */
	std::string
	published(const std::string &path, const std::string &name, const std::string &uri, bool ok);

	//! Remove @p id from the list; see the file comment for what to do.
	DeleteAction
	remove(uint64_t id);

	//! Newest first: taken_ms descending, then id descending.
	std::vector<CaptureEntry>
	newest_first() const;

	bool
	get(uint64_t id, CaptureEntry *out) const;

	size_t
	size() const;

private:
	mutable std::mutex mutex_;
	std::vector<CaptureEntry> entries_;
	std::vector<std::string> delete_after_publish_; //!< paths
	std::vector<std::string> deleted_queued_;       //!< paths deleted before the publisher took them
	uint64_t next_id_ = 1;
	std::vector<uint8_t> pending_thumb_;
	uint32_t pending_w_ = 0, pending_h_ = 0;
};

//! Which entry to show after deleting @p deleted from @p before (newest
//! first): the next older one, else the next newer one, else 0 (close).
uint64_t
id_after_delete(const std::vector<CaptureEntry> &before, uint64_t deleted);

} // namespace dxrcam
