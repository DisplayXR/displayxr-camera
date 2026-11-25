// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The session's capture list: ordering, publish reports, delete bookkeeping.
#include "check.h"

#include "capture_list.h"

#include <thread>

using namespace dxrcam;

static void
test_ordering()
{
	CaptureList l;
	const uint64_t a = l.add("/p/a.jpg", "DXR_1.jpg", false, 1000);
	const uint64_t b = l.add("/p/b_sbs.mp4", "DXR_2_sbs.mp4", true, 3000);
	const uint64_t c = l.add("/p/c.jpg", "DXR_3.jpg", false, 2000);
	// Same second: the later finished one first.
	const uint64_t d = l.add("/p/d.jpg", "DXR_4.jpg", false, 3000);
	const auto v = l.newest_first();
	CHECK(v.size() == 4);
	CHECK(v[0].id == d); // 3000, finished after b
	CHECK(v[1].id == b);
	CHECK(v[2].id == c);
	CHECK(v[3].id == a);
	CHECK(v[1].video && v[1].mime() == "video/mp4");
	CHECK(v[0].mime() == "image/jpeg");
	CHECK(a < b && b < c && c < d); // ids increase in finishing order
}

static void
test_publish_reports()
{
	CaptureList l;
	const uint64_t a = l.add("/p/a.jpg", "DXR_1.jpg", false, 1000);
	CaptureEntry e;
	CHECK(l.get(a, &e) && e.where == CaptureWhere::Queued && e.readable());
	l.publish_started("/p/a.jpg");
	CHECK(l.get(a, &e) && e.where == CaptureWhere::Publishing && e.readable());
	// Published under a variant name: the entry follows it.
	CHECK(l.published("/p/a.jpg", "DXR_1_1.jpg", "content://media/1", true).delete_uri.empty());
	CHECK(l.get(a, &e) && e.where == CaptureWhere::Published && e.uri == "content://media/1");
	CHECK(e.name == "DXR_1_1.jpg" && e.readable());
	// A failed publish keeps the private file.
	const uint64_t b = l.add("/p/b.jpg", "DXR_2.jpg", false, 2000);
	l.publish_started("/p/b.jpg");
	CHECK(l.published("/p/b.jpg", "DXR_2.jpg", "", false).delete_uri.empty());
	CHECK(l.get(b, &e) && e.where == CaptureWhere::PrivateOnly && e.readable() && e.uri.empty());
	// A report for a path the list does not know (the start-up sweep's): ignored.
	CHECK(l.published("/p/old.jpg", "DXR_0.jpg", "content://media/9", true).delete_uri.empty());
	CHECK(l.size() == 2);
}

static void
test_delete_bookkeeping()
{
	CaptureList l;
	// Queued: dequeue + unlink.
	const uint64_t q = l.add("/p/q.jpg", "q.jpg", false, 1);
	DeleteAction a = l.remove(q);
	CHECK(a.found && a.dequeue && a.unlink_path == "/p/q.jpg" && a.delete_uri.empty() && !a.after_publish);
	CHECK(l.size() == 0);
	// Published: delete the gallery row only.
	const uint64_t p = l.add("/p/p.jpg", "p.jpg", false, 2);
	l.publish_started("/p/p.jpg");
	l.published("/p/p.jpg", "p.jpg", "content://media/5", true);
	a = l.remove(p);
	CHECK(a.found && !a.dequeue && a.unlink_path.empty() && a.delete_uri == "content://media/5");
	// Publish failed: unlink only.
	const uint64_t f = l.add("/p/f.jpg", "f.jpg", false, 3);
	l.publish_started("/p/f.jpg");
	l.published("/p/f.jpg", "f.jpg", "", false);
	a = l.remove(f);
	CHECK(a.found && a.unlink_path == "/p/f.jpg" && a.delete_uri.empty());
	// Being published: nothing now; the row goes when the publisher reports it.
	const uint64_t g = l.add("/p/g_sbs.mp4", "g_sbs.mp4", true, 4);
	l.publish_started("/p/g_sbs.mp4");
	a = l.remove(g);
	CHECK(a.found && a.after_publish && a.unlink_path.empty() && a.delete_uri.empty() && !a.dequeue);
	CHECK(a.tombstone == "/p/g_sbs.mp4.deleted"); // the sweep's guard should the process die now
	CHECK(l.size() == 0);
	PublishOutcome o = l.published("/p/g_sbs.mp4", "g_sbs.mp4", "content://media/7", true);
	CHECK(o.delete_uri == "content://media/7" && o.unlink_path.empty() && o.tombstone == "/p/g_sbs.mp4.deleted");
	CHECK(l.size() == 0); // it never comes back
	// ... and a failed publish of a deleted entry: no row, but the private file
	// the publisher kept must go (else the start-up sweep publishes it again).
	const uint64_t h = l.add("/p/h.jpg", "h.jpg", false, 5);
	l.publish_started("/p/h.jpg");
	a = l.remove(h);
	CHECK(a.tombstone == "/p/h.jpg.deleted");
	o = l.published("/p/h.jpg", "h.jpg", "", false);
	CHECK(o.delete_uri.empty() && o.unlink_path == "/p/h.jpg" && o.tombstone == "/p/h.jpg.deleted");
	// A failed publish of a capture nobody deleted keeps its file (the sweep retries).
	l.add("/p/k.jpg", "k.jpg", false, 5);
	l.publish_started("/p/k.jpg");
	o = l.published("/p/k.jpg", "k.jpg", "", false);
	CHECK(o.unlink_path.empty() && o.delete_uri.empty() && o.tombstone.empty());
	// Unknown id.
	CHECK(!l.remove(999).found);
	// The race: deleted while queued, but the publisher takes it before the dequeue.
	const uint64_t r = l.add("/p/r.jpg", "r.jpg", false, 6);
	a = l.remove(r);
	CHECK(a.dequeue && a.unlink_path == "/p/r.jpg");
	CHECK(!l.publish_started("/p/r.jpg")); // the publisher is told to skip it
	// ... and if its copy had already gone through, the row is deleted.
	CHECK(l.published("/p/r.jpg", "r.jpg", "content://media/8", true).delete_uri == "content://media/8");
	// The start-up sweep's files (not in the list) publish normally.
	CHECK(l.publish_started("/p/sweep.jpg"));
}

static void
test_id_after_delete()
{
	CaptureList l;
	const uint64_t a = l.add("/a", "a", false, 1), b = l.add("/b", "b", false, 2), c = l.add("/c", "c", false, 3);
	const auto v = l.newest_first(); // c, b, a
	CHECK(id_after_delete(v, c) == b); // the next older
	CHECK(id_after_delete(v, b) == a);
	CHECK(id_after_delete(v, a) == b); // the oldest: the next newer
	std::vector<CaptureEntry> one(v.begin(), v.begin() + 1);
	CHECK(id_after_delete(one, c) == 0); // the last one: close
}

static void
test_thumbnails_follow_captures()
{
	CaptureList l;
	l.set_pending_thumbnail("/a", std::vector<uint8_t>(4 * 8 * 6, 7), 8, 6);
	const uint64_t a = l.add("/a", "a", false, 1);
	const uint64_t b = l.add("/b", "b", false, 2); // no thumbnail came for it
	CaptureEntry e;
	CHECK(l.get(a, &e) && e.thumb_w == 8 && e.thumb_h == 6 && e.thumb && e.thumb->size() == 4 * 8 * 6);
	CHECK(l.get(b, &e) && !e.thumb);
	// PR #12 review #8: a recording that never finalised made a thumbnail but was
	// never added: the NEXT capture must not get it.
	l.set_pending_thumbnail("/failed_sbs.mp4", std::vector<uint8_t>(4 * 4 * 4, 9), 4, 4);
	const uint64_t c = l.add("/c.jpg", "c.jpg", false, 3);
	CHECK(l.get(c, &e) && !e.thumb);
	// A thumbnail that comes after its capture was added still finds it.
	l.set_pending_thumbnail("/c.jpg", std::vector<uint8_t>(4 * 2 * 2, 5), 2, 2);
	CHECK(l.get(c, &e) && e.thumb && e.thumb_w == 2);
}

static void
test_threads()
{
	// The publisher thread reports while the render thread lists and deletes.
	CaptureList l;
	std::thread w([&] {
		for (int i = 0; i < 500; i++) {
			const std::string p = "/p/" + std::to_string(i);
			l.add(p, p, false, i);
			l.publish_started(p);
			l.published(p, p, "content://" + std::to_string(i), true);
		}
	});
	size_t removed = 0;
	for (int i = 0; i < 2000; i++) {
		const auto v = l.newest_first();
		if (!v.empty() && (i % 3) == 0 && l.remove(v.back().id).found) {
			removed++;
		}
	}
	w.join();
	CHECK(l.size() + removed == 500);
}

static void
test_gallery_merge()
{
	CaptureList l;
	// Earlier captures from the gallery (the start-up scan).
	const uint64_t g1 = l.add_gallery("content://media/101", "DXR_20261120_090000.jpg", false, 1000);
	const uint64_t g2 = l.add_gallery("content://media/102", "DXR_20261121_090000_sbs.mp4", true, 2000);
	CHECK(g1 && g2);
	CHECK(l.add_gallery("content://media/101", "DXR_20261120_090000.jpg", false, 1000) == 0); // a second scan
	CHECK(l.add_gallery("", "x.jpg", false, 5) == 0);
	// This session's captures are newer.
	const uint64_t s1 = l.add("/p/s1.jpg", "DXR_20261125_100000.jpg", false, 5000);
	auto v = l.newest_first();
	CHECK(v.size() == 3 && v[0].id == s1 && v[1].id == g2 && v[2].id == g1);
	CHECK(v[1].from_gallery && v[1].where == CaptureWhere::Published && v[1].readable() && v[1].path.empty());
	CHECK(!v[0].from_gallery);
	// The scan ran while s1 was being published and already listed its row: one entry.
	l.add_gallery("content://media/200", "DXR_20261125_100000.jpg", false, 5000);
	CHECK(l.size() == 4);
	l.publish_started("/p/s1.jpg");
	l.published("/p/s1.jpg", "DXR_20261125_100000.jpg", "content://media/200", true);
	v = l.newest_first();
	CHECK(v.size() == 3 && v[0].id == s1 && v[0].uri == "content://media/200");
	// After the session entry has its URI, the scan cannot add it again.
	CHECK(l.add_gallery("content://media/200", "DXR_20261125_100000.jpg", false, 5000) == 0);
	// A gallery item's thumbnail comes later.
	l.set_thumbnail(g2, std::vector<uint8_t>(4 * 4 * 2, 1), 4, 2);
	CaptureEntry e;
	CHECK(l.get(g2, &e) && e.thumb_w == 4 && e.thumb && e.thumb->size() == 32);
	// Delete of a gallery item: its row only.
	DeleteAction a = l.remove(g1);
	CHECK(a.found && a.delete_uri == "content://media/101" && a.unlink_path.empty() && !a.dequeue);
	CHECK(l.size() == 2);
}

int
main()
{
	test_gallery_merge();
	test_ordering();
	test_publish_reports();
	test_delete_bookkeeping();
	test_id_after_delete();
	test_thumbnails_follow_captures();
	test_threads();
	return CHECK_DONE();
}
