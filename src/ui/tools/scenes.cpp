#include "tools/scenes.h"

namespace camui {

namespace {

// Picture rect of the 1280x800 viewfinder: 1148 x 800 (left of the rail).
constexpr float kPicW = 1148, kPicH = 800;

State main_state()
{
	State s;
	s.capture_text = "4096 \xC3\x97 3072 per eye";
	s.reticle.visible = true;
	s.reticle.x = 470 / kPicW;  // Main: reticle box left 400 top 320, 140 square
	s.reticle.y = 390 / kPicH;
	s.reticle.distance_m = 1.4f;
	s.reticle.serial = 1;
	s.hint_visible = true;
	// Main meter (420 tall): box 90..340, scene 130..300, tick centre 233.5
	s.meter.comfort_far = 90 / 420.f;
	s.meter.comfort_near = 340 / 420.f;
	s.meter.scene_far = 130 / 420.f;
	s.meter.scene_near = 300 / 420.f;
	s.meter.screen = 233.5f / 420.f;
	s.meter.near_label = "45 cm"; // distances at the scene's ends (depth_math.h)
	s.meter.far_label = "> 5 m";
	// The screen plane's distance (applied convergence) and the reticle say
	// the same thing in the same words (depth_math.h meter_distance_label).
	s.meter.screen_label = "1.5 m";
	s.reticle.distance_text = "1.5 m";
	return s;
}

}  // namespace

std::vector<Scene> scenes()
{
	std::vector<Scene> v;
	{
		v.push_back({"Main", "Main", "Main", main_state()});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.reticle.x = 320 / kPicW;  // DepthHint: box left 250 top 300
		s.reticle.y = 370 / kPicH;
		s.reticle.distance_m = 0.3f;
		s.reticle.distance_text = "30 cm";
		s.meter.screen_label = "30 cm";
		s.meter.near_label = "12 cm";
		s.warning.kind = Warning::TooNear;
		s.warning.suggest_m = 0.6f;
		s.meter.scene_far = 120 / 420.f;  // scene 120..412, tick centre 301.5
		s.meter.scene_near = 412 / 420.f;
		s.meter.screen = 301.5f / 420.f;
		v.push_back({"DepthHint", "DepthHint", "DepthHint", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.mode = Mode::Video;
		s.rec = RecState::Recording;
		s.rec_elapsed_s = 12;
		s.clip_target_s = 10;
		s.capture_text = "1080p per eye \xC2\xB7 30 fps";
		s.reticle.locked = true;
		v.push_back({"Recording", "Recording", "Recording", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.reticle.visible = false;  // the Pro mock-up shows neither reticle nor meter
		s.meter.visible = false;
		s.capture_text = "1/120 s \xC2\xB7 ISO 160";
		s.pro.open = true;
		s.pro.grid = true;
		s.pro.focus_m = 1.4f;
		s.pro.ev = -0.3f;
		s.pro.keep_originals = false;
		s.pro.depth_guide = true;
		v.push_back({"Pro", "Pro", "Pro", s});
	}
	{
		State s;
		s.screen = Screen::Review;
		v.push_back({"Review", "Review", "Review", s});
	}
	// ── states not drawn (docs/UI.md) ──
	{
		State s = main_state();
		s.viewer_tracked = false;
		v.push_back({"ViewerLost", "", "Main", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.shutter_veil = 0.92f;  // the shutter closed (src/shutter_blink.h kPeak)
		v.push_back({"ShutterClosed", "", "Main", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.camera_status = CameraStatus::Paused;
		v.push_back({"CameraPaused", "", "Main", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.camera_status = CameraStatus::Paused;
		s.camera_busy = true;  // starting / switching: three dots, no card
		v.push_back({"CameraSwitching", "", "Main", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.camera_status = CameraStatus::Unavailable;
		v.push_back({"CameraUnavailable", "", "Main", s});
	}
	{
		State s = main_state();
		s.camera_name = "Front camera";
		s.capture_text = "2048 \xC3\x97 1536 per eye";
		s.can_focus = false;
		s.reticle.distance_m = 0.6f;
		v.push_back({"FrontCamera", "", "Main", s});
	}
	{
		State s = main_state();
		s.camera_name = "Front camera";
		s.capture_text = "1/60 s \xC2\xB7 ISO 400";
		s.can_focus = false;
		s.hint_visible = false;
		s.reticle.visible = false;
		s.meter.visible = false;
		s.pro.open = true;
		v.push_back({"FrontCameraPro", "", "Pro", s});
	}
	{
		// The tablet's rear pair: both capture sizes offered (Fast photo, Full video).
		State s;
		for (const Scene &e : v)
			if (e.name == "Pro") s = e.state;
		s.pro.photo_size = PhotoSize::Fast;
		s.pro.photo_full_w = 4096, s.pro.photo_full_h = 3072, s.pro.photo_fast_w = 1920, s.pro.photo_fast_h = 1440;
		s.pro.video_size = VideoSize::Full;
		s.pro.video_full_w = 1920, s.pro.video_full_h = 1440, s.pro.video_smooth_w = 1280, s.pro.video_smooth_h = 960;
		v.push_back({"ProSizes", "", "Pro", s});
	}
	{
		// The whole 4:3 picture, framed beside the rail on the 16:10 tablet
		// (1066.7 of 1280 dp wide, against the rail), the shape button "4:3".
		State s = main_state();
		s.shape_label = "4:3";
		s.shape_fill = false;
		s.framed = true;
		s.frame_w = (800.0f * 4 / 3) / 1280.0f;
		s.frame_x = (1280.0f - 132.0f) / 1280.0f - s.frame_w;
		s.frame_y = 0, s.frame_h = 1;
		s.pro.grid = true;
		v.push_back({"MainWhole", "", "Main", s});
	}
	{
		// The picture fills the screen and the photo is cut to it: "16:10".
		State s = main_state();
		s.shape_label = "16:10";
		s.shape_fill = true;
		s.capture_text = "4096 \xC3\x97 2560 per eye";
		v.push_back({"MainFill", "", "Main", s});
	}
	{
		// A device with a front pair only (a phone): no flip button.
		State s = main_state();
		s.camera_name = "Front camera";
		s.capture_text = "720 \xC3\x97 1280 per eye";
		s.can_focus = false;
		s.can_flip = false;
		s.reticle.distance_m = 0.5f;
		v.push_back({"FrontOnly", "", "Main", s});
	}
	{
		State s = main_state();
		s.mode = Mode::Video;
		s.hint_visible = false;
		s.capture_text = "1080p per eye \xC2\xB7 30 fps";
		v.push_back({"VideoIdle", "", "Main", s});
	}
	{
		State s = main_state();
		s.mode = Mode::Video;
		s.rec = RecState::Paused;
		s.rec_elapsed_s = 4;
		s.clip_target_s = 10;
		s.hint_visible = false;
		s.capture_text = "1080p per eye \xC2\xB7 30 fps";
		s.reticle.locked = true;
		v.push_back({"RecordingPaused", "", "Recording", s});
	}
	{
		State s = main_state();
		s.hint_visible = false;
		s.warning.kind = Warning::TooDeep;
		s.reticle.distance_m = 6.0f;
		s.reticle.distance_text = "4 m";
		s.meter.screen_label = "4 m";
		s.meter.scene_far = 20 / 420.f;
		s.meter.scene_near = 280 / 420.f;
		s.meter.screen = 200 / 420.f;
		v.push_back({"TooDeep", "", "Main", s});
	}
	{
		// The SCREEN tick at the bar's top, the far end with it: the plane at
		// infinity, FAR and the far distance give way to SCREEN's row.
		State s = main_state();
		s.hint_visible = false;
		s.meter.screen = 0.0f;
		s.meter.scene_far = 0.0f;
		s.meter.scene_near = 210 / 420.f;
		s.meter.far_label = "\xE2\x88\x9E";
		s.meter.near_label = "1 m";
		s.meter.screen_label = "\xE2\x88\x9E";
		s.reticle.distance_text = "\xE2\x88\x9E";
		v.push_back({"MeterScreenTop", "", "Main", s});
	}
	{
		// The SCREEN tick at the bar's bottom, the near end with it.
		State s = main_state();
		s.hint_visible = false;
		s.meter.screen = 1.0f;
		s.meter.scene_near = 1.0f;
		s.meter.scene_far = 130 / 420.f;
		s.meter.near_label = "12 cm";
		s.meter.far_label = "> 5 m";
		s.meter.screen_label = "12 cm";
		s.reticle.distance_text = "12 cm";
		v.push_back({"MeterScreenBottom", "", "Main", s});
	}
	{
		State s;
		s.screen = Screen::Review;
		s.review.is_video = true;
		s.review.position = 0.33f;
		s.review.duration_s = 12;
		s.review.info = "Rear camera \xC2\xB7 1080p per eye \xC2\xB7 30 fps";
		v.push_back({"ReviewVideo", "", "Review", s});
	}
	{
		State s;
		s.screen = Screen::Review;
		s.review.show_2d = true;
		s.review.hint_visible = false;
		s.review.depth_plane = 0.7f;
		s.review.depth_plane_m = 2.1f;
		v.push_back({"Review2D", "", "Review", s});
	}
	{
		State s;
		s.screen = Screen::Review;
		s.review.has_depth_map = false;
		s.review.hint_visible = false;
		v.push_back({"ReviewNoDepthMap", "", "Review", s});
	}
	// ── long and translated strings (truncation, Latin Ext / Greek / Cyrillic,
	// and characters outside the bundled fonts: CJK draws the fallback mark) ──
	{
		State s = main_state();
		s.hint_visible = true;
		s.camera_name = "R\xC3\xBC" "ckw\xC3\xA4rtige Kamera mit einem au\xC3\x9F" "ergew\xC3\xB6hnlich langen Namen";
		s.capture_text = "4096 \xC3\x97 3072 pro Auge \xC2\xB7 30 Bilder pro Sekunde \xC2\xB7 HDR";
		s.warning.kind = Warning::TooNear;
		s.reticle.x = 0.5f;
		s.reticle.y = 0.2f;
		v.push_back({"LongStrings", "", "Main", s});
	}
	{
		State s = main_state();
		s.camera_name = "\xD0\x97\xD0\xB0\xD0\xB4\xD0\xBD\xD1\x8F\xD1\x8F \xD0\xBA\xD0\xB0\xD0\xBC\xD0\xB5\xD1\x80\xD0\xB0 "
		                "\xC2\xB7 \xCE\xA0\xCE\xAF\xCF\x83\xCF\x89 \xCE\xBA\xCE\xAC\xCE\xBC\xCE\xB5\xCF\x81\xCE\xB1";
		s.capture_text = "\xC5\x81\xC3\xB3" "d\xC5\xBA \xC2\xB7 \xC8\x98" "tef\xC4\x83" "nescu \xC2\xB7 \xE7\x9B\xB8\xE6\x9C\xBA";
		s.mode = Mode::Video;
		s.rec = RecState::Recording;
		s.rec_elapsed_s = 3725;
		s.clip_target_s = 10;
		s.hint_visible = false;
		v.push_back({"Translated", "", "Recording", s});
	}
	{
		State s;
		s.screen = Screen::Review;
		s.review.when = "Mittwoch, 24. November 2026, 10:42";
		s.review.info = "R\xC3\xBC" "ckw\xC3\xA4rtige Kamera \xC2\xB7 4096 \xC3\x97 3072 pro Auge \xC2\xB7 Tiefenkarte";
		v.push_back({"ReviewLongStrings", "", "Review", s});
	}
	// ── Review as the app's first stage draws it (no blur slider: no depth map
	// yet), and its states ──
	auto app_review = [] {
		State s;
		s.screen = Screen::Review;
		s.review.has_depth_map = false;
		s.review.has_prev = true;
		s.review.has_next = true;
		s.review.hint_visible = false;
		return s;
	};
	{
		State s = app_review();
		v.push_back({"ReviewStill", "", "Review", s});
	}
	{
		State s = app_review();
		s.review.is_video = true;
		s.review.playing = true;
		s.review.position = 0.33f;
		s.review.duration_s = 12;
		s.review.info = "Rear camera \xC2\xB7 1920 \xC3\x97 1080 per eye";
		v.push_back({"ReviewClip", "", "Review", s});
	}
	{
		State s = app_review();
		s.review.confirm_delete = true;
		v.push_back({"ReviewDelete", "", "Review", s});
	}
	{
		State s = app_review();
		s.review.has_prev = false;
		s.review.can_open_in_player = false;
		s.review.notice = "The gallery is busy. Try again in 2 min.";
		s.review.depth_plane_has_distance = false;
		s.review.depth_plane = 0.7f;
		v.push_back({"ReviewNotice", "", "Review", s});
	}
	{
		State s = app_review();
		s.review.has_next = false;
		s.review.loading = true;
		s.review.info.clear();
		v.push_back({"ReviewLoading", "", "Review", s});
	}
	{
		// A post running: the primary button shows its progress and cancels it.
		State s = app_review();
		s.review.post_busy = true;
		s.review.post_label = "Uploading\xE2\x80\xA6 42 %";
		v.push_back({"ReviewPosting", "", "Review", s});
	}
	{
		State s = app_review();
		s.review.error = "This capture cannot be opened.";
		v.push_back({"ReviewError", "", "Review", s});
	}
	return v;
}

const Scene *find_scene(const std::string &name)
{
	static std::vector<Scene> all = scenes();
	for (const Scene &s : all)
		if (s.name == name) return &s;
	return nullptr;
}

}  // namespace camui
