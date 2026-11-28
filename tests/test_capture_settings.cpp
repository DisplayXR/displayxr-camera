// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The capture sizes the user chooses, and the next capture's size (src/capture_settings.h).

#include "camui_state.h"
#include "capture_settings.h"
#include "check.h"
#include "host_intents.h"
#include "still_logic.h"

#include <cstdio>
#include <string>
#include <unistd.h>

using namespace dxrcam;

namespace {

ModeDesc
S(uint32_t w, uint32_t h)
{
	ModeDesc m;
	m.w = w;
	m.h = h;
	return m;
}

SizeOffer
tablet_rear()
{
	SizeOffer o;
	o.stream = S(1920, 1440);
	o.full = S(1920, 1440);
	o.smooth = S(1280, 960);
	o.still = S(4096, 3072);
	return o;
}

void
test_defaults_and_format()
{
	CaptureSettings d;
	CHECK(d.photo == PhotoSize::Fast); // David's complaint is speed
	CHECK(d.video == StreamSize::Full);
	CaptureSettings s;
	s.photo = PhotoSize::Full;
	s.video = StreamSize::Smooth;
	CHECK(parse_settings(format_settings(s)) == s);
	CHECK(parse_settings(format_settings(d)) == d);
	// Unknown lines / values keep the defaults; CRLF is fine.
	CHECK(parse_settings("photo=huge\nvideo=4k\nfoo=bar\n") == d);
	CHECK(parse_settings("photo=full\r\n").photo == PhotoSize::Full);
	CHECK(parse_settings("") == d);
}

void
test_load_save()
{
	char dir[] = "/tmp/dxrcam_settings_XXXXXX";
	CHECK(mkdtemp(dir) != nullptr);
	const std::string path = std::string(dir) + "/capture_settings.txt";
	CHECK(load_settings(path) == CaptureSettings()); // missing file: the defaults
	CaptureSettings s;
	s.photo = PhotoSize::Full;
	CHECK(save_settings(path, s));
	CHECK(load_settings(path) == s); // across launches
	s.video = StreamSize::Smooth;
	CHECK(save_settings(path, s));
	CHECK(load_settings(path) == s);
	CHECK(!save_settings(std::string(dir) + "/no/such/dir/x.txt", s));
	CHECK(load_settings("") == CaptureSettings());
	std::remove(path.c_str());
	rmdir(dir);
}

void
test_next_capture_size()
{
	const SizeOffer o = tablet_rear();
	CaptureSettings s;
	uint32_t w = 0, h = 0;
	// Photo Fast: the stream frame's size.
	next_capture_size(true, s, o, &w, &h);
	CHECK(w == 1920 && h == 1440);
	// Photo Full: the full still's.
	s.photo = PhotoSize::Full;
	next_capture_size(true, s, o, &w, &h);
	CHECK(w == 4096 && h == 3072);
	CHECK(effective_photo_size(s, o) == PhotoSize::Full);
	// Video: the stream's size, whatever the photo size.
	next_capture_size(false, s, o, &w, &h);
	CHECK(w == 1920 && h == 1440);
	// No Full still (the phone): Full falls back to Fast.
	SizeOffer phone;
	phone.stream = S(720, 1280);
	CHECK(effective_photo_size(s, phone) == PhotoSize::Fast);
	next_capture_size(true, s, phone, &w, &h);
	CHECK(w == 720 && h == 1280);
	CHECK(format_per_eye(4096, 3072) == "4096 \xC3\x97 3072 per eye");
	CHECK(format_per_eye(0, 0).empty());
}

void
test_chip_and_panel()
{
	UiInputs in;
	in.capture_text = "1920 \xC3\x97 1440 per eye";
	in.sizes = tablet_rear();
	HostUiState host;
	PictureRect pic;
	camui::State st = to_camui_state(in, host, pic);
	CHECK(st.capture_text == "1920 \xC3\x97 1440 per eye"); // Fast photo
	CHECK(st.pro.photo_full_w == 4096 && st.pro.photo_fast_w == 1920);
	CHECK(st.pro.video_full_w == 1920 && st.pro.video_smooth_w == 1280 && st.pro.video_smooth_h == 960);
	CHECK(st.pro.photo_size == camui::PhotoSize::Fast && st.pro.video_size == camui::VideoSize::Full);
	host.sizes.photo = PhotoSize::Full;
	st = to_camui_state(in, host, pic);
	CHECK(st.capture_text == "4096 \xC3\x97 3072 per eye"); // the NEXT photo's size
	host.mode = camui::Mode::Video;
	st = to_camui_state(in, host, pic);
	CHECK(st.capture_text == "1920 \xC3\x97 1440 per eye"); // the next clip's
	// Hidden sections: no still, no Smooth (the front pair / the phone).
	in.sizes.still = ModeDesc();
	in.sizes.smooth = ModeDesc();
	st = to_camui_state(in, host, pic);
	CHECK(st.pro.photo_full_w == 0 && st.pro.video_smooth_w == 0);

	// Intents: change + persist flags.
	ViewParams vp;
	HostUiState h;
	camui::Intent i{camui::IntentKind::SetPhotoSize, (float)camui::PhotoSize::Full};
	HostCommands c = apply_intents({i}, vp, pic, &h);
	CHECK(c.sizes_changed && h.sizes.photo == PhotoSize::Full);
	c = apply_intents({i}, vp, pic, &h);
	CHECK(!c.sizes_changed); // unchanged
	camui::Intent v{camui::IntentKind::SetVideoSize, (float)camui::VideoSize::Smooth};
	c = apply_intents({v}, vp, pic, &h);
	CHECK(c.sizes_changed && h.sizes.video == StreamSize::Smooth);
}

void
test_still_queue()
{
	// The shutter is not blocked by a Full still being saved: up to kMaxPendingStills.
	CHECK(still_queue_accepts(0));
	CHECK(still_queue_accepts(1));
	CHECK(still_queue_accepts(kMaxPendingStills - 1));
	CHECK(!still_queue_accepts(kMaxPendingStills));
	CHECK(kMaxPendingStills >= 2);
	// The notice: none for Fast, none for a fast Full, then "Saving full resolution…",
	// with a count as soon as more than one Full photo is outstanding.
	CHECK(still_saving_notice(0, 0).empty());
	CHECK(still_saving_notice(1, 100000000LL).empty());
	CHECK(still_saving_notice(1, kStillNoticeAfterNs) == "Saving full resolution\xE2\x80\xA6");
	CHECK(still_saving_notice(2, 0) == "Saving 2 full-resolution photos\xE2\x80\xA6");
	CHECK(still_saving_notice(3, 7000000000LL) == "Saving 3 full-resolution photos\xE2\x80\xA6");
	CHECK(std::string(kStillQueueFullNotice).find("One moment") == 0);
}

} // namespace

int
main()
{
	test_defaults_and_format();
	test_load_save();
	test_next_capture_size();
	test_chip_and_panel();
	test_still_queue();
	return CHECK_DONE();
}
