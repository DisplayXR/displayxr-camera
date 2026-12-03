// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The Review screen's logic: state machine, intents, slider mapping,
// convergence sign, clip timeline and clock, formatting.
#include "check.h"

#include "review_model.h"
#include "view_math.h"

#include <cmath>

using namespace dxrcam;
using camui::Intent;
using camui::IntentKind;
using camui::Phase;

static Intent
in(IntentKind k, float v = 0, Phase ph = Phase::None)
{
	Intent i{};
	i.kind = k;
	i.value = v;
	i.phase = ph;
	return i;
}

static ReviewMedia
still_media(float conv = 0.05f)
{
	ReviewMedia m;
	m.eye_w = 4096;
	m.eye_h = 3072;
	m.has_convergence = true;
	m.as_shot = conv;
	m.has_scale = true;
	m.focal_frac = 0.8f;
	m.baseline_mm = 50.0f;
	m.camera_label = "Rear camera";
	return m;
}

// Three captures: c (newest, a published still), b (a clip being published), a (oldest, queued).
static void
three(CaptureList &l, uint64_t *a, uint64_t *b, uint64_t *c)
{
	*a = l.add("/p/a.jpg", "a.jpg", false, 1000);
	*b = l.add("/p/b_sbs.mp4", "b_sbs.mp4", true, 2000);
	*c = l.add("/p/c.jpg", "c.jpg", false, 3000);
	l.publish_started("/p/c.jpg");
	l.published("/p/c.jpg", "c.jpg", "content://media/c", true);
	l.publish_started("/p/b_sbs.mp4");
}

static void
test_open_and_step()
{
	uint64_t a, b, c;
	CaptureList l;
	three(l, &a, &b, &c);
	ReviewModel m;
	auto list = l.newest_first();
	ReviewCommands k = m.open(list, 10.0);
	CHECK(m.is_open() && k.load == c && m.current() == c && m.load_state() == ReviewLoad::Loading);
	auto ui = m.ui_state(list, 0, 0);
	CHECK(ui.loading && !ui.has_prev && ui.has_next);
	m.loaded(c, true, still_media(), "");
	CHECK(m.load_state() == ReviewLoad::Ready);
	// Older (swipe left / right arrow), then past the end: nothing.
	k = m.on_intents({in(IntentKind::ReviewNext, 1)}, list, 11);
	CHECK(k.load == b && k.unload && m.current() == b);
	ui = m.ui_state(list, 0, 0);
	CHECK(ui.has_prev && ui.has_next && ui.is_video);
	k = m.step(1, list);
	CHECK(k.load == a);
	k = m.step(1, list);
	CHECK(k.load == 0 && m.current() == a);
	ui = m.ui_state(list, 0, 0);
	CHECK(ui.has_prev && !ui.has_next);
	k = m.on_intents({in(IntentKind::ReviewPrev)}, list, 12);
	CHECK(k.load == b);
	// A late loader answer for a capture already left is ignored.
	m.loaded(a, true, still_media(0.2f), "");
	CHECK(m.load_state() == ReviewLoad::Loading && m.current() == b);
	// Back: close, the loaded capture unloaded.
	k = m.on_intents({in(IntentKind::Back)}, list, 13);
	CHECK(k.close && k.unload && !m.is_open());
}

static void
test_waiting_for_the_capture()
{
	CaptureList l;
	ReviewModel m;
	ReviewCommands k = m.open(l.newest_first(), 1.0);
	CHECK(m.is_open() && k.load == 0 && m.load_state() == ReviewLoad::Waiting);
	CHECK(m.ui_state(l.newest_first(), 0, 0).loading);
	k = m.tick(l.newest_first(), 2.0);
	CHECK(k.load == 0 && !k.close);
	const uint64_t id = l.add("/p/x.jpg", "x.jpg", false, 5);
	k = m.tick(l.newest_first(), 3.0);
	CHECK(k.load == id && m.current() == id);
	// Nothing arrives in time: back to the viewfinder.
	ReviewModel m2;
	CaptureList empty;
	m2.open(empty.newest_first(), 0.0);
	k = m2.tick(empty.newest_first(), ReviewModel::kWaitSeconds + 0.5);
	CHECK(k.close && !m2.is_open());
}

static void
test_delete_flow()
{
	uint64_t a, b, c;
	CaptureList l;
	three(l, &a, &b, &c);
	ReviewModel m;
	auto list = l.newest_first();
	m.open(list, 0);
	m.loaded(c, true, still_media(), "");
	// Delete asks first; the card is modal.
	ReviewCommands k = m.on_intents({in(IntentKind::Delete)}, list, 1);
	CHECK(k.delete_id == 0 && m.ui_state(list, 0, 0).confirm_delete);
	k = m.on_intents({in(IntentKind::ReviewNext), in(IntentKind::Toggle2D, 1)}, list, 1);
	CHECK(k.load == 0 && !m.show_2d()); // ignored under the card
	k = m.on_intents({in(IntentKind::CancelDelete)}, list, 1);
	CHECK(k.delete_id == 0 && !m.ui_state(list, 0, 0).confirm_delete);
	// Back under the card cancels it (does not leave the screen).
	m.on_intents({in(IntentKind::Delete)}, list, 1);
	k = m.on_intents({in(IntentKind::Back)}, list, 1);
	CHECK(!k.close && m.is_open() && !m.ui_state(list, 0, 0).confirm_delete);
	// Confirm: delete c (the newest), show the next older, the rail thumbnail follows.
	m.on_intents({in(IntentKind::Delete)}, list, 2);
	k = m.on_intents({in(IntentKind::ConfirmDelete)}, list, 2);
	CHECK(k.delete_id == c && k.load == b && k.unload && k.thumbnail_from == b);
	l.remove(c);
	list = l.newest_first();
	CHECK(m.current() == b);
	// Delete an older one: no thumbnail change.
	m.step(1, list); // a
	m.loaded(a, true, still_media(), "");
	m.on_intents({in(IntentKind::Delete)}, list, 3);
	k = m.on_intents({in(IntentKind::ConfirmDelete)}, list, 3);
	CHECK(k.delete_id == a && k.load == b && k.thumbnail_from == 0);
	l.remove(a);
	list = l.newest_first();
	// The last one: close, and the thumbnail is cleared.
	m.on_intents({in(IntentKind::Delete)}, list, 4);
	k = m.on_intents({in(IntentKind::ConfirmDelete)}, list, 4);
	CHECK(k.delete_id == b && k.close && k.thumbnail_from == UINT64_MAX && !m.is_open());
}

static void
test_player_and_gallery()
{
	uint64_t a, b, c;
	CaptureList l;
	three(l, &a, &b, &c);
	auto list = l.newest_first();
	ReviewModel m;
	m.open(list, 0);
	m.loaded(c, true, still_media(), "");
	// No player installed: the button is hidden; a tap (debug) explains.
	auto ui = m.ui_state(list, 0, 0);
	CHECK(!ui.can_open_in_player);
	ReviewCommands k = m.on_intents({in(IntentKind::OpenInPlayer)}, list, 1);
	CHECK(!k.open_player && m.ui_state(list, 0, 0).notice == ReviewModel::kNoPlayer);
	m.set_player_available(true, true);
	CHECK(m.ui_state(list, 0, 0).can_open_in_player);
	k = m.on_intents({in(IntentKind::OpenInPlayer)}, list, 5);
	CHECK(k.open_player && k.player_uri == "content://media/c" && k.player_mime == "image/jpeg");
	// The clip is still being published: no URI yet.
	m.step(1, list);
	k = m.on_intents({in(IntentKind::OpenInPlayer)}, list, 6);
	CHECK(!k.open_player && m.ui_state(list, 0, 0).notice == ReviewModel::kNotPublished);
	// Post to Gallery on a clip: v1 posts stills only (dimmed; a tap says so), never an upload.
	ui = m.ui_state(list, 0, 0);
	CHECK(!ui.post_available && !ui.post_busy);
	k = m.on_intents({in(IntentKind::PostToGallery)}, list, 7);
	CHECK(!k.post && !k.cancel_post && !m.posting());
	CHECK(m.ui_state(list, 0, 0).notice == ReviewModel::kVideoComing);
	m.tick(list, 7 + ReviewModel::kNoticeSeconds + 0.1);
	CHECK(m.ui_state(list, 0, 0).notice.empty());
	// No blur slider in this stage.
	CHECK(!m.ui_state(list, 0, 0).has_depth_map);
}

static void
test_post_to_gallery()
{
	uint64_t a, b, c;
	CaptureList l;
	three(l, &a, &b, &c);
	auto list = l.newest_first();
	ReviewModel m;
	m.open(list, 0);
	m.loaded(c, true, still_media(), "");
	// A published still: the command carries its URI; the button shows progress.
	auto ui = m.ui_state(list, 0, 0);
	CHECK(ui.post_available && !ui.post_busy && ui.post_label.empty());
	ReviewCommands k = m.on_intents({in(IntentKind::PostToGallery)}, list, 1);
	CHECK(k.post && k.post_uri == "content://media/c" && k.post_mime == "image/jpeg" && k.post_name == "c.jpg");
	CHECK(m.posting());
	ui = m.ui_state(list, 0, 0);
	CHECK(ui.post_busy && ui.post_label == ReviewModel::kPostStarting);
	m.post_progress("Uploading\xE2\x80\xA6 42 %");
	CHECK(m.ui_state(list, 0, 0).post_label == "Uploading\xE2\x80\xA6 42 %");
	// Another capture while it runs: its own button is idle, a tap says one at a time.
	m.step(1, list); // b (clip)
	m.step(1, list); // a (still, not published)
	ui = m.ui_state(list, 0, 0);
	CHECK(!ui.post_busy && ui.post_label.empty());
	k = m.on_intents({in(IntentKind::PostToGallery)}, list, 2);
	CHECK(!k.post && m.ui_state(list, 0, 0).notice == ReviewModel::kPostBusy);
	// Back on the posted one: a tap cancels.
	m.step(-1, list);
	m.step(-1, list);
	k = m.on_intents({in(IntentKind::PostToGallery)}, list, 3);
	CHECK(k.cancel_post && !k.post);
	m.post_finished("Post cancelled.", 3.5);
	ui = m.ui_state(list, 0, 0);
	CHECK(!m.posting() && !ui.post_busy && ui.notice == "Post cancelled.");
	// The outcome stays a little longer than an ordinary notice.
	m.tick(list, 3.5 + ReviewModel::kNoticeSeconds + 0.1);
	CHECK(!m.ui_state(list, 0, 0).notice.empty());
	m.tick(list, 3.5 + ReviewModel::kPostNoticeSeconds + 0.1);
	CHECK(m.ui_state(list, 0, 0).notice.empty());
	// A post ending while the screen is closed: its notice shows at the next open.
	k = m.on_intents({in(IntentKind::PostToGallery)}, list, 10);
	CHECK(k.post);
	m.close();
	m.post_finished("No network. Connect and try again.", 11);
	CHECK(!m.posting());
	m.open(list, 20);
	CHECK(m.ui_state(list, 0, 0).notice == "No network. Connect and try again.");
	// An unpublished still: not yet.
	m.step(1, list);
	m.step(1, list);
	k = m.on_intents({in(IntentKind::PostToGallery)}, list, 21);
	CHECK(!k.post && m.ui_state(list, 0, 0).notice == ReviewModel::kNotPublished);
}

static void
test_depth_plane()
{
	// Mapping: round trip, the as-shot mark, a range that always contains it.
	for (float as : {-0.04f, 0.0f, 0.05f, 0.29f, 0.4f}) {
		for (float t = 0; t <= 1.0001f; t += 0.125f) {
			CHECK_NEAR(plane_to_slider(slider_to_plane(t, as), as), t, 1e-5);
		}
		const float ta = plane_to_slider(as, as);
		CHECK(ta > 0.0f && ta < 1.0f);
		CHECK_NEAR(slider_to_plane(ta, as), as, 1e-6);
	}
	// Distance: Z = f B / d (eye widths cancel); 0.8 x 50 mm / 0.02 = 2 m.
	CHECK_NEAR(plane_distance_m(0.02f, 0.8f, 50.0f), 2.0, 1e-5);
	CHECK(std::isinf(plane_distance_m(0.0f, 0.8f, 50.0f)));
	CHECK(std::isinf(plane_distance_m(-0.01f, 0.8f, 50.0f)));
	CHECK(plane_distance_m(0.02f, 0.0f, 50.0f) == 0.0f);

	CaptureList l;
	const uint64_t s = l.add("/p/s.jpg", "s.jpg", false, 1);
	const uint64_t t2 = l.add("/p/t.jpg", "t.jpg", false, 2);
	auto list = l.newest_first();
	ReviewModel m;
	m.open(list, 0);
	m.loaded(t2, true, still_media(0.05f), "");
	CHECK_NEAR(m.display_convergence(0, false), 0.05, 1e-6); // as shot
	auto ui = m.ui_state(list, 0, 0);
	CHECK_NEAR(ui.depth_plane, ui.depth_plane_as_shot, 1e-6);
	CHECK_NEAR(ui.depth_plane_m, 0.8 * 50.0 / 1000.0 / 0.05, 1e-4);
	CHECK(ui.depth_plane_has_distance);
	// Drag to 0.10: the screen shows 0.10, the file is untouched (view only).
	const float t10 = plane_to_slider(0.10f, 0.05f);
	m.on_intents({in(IntentKind::SetReviewDepthPlane, t10, Phase::Begin)}, list, 1);
	m.on_intents({in(IntentKind::SetReviewDepthPlane, t10, Phase::End)}, list, 1);
	CHECK_NEAR(m.display_convergence(0, false), 0.10, 1e-5);
	CHECK_NEAR(m.plane_offset(), 0.05, 1e-5);
	// Cancel restores the value from before the drag.
	m.on_intents({in(IntentKind::SetReviewDepthPlane, 0.0f, Phase::Begin)}, list, 2);
	CHECK_NEAR(m.display_convergence(0, false), slider_to_plane(0.0f, 0.05f), 1e-5);
	m.on_intents({in(IntentKind::SetReviewDepthPlane, 0.0f, Phase::Cancel)}, list, 2);
	CHECK_NEAR(m.display_convergence(0, false), 0.10, 1e-5);
	// Kept per capture: away and back.
	m.step(1, list);
	m.loaded(s, true, still_media(0.02f), "");
	CHECK_NEAR(m.display_convergence(0, false), 0.02, 1e-6);
	m.step(-1, list);
	m.loaded(t2, true, still_media(0.05f), "");
	CHECK_NEAR(m.display_convergence(0, false), 0.10, 1e-5);
	// 2D shows no shift at all.
	m.on_intents({in(IntentKind::Toggle2D, 1)}, list, 3);
	CHECK(m.show_2d() && m.display_convergence(0, false) == 0.0f);
	// A file without scale: no distance shown.
	ReviewMedia ns = still_media(0.05f);
	ns.has_scale = false;
	m.step(1, list);
	m.loaded(s, true, ns, "");
	ui = m.ui_state(list, 0, 0);
	CHECK(!ui.depth_plane_has_distance && ui.depth_plane_m == 0.0f);
}

// The file's convergence c, shown by view_math, puts a scene point of
// disparity d = c (FORMAT.md sign: x_left - x_right) on the glass: the same
// tile x in both eyes. No sign conversion between the file and the preview.
static void
test_convergence_sign()
{
	for (bool fit : {false, true}) {
		ViewParams p;
		p.eye_w = 1000;
		p.eye_h = 750;
		p.canvas_aspect = 16.0f / 10.0f;
		p.fit = fit;
		p.convergence = 0.04f;
		const ViewMapping vm = compute_view_mapping(p);
		const float uL = 0.6f, uR = uL - 0.04f; // d = uL - uR = c
		// rotation 0: s = a0 x + a2 (both eyes); solve for the tile x of each.
		const float xL = (uL - vm.eye[0].a[2]) / vm.eye[0].a[0];
		const float xR = (uR - vm.eye[1].a[2]) / vm.eye[1].a[0];
		CHECK_NEAR(xL, xR, 1e-5);
		CHECK(vm.eye[0].source_half == 0 && vm.eye[1].source_half == 1);
		// A farther point (smaller d) appears behind: the left eye sees it further left.
		const float uR2 = uL - 0.01f;
		const float xR2 = (uR2 - vm.eye[1].a[2]) / vm.eye[1].a[0];
		CHECK(xL < xR2);
	}
	// Fit (Review): the whole picture shows, letterboxed: visible fractions >= 1.
	ViewParams p;
	p.eye_w = 4096;
	p.eye_h = 3072;
	p.canvas_aspect = 16.0f / 10.0f;
	p.fit = true;
	const ViewMapping vm = compute_view_mapping(p);
	CHECK(vm.visible_u >= 1.0f - 1e-6f && vm.visible_v >= 1.0f - 1e-6f);
	CHECK_NEAR(vm.visible_u, (16.0 / 10.0) / (4096.0 / 3072.0), 1e-4);
	float s, t;
	CHECK(!sample_source(vm.eye[0], 0.01f, 0.5f, &s, &t)); // the pillarbox is black
	CHECK(sample_source(vm.eye[0], 0.5f, 0.5f, &s, &t));
}

static void
test_clip_timeline()
{
	ClipTimeline tl;
	float c = 0;
	CHECK(!tl.at(0, &c)); // nothing at all
	tl.set_static(0.03f);
	CHECK(tl.at(5, &c) && c == 0.03f); // the static fallback
	auto fm = [](bool valid, float v) {
		dxrmedia::FrameMeta m;
		m.convergenceValid = valid;
		m.convergence = v;
		return m;
	};
	// Out of order on purpose (B-frames), one invalid sample.
	tl.add(66666, fm(true, 0.06f));
	tl.add(0, fm(true, 0.04f));
	tl.add(33333, fm(false, 0.0f));
	tl.add(100000, fm(true, NAN));
	tl.finish();
	CHECK(tl.samples() == 4);
	CHECK(tl.at(0, &c) && c == 0.04f);
	CHECK(tl.at(40000, &c) && c == 0.04f);   // the invalid frame keeps the last valid value
	CHECK(tl.at(70000, &c) && c == 0.06f);
	CHECK(tl.at(5000000, &c) && c == 0.06f); // a non-finite value counts as invalid
	CHECK(tl.at(-10, &c) && c == 0.04f);     // before the first frame: the first valid one
	// The model shows the frame's convergence plus the user's offset.
	ReviewModel m;
	CaptureList l;
	const uint64_t id = l.add("/v_sbs.mp4", "v_sbs.mp4", true, 1);
	auto list = l.newest_first();
	m.open(list, 0);
	ReviewMedia vm = still_media(0.05f);
	vm.video = true;
	vm.duration_s = 12;
	m.loaded(id, true, vm, "");
	CHECK_NEAR(m.display_convergence(0.07f, true), 0.07, 1e-6);
	CHECK_NEAR(m.display_convergence(0, false), 0.05, 1e-6); // no frame value: the static one
	// The common window's crop. A clip: from the largest |convergence| of the
	// whole track (0.06 here), whatever the frame on screen shows, so the
	// picture's size does not follow the per-frame value; the user's offset
	// moves it; no track: from the value shown; limited; 2D: none.
	float lo = 0, hi = 0;
	CHECK(tl.range(&lo, &hi) && lo == 0.04f && hi == 0.06f);
	ClipTimeline none;
	CHECK(!none.range(&lo, &hi));
	none.set_static(0.03f);
	CHECK(none.range(&lo, &hi) && lo == 0.03f && hi == 0.03f);
	CHECK_NEAR(m.display_edge_crop(0.04f, &tl), 0.06, 1e-6);
	CHECK_NEAR(m.display_edge_crop(0.05f, &tl), 0.06, 1e-6);
	CHECK_NEAR(m.display_edge_crop(0.05f, nullptr), 0.05, 1e-6);
	CHECK_NEAR(m.display_edge_crop(-0.02f, nullptr), 0.02, 1e-6);
	CHECK_NEAR(m.display_edge_crop(0.28f, nullptr), kEdgeCropMax, 1e-6);
	ClipTimeline empty;
	CHECK_NEAR(m.display_edge_crop(0.05f, &empty), 0.05, 1e-6);
	{
		const float t = plane_to_slider(0.05f + 0.03f, 0.05f);
		m.on_intents({in(IntentKind::SetReviewDepthPlane, t, Phase::Begin)}, list, 1);
		CHECK_NEAR(m.display_edge_crop(0.07f, &tl), 0.09, 1e-5); // follows the slider while it moves
		const float t2 = plane_to_slider(0.05f - 0.07f, 0.05f);
		m.on_intents({in(IntentKind::SetReviewDepthPlane, t2, Phase::Change)}, list, 1);
		CHECK_NEAR(m.display_edge_crop(-0.01f, &tl), 0.03, 1e-5); // |0.04 - 0.07| vs |0.06 - 0.07|: the larger
		m.on_intents({in(IntentKind::SetReviewDepthPlane, t2, Phase::Cancel)}, list, 1);
		CHECK_NEAR(m.display_edge_crop(0.04f, &tl), 0.06, 1e-6);
		m.on_intents({in(IntentKind::Toggle2D, 1)}, list, 1);
		CHECK(m.display_edge_crop(0.0f, &tl) == 0.0f);
		m.on_intents({in(IntentKind::Toggle2D, 0)}, list, 1);
	}
	// Play / pause (button and picture tap), scrub (pauses; exact on release).
	ReviewCommands k = m.on_intents({in(IntentKind::PlayPause)}, list, 1);
	CHECK(k.play == 1);
	m.set_playback(true, 3.0);
	k = m.on_intents({in(IntentKind::Scrub, 0.5f, Phase::Begin)}, list, 2);
	CHECK(k.seek && !k.seek_exact && k.play == 0 && std::fabs(k.seek_s - 6.0) < 1e-6);
	k = m.on_intents({in(IntentKind::Scrub, 0.25f, Phase::End)}, list, 2);
	CHECK(k.seek && k.seek_exact && std::fabs(k.seek_s - 3.0) < 1e-6);
	m.set_playback(false, 3.0);
	k = m.on_intents({in(IntentKind::TapPicture)}, list, 3);
	CHECK(k.play == 1);
	auto ui = m.ui_state(list, 0, 0);
	CHECK(ui.is_video && std::fabs(ui.position - 0.25f) < 1e-5 && ui.duration_s == 12);
}

static void
test_clock()
{
	PlaybackClock c;
	c.set_duration(10);
	CHECK(c.position(0) == 0 && !c.playing());
	c.play(100);
	CHECK_NEAR(c.position(102.5), 2.5, 1e-9);
	c.pause(103);
	CHECK_NEAR(c.position(200), 3.0, 1e-9);
	c.seek(8, 200);
	c.play(200);
	CHECK(!c.tick(201));
	CHECK(c.tick(203) && !c.playing() && c.position(300) == 10.0); // stops at the end
	c.play(300); // at the end: from the start
	CHECK_NEAR(c.position(301), 1.0, 1e-9);
	c.seek(-5, 302);
	CHECK(c.position(302) == 0.0);
}

static void
test_formatting()
{
	// 2026-11-24 10:42 UTC = 1795516920 s.
	const int64_t t = 1795516920LL * 1000;
	CHECK(format_review_when(t, t + 3600 * 1000, 0) == "Today, 10:42");
	CHECK(format_review_when(t, t + 20 * 3600 * 1000LL, 0) == "Yesterday, 10:42");
	CHECK(format_review_when(t, t + 5 * 86400 * 1000LL, 0) == "24 Nov, 10:42");
	CHECK(format_review_when(t, t + 400 * 86400 * 1000LL, 0) == "24 Nov 2026, 10:42");
	CHECK(format_review_when(t, t + 3600 * 1000, -8 * 60) == "Today, 2:42");    // local time
	CHECK(format_review_when(t, t + 15 * 3600 * 1000LL, 60) == "Yesterday, 11:42"); // the local day turned
	CHECK(format_review_info("Rear camera", 4096, 3072) == "Rear camera \xC2\xB7 4096 \xC3\x97 3072 per eye");
	CHECK(format_review_info("", 1920, 1080) == "1920 \xC3\x97 1080 per eye");
}

static void
test_failure_shown()
{
	CaptureList l;
	const uint64_t id = l.add("/p/x.jpg", "x.jpg", false, 1);
	auto list = l.newest_first();
	ReviewModel m;
	m.open(list, 0);
	m.loaded(id, false, ReviewMedia(), "");
	auto ui = m.ui_state(list, 0, 0);
	CHECK(!ui.loading && ui.error == ReviewModel::kCannotOpen);
	// The slider and the player do nothing on a capture that did not load.
	ReviewCommands k = m.on_intents({in(IntentKind::SetReviewDepthPlane, 0.9f, Phase::End),
	                                 in(IntentKind::PlayPause)}, list, 1);
	CHECK(k.play == -1 && m.plane_offset() == 0.0f);
}

// PR #12 review #2 / #8 / #1: a clip whose decoder fails shows an error with a
// retry (not a black picture); a reload is Loading and not playing; handing a
// playing clip to the player pauses it here.
static void
test_playback_failure_retry_and_handoff()
{
	CaptureList l;
	const uint64_t id = l.add("/p/v_sbs.mp4", "v_sbs.mp4", true, 1);
	l.publish_started("/p/v_sbs.mp4");
	l.published("/p/v_sbs.mp4", "v_sbs.mp4", "content://media/v", true);
	auto list = l.newest_first();
	ReviewModel m;
	m.open(list, 0);
	ReviewMedia vm = still_media();
	vm.video = true;
	vm.duration_s = 10;
	m.loaded(id, true, vm, "");
	ReviewCommands k = m.on_intents({in(IntentKind::PlayPause)}, list, 1);
	CHECK(k.play == 1 && m.ui_state(list, 0, 0).playing);
	// The decoder dies: an error, not playing, not loading.
	m.playback_failed(id, "");
	auto ui = m.ui_state(list, 0, 0);
	CHECK(ui.error == ReviewModel::kCannotPlay && !ui.playing && !ui.loading);
	m.playback_failed(id + 99, "x"); // another capture's report: ignored
	CHECK(m.ui_state(list, 0, 0).error == ReviewModel::kCannotPlay);
	// A tap retries: the same capture loads again.
	k = m.on_intents({in(IntentKind::TapPicture)}, list, 2);
	CHECK(k.load == id && k.play == -1);
	ui = m.ui_state(list, 0, 0);
	CHECK(ui.loading && ui.error.empty() && !ui.playing);
	// A reload (the CPU path after a hardware failure) while playing: not playing.
	m.loaded(id, true, vm, "");
	m.on_intents({in(IntentKind::PlayPause)}, list, 3);
	CHECK(m.ui_state(list, 0, 0).playing);
	k = m.reload("cpu");
	CHECK(k.load == id && !m.ui_state(list, 0, 0).playing && m.ui_state(list, 0, 0).loading);
	// Open in Player while the clip plays: it is paused here.
	m.loaded(id, true, vm, "");
	m.set_player_available(true, true);
	m.on_intents({in(IntentKind::PlayPause)}, list, 4);
	k = m.on_intents({in(IntentKind::OpenInPlayer)}, list, 5);
	CHECK(k.open_player && k.play == 0 && !m.ui_state(list, 0, 0).playing);
	// ... and a paused clip stays as it is (no needless pause command).
	k = m.on_intents({in(IntentKind::OpenInPlayer)}, list, 6);
	CHECK(k.open_player && k.play == -1);
}

// PR #12 review #6 / #5: the end-of-clip seek and the picture's clock.
static void
test_clip_playback_rules()
{
	// A 30 fps clip: last frame at 5.8 s, container duration 5.8333 s.
	const int64_t last = 5800000;
	CHECK(clip_seek_keep_from_us(5.8333, last) == last - 1000); // the end: the last frame is kept
	CHECK(clip_seek_keep_from_us(99.0, last) == last - 1000);
	CHECK(clip_seek_keep_from_us(2.0, last) == 2000000 - 1000);   // inside: unchanged
	CHECK(clip_seek_keep_from_us(2.0, -1) == 2000000 - 1000);     // last frame unknown
	CHECK(clip_seek_keep_from_us(-1.0, last) == -1000);
	// The picture follows the sound only while sound is presented.
	CHECK(clip_picture_time_us(2.0, true, true, -150000) == 1850000);
	CHECK(clip_picture_time_us(2.0, true, false, -150000) == 2000000); // no sound: wall clock
	CHECK(clip_picture_time_us(2.0, false, true, -150000) == 2000000); // paused: where the clock is
	// The offset: first measurement taken, then smoothed; nonsense ignored.
	int64_t f = clip_follow_update(0, -0.150);
	CHECK(f == -150000);
	f = clip_follow_update(f, -0.140);
	CHECK(f == -147000);
	CHECK(clip_follow_update(f, 0.020) == f);  // sound ahead of the clock: not latency
	CHECK(clip_follow_update(f, -0.700) == f); // half a second late: a glitch
	// The sound offset is measured from the media time just written and when it
	// will be heard, never from counters anchored at the start (a flush moves
	// them): 48 kHz, 7200 frames (150 ms) queued after the presented one.
	const double heard = clip_present_time_s(100000, 92800, 5000000000LL, 48000);
	CHECK_NEAR(heard, 5.150, 1e-9);
	PlaybackClock clk;
	clk.set_duration(10);
	clk.play(4.0); // started at t = 4 s from position 0
	const double written_end = 1.0; // sound up to 1.0 s of media written
	// ... heard at 5.150 s, when the clock is at 1.150 s: 150 ms late.
	CHECK_NEAR(written_end - clk.position(heard), -0.150, 1e-9);
	// A flush that discarded frames changes nothing in this measure (no counter
	// anchored at the start): after a seek to 3 s at t = 6 s, 50 ms queued.
	clk.seek(3.0, 6.0);
	CHECK_NEAR(3.2 - clk.position(clip_present_time_s(10000, 7600, 6150000000LL, 48000)), 0.0, 1e-9);
}

int
main()
{
	test_clip_playback_rules();
	test_playback_failure_retry_and_handoff();
	test_open_and_step();
	test_waiting_for_the_capture();
	test_delete_flow();
	test_player_and_gallery();
	test_post_to_gallery();
	test_depth_plane();
	test_convergence_sign();
	test_clip_timeline();
	test_clock();
	test_formatting();
	test_failure_shown();
	return CHECK_DONE();
}
