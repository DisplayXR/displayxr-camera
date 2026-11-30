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

// The picture shape: persisted, default Whole; what the viewfinder shows and what is stored.
void
test_picture_shape()
{
	CaptureSettings s;
	CHECK(s.shape == PictureShape::Whole); // the default: the camera's whole picture
	CHECK(format_settings(s).find("shape=whole\n") != std::string::npos);
	s.shape = PictureShape::Fill;
	CHECK(format_settings(s).find("shape=fill\n") != std::string::npos);
	CHECK(parse_settings(format_settings(s)) == s);
	CHECK(parse_settings("photo=full\nvideo=smooth\n").shape == PictureShape::Whole); // an older file
	CHECK(parse_settings("shape=fill\n").shape == PictureShape::Fill);
	CHECK(parse_settings("shape=16:9\n").shape == PictureShape::Whole); // unknown: the default
	{
		const std::string path = "test_capture_settings_shape.txt";
		CHECK(save_settings(path, s));
		CHECK(load_settings(path).shape == PictureShape::Fill); // across launches
		std::remove(path.c_str());
	}

	// Whole: the viewfinder shows the whole picture in Photo mode; a clip always fills.
	const float screen = 2560.0f / 1600.0f;
	CaptureSettings whole, fill;
	fill.shape = PictureShape::Fill;
	CHECK(!viewfinder_fills(whole, true) && viewfinder_fills(whole, false));
	CHECK(viewfinder_fills(fill, true) && viewfinder_fills(fill, false));
	CHECK(capture_crop_aspect(whole, true, screen) == 0.0);
	CHECK_NEAR(capture_crop_aspect(whole, false, screen), 1.6, 1e-6);
	CHECK_NEAR(capture_crop_aspect(fill, true, screen), 1.6, 1e-6);
	CHECK(capture_crop_aspect(fill, true, 0.0f) == 0.0); // the screen's shape unknown: nothing is cut

	// The sizes on the 16:10 tablet, per eye. Rear: stream 1920x1440 (video Full) or
	// 1280x960 (video Smooth), Full still 4096x3072. Front: stream 1280x960, no Full still.
	struct Row
	{
		const char *what;
		uint32_t stream_w, stream_h, still_w, still_h;
		PhotoSize photo;
		bool photo_mode;
		PictureShape shape;
		uint32_t w, h;
	};
	const Row rows[] = {
	    {"rear Full photo, 4:3", 1920, 1440, 4096, 3072, PhotoSize::Full, true, PictureShape::Whole, 4096, 3072},
	    {"rear Full photo, 16:10", 1920, 1440, 4096, 3072, PhotoSize::Full, true, PictureShape::Fill, 4096, 2560},
	    {"rear Fast photo, 4:3", 1920, 1440, 4096, 3072, PhotoSize::Fast, true, PictureShape::Whole, 1920, 1440},
	    {"rear Fast photo, 16:10", 1920, 1440, 4096, 3072, PhotoSize::Fast, true, PictureShape::Fill, 1920, 1200},
	    {"rear Fast photo on the Smooth stream, 4:3", 1280, 960, 4096, 3072, PhotoSize::Fast, true, PictureShape::Whole, 1280, 960},
	    {"rear Fast photo on the Smooth stream, 16:10", 1280, 960, 4096, 3072, PhotoSize::Fast, true, PictureShape::Fill, 1280, 800},
	    {"rear clip Full, either shape", 1920, 1440, 4096, 3072, PhotoSize::Full, false, PictureShape::Whole, 1920, 1200},
	    {"rear clip Full, either shape", 1920, 1440, 4096, 3072, PhotoSize::Fast, false, PictureShape::Fill, 1920, 1200},
	    {"rear clip Smooth", 1280, 960, 4096, 3072, PhotoSize::Fast, false, PictureShape::Whole, 1280, 800},
	    {"front photo (Fast only), 4:3", 1280, 960, 0, 0, PhotoSize::Full, true, PictureShape::Whole, 1280, 960},
	    {"front photo (Fast only), 16:10", 1280, 960, 0, 0, PhotoSize::Full, true, PictureShape::Fill, 1280, 800},
	    {"front clip", 1280, 960, 0, 0, PhotoSize::Fast, false, PictureShape::Whole, 1280, 800},
	};
	for (const Row &r : rows) {
		CaptureSettings cs;
		cs.photo = r.photo;
		cs.shape = r.shape;
		SizeOffer o;
		o.stream.w = r.stream_w, o.stream.h = r.stream_h;
		o.still.w = r.still_w, o.still.h = r.still_h;
		uint32_t w = 0, h = 0;
		next_capture_size(r.photo_mode, cs, o, &w, &h, capture_crop_aspect(cs, r.photo_mode, screen));
		if (w != r.w || h != r.h) {
			std::printf("  %s: %ux%u, expected %ux%u\n", r.what, w, h, r.w, r.h);
		}
		CHECK(w == r.w && h == r.h);
	}

	// The button's label.
	CHECK(shape_label(4096, 3072) == "4:3" && shape_label(1920, 1440) == "4:3" && shape_label(1280, 960) == "4:3");
	CHECK(shape_label(2560, 1600) == "16:10" && shape_label(1920, 1080) == "16:9");
	CHECK(shape_label(720, 1280) == "9:16" && shape_label(1080, 2400) == "9:20");
	CHECK(shape_label(2560, 1504) == "1.70:1"); // no common name: the number
	CHECK(shape_label(0, 100).empty());
}

// Where the whole picture is shown: inside what the rail leaves, against the rail.
void
test_whole_picture_frame()
{
	// The 2560x1600 tablet, the rail 132 dp of 1280 on the right: 4:3 at full
	// height is 2133.33 px wide; its right edge is the rail's (2296 px), its
	// left edge the pixel at or left of 162.67.
	CanvasRect pic;
	pic.w = (1280.0f - 132.0f) / 1280.0f;
	const CanvasRect f = whole_picture_frame(pic, 2560, 1600, 4.0f / 3.0f, false);
	CHECK_NEAR(f.y, 0.0, 1e-6);
	CHECK_NEAR(f.h, 1.0, 1e-6);
	CHECK_NEAR((f.x + f.w) * 2560, 2296.0, 1e-3);
	CHECK_NEAR(f.x * 2560, 162.0, 1e-3);
	CHECK(f.w * 2560 >= 1600.0 * 4 / 3 - 1e-3 && f.w * 2560 < 1600.0 * 4 / 3 + 1.0); // never narrower than 4:3, under a pixel wider
	CHECK_NEAR(f.w, 0.8333, 0.001); // about 83 % of the screen's width
	// The whole picture really is inside: the view mapping shows all of it (view_math.h).
	ViewParams vp;
	vp.eye_w = 1920, vp.eye_h = 1440;
	vp.canvas_aspect = 1.6f;
	vp.fit = true;
	vp.area = f;
	const ViewMapping m = compute_view_mapping(vp);
	CHECK(m.visible_u >= 1.0f - 1e-6f && m.visible_v >= 1.0f - 1e-6f); // nothing cut
	CHECK(m.visible_u < 1.001f && m.visible_v < 1.001f);                // and no visible bar inside the frame
	// A phone in portrait (rail below): a 9:16 eye on a 9:20 screen sits on the rail, centred across.
	CanvasRect pp;
	pp.h = (1280.0f - 132.0f) / 1280.0f;
	const CanvasRect g = whole_picture_frame(pp, 1080, 2400, 9.0f / 16.0f, true);
	CHECK_NEAR(g.x, 0.0, 1e-6);
	CHECK_NEAR(g.w, 1.0, 1e-6);
	CHECK_NEAR((g.y + g.h) * 2400, pp.h * 2400, 1.0);
	CHECK_NEAR(g.h * 2400, 1920.0, 1.01);
	// A picture of the free part's own shape fills it; unknown sizes give the free part back.
	const CanvasRect same = whole_picture_frame(pic, 2560, 1600, pic.w * 1.6f, false);
	CHECK_NEAR(same.x, 0.0, 1e-3);
	CHECK_NEAR(same.w, pic.w, 1e-3);
	CHECK(whole_picture_frame(pic, 0, 0, 4.0f / 3.0f, false).w == pic.w);
}

} // namespace

int
main()
{
	test_picture_shape();
	test_whole_picture_frame();
	test_defaults_and_format();
	test_load_save();
	test_next_capture_size();
	test_chip_and_panel();
	test_still_queue();
	return CHECK_DONE();
}
