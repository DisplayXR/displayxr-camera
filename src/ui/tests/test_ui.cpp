// camui host tests: layout positions vs the mock-ups, hit-testing, touch ->
// intents, motion determinism. No GPU. Run: ctest --test-dir build-ui
#include "camui/camui.h"
#include "tools/scenes.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace camui;

static int g_fail = 0, g_pass = 0;
#define EXPECT(c)                                                                                                      \
	do {                                                                                                           \
		if (c)                                                                                                 \
			g_pass++;                                                                                      \
		else {                                                                                                 \
			g_fail++;                                                                                      \
			std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                                       \
		}                                                                                                      \
	} while (0)
#define NEAR(a, b, tol) EXPECT(std::fabs((double)(a) - (double)(b)) <= (tol))

static State scene(const char *n) { return find_scene(n)->state; }

static Rect rect_of(Ui &ui, int id)
{
	Rect r;
	if (!ui.control_rect(id, &r)) return Rect{-1, -1, 0, 0};
	return r;
}

struct Driver {
	Ui ui;
	State st;
	double t = 10.0;
	explicit Driver(State s, int w = 1280, int h = 800, float d = 1.0f) : st(std::move(s))
	{
		ui.set_viewport(w, h, d);
		ui.settle();
		ui.update(st, t);
	}
	std::vector<Intent> tap(float x, float y, double hold = 0.05)
	{
		ui.touch({TouchType::Down, 0, x, y, t});
		t += hold;
		ui.touch({TouchType::Up, 0, x, y, t});
		ui.update(st, t);
		t += 0.02;
		return ui.take_intents();
	}
	std::vector<Intent> tap_ctl(int id)
	{
		Rect r = rect_of(ui, id);
		return tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
	}
};

static void test_layout_matches_mockups()
{
	// Main at 1280x800 dp @1: positions read off the mock-up.
	Driver d(scene("Main"));
	Rect sh = rect_of(d.ui, kCtlShutter);
	NEAR(sh.x, 1172, 0.5);
	NEAR(sh.y, 378, 0.5);
	NEAR(sh.w, 84, 0.5);
	Rect pro = rect_of(d.ui, kCtlPro);  // 48 button, target stays 48 (>= 44)
	NEAR(pro.x, 1190, 0.5);
	NEAR(pro.y, 24, 0.5);
	Rect ph = rect_of(d.ui, kCtlModePhoto);
	NEAR(ph.y, 260, 0.5);
	NEAR(ph.h, 44, 0.5);
	NEAR(ph.x, 1176.95, 0.6);  // Chrome: 1176.95, 74.08 wide
	NEAR(ph.w, 74.08, 0.6);
	Rect fl = rect_of(d.ui, kCtlFlip);
	NEAR(fl.y, 484, 0.5);
	Rect th = rect_of(d.ui, kCtlThumbnail);
	NEAR(th.x, 1184, 0.5);
	NEAR(th.y, 716, 0.5);
	Rect pic = d.ui.picture_rect();
	NEAR(pic.w, 1148, 0.01);
	NEAR(pic.h, 800, 0.01);

	// Pro panel controls (Chrome getBoundingClientRect of the mock-up).
	Driver p(scene("Pro"));
	Rect linked = rect_of(p.ui, kCtlFocusLinked);
	NEAR(linked.x, 819, 0.5);
	NEAR(linked.y, 118, 0.5);
	NEAR(linked.w, 92.66, 0.5);
	Rect follow = rect_of(p.ui, kCtlPlaneFollow);
	NEAR(follow.y, 283, 0.5);
	NEAR(follow.w, 141, 0.5);
	Rect close = rect_of(p.ui, kCtlProClose);
	NEAR(close.x, 1075, 0.5);
	NEAR(close.y, 29, 0.5);

	// Review: buttons (Chrome: Open in Player 901.02 / 170.55, Post 1081.56 / 174.44).
	Driver r(scene("Review"));
	Rect op = rect_of(r.ui, kCtlOpenInPlayer);
	NEAR(op.x, 901.02, 0.6);
	NEAR(op.w, 170.55, 0.6);
	Rect pg = rect_of(r.ui, kCtlPostToGallery);
	NEAR(pg.x, 1081.56, 0.6);
	NEAR(pg.w, 174.44, 0.6);
	Rect del = rect_of(r.ui, kCtlDelete);
	NEAR(del.x, 1216, 0.5);
	NEAR(del.y, 14, 0.5);
}

static void test_density_scales()
{
	Driver a(scene("Main"));
	Driver b(scene("Main"), 2560, 1600, 2.0f);
	for (int id : {kCtlShutter, kCtlPro, kCtlFlip, kCtlThumbnail}) {
		Rect r1 = rect_of(a.ui, id), r2 = rect_of(b.ui, id);
		NEAR(r2.x, r1.x * 2, 1.0);
		NEAR(r2.y, r1.y * 2, 1.0);
		NEAR(r2.w, r1.w * 2, 1.0);
	}
}

static void test_targets_at_least_44dp()
{
	for (const Scene &sc : scenes()) {
		for (float d : {1.0f, 2.0f}) {
			Driver dr(sc.state, (int)(1280 * d), (int)(800 * d), d);
			for (int id = 1; id < kCtlCount; id++) {
				Rect r;
				if (!dr.ui.control_rect(id, &r)) continue;
				if (r.w < 44 * d - 0.01f || r.h < 44 * d - 0.01f) {
					std::printf("  %s: control %d is %.1f x %.1f px\n", sc.name.c_str(), id, r.w, r.h);
					EXPECT(false);
				} else {
					EXPECT(true);
				}
			}
		}
	}
}

static void test_hit_testing()
{
	Driver d(scene("Main"));
	EXPECT(d.ui.hit_test(1214, 420) == kCtlShutter);
	EXPECT(d.ui.hit_test(600, 200) == -1);   // the picture
	EXPECT(d.ui.hit_test(1214, 150) == -2);  // empty rail: chrome, not picture
	// Pro panel open: its body absorbs, controls inside win.
	Driver p(scene("Pro"));
	EXPECT(p.ui.hit_test(960, 700) == -2);
	EXPECT(p.ui.hit_test(865, 140) == kCtlFocusLinked);
	EXPECT(p.ui.hit_test(600, 300) == -1);
	// Recording hides mode / flip / thumbnail / pro: their places are not controls.
	Driver r(scene("Recording"));
	EXPECT(r.ui.hit_test(1214, 282) != kCtlModePhoto);
	Rect dummy;
	EXPECT(!r.ui.control_rect(kCtlThumbnail, &dummy));
	EXPECT(!r.ui.control_rect(kCtlPro, &dummy));
	EXPECT(r.ui.control_rect(kCtlPause, &dummy));
	EXPECT(r.ui.control_rect(kCtlPhotoWhileRec, &dummy));
	// Fixed focus: no focus section in the pro panel.
	Driver f(scene("FrontCameraPro"));
	EXPECT(!f.ui.control_rect(kCtlFocusSlider, &dummy));
	EXPECT(f.ui.control_rect(kCtlPlaneHold, &dummy));
}

static bool has(const std::vector<Intent> &v, IntentKind k)
{
	for (const Intent &i : v)
		if (i.kind == k) return true;
	return false;
}

static void test_intents()
{
	Driver d(scene("Main"));
	auto i = d.tap_ctl(kCtlShutter);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Shutter);
	i = d.tap_ctl(kCtlModeVideo);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetMode && i[0].value == 1);
	i = d.tap_ctl(kCtlPro);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetProOpen && i[0].value == 1);
	i = d.tap_ctl(kCtlFlip);
	EXPECT(has(i, IntentKind::Flip));
	i = d.tap_ctl(kCtlThumbnail);
	EXPECT(has(i, IntentKind::OpenReview));

	// Picture tap, normalised to the picture rect.
	i = d.tap(574, 400);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::TapPicture);
	if (!i.empty()) {
		NEAR(i[0].x, 0.5, 0.001);
		NEAR(i[0].y, 0.5, 0.001);
	}
	// Second tap close in time and space: a double tap.
	i = d.tap(580, 404);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::DoubleTapPicture);
	// Slow taps are two taps.
	d.t += 1.0;
	i = d.tap(300, 300);
	d.t += 1.0;
	auto j = d.tap(300, 300);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::TapPicture);
	EXPECT(j.size() == 1 && j[0].kind == IntentKind::TapPicture);
	// A long press is not a tap; a drag is not a tap.
	d.t += 1.0;
	i = d.tap(300, 300, 0.8);
	EXPECT(i.empty());
	d.ui.touch({TouchType::Down, 0, 300, 300, d.t});
	d.ui.touch({TouchType::Move, 0, 360, 300, d.t + 0.05});
	d.ui.touch({TouchType::Up, 0, 360, 300, d.t + 0.1});
	d.ui.update(d.st, d.t + 0.1);
	EXPECT(d.ui.take_intents().empty());
	// A tap on the empty rail does nothing.
	d.t += 1.0;
	EXPECT(d.tap(1214, 150).empty());
	// Pressing a button and sliding off cancels it.
	Rect sh = rect_of(d.ui, kCtlShutter);
	d.ui.touch({TouchType::Down, 0, sh.x + 40, sh.y + 40, d.t});
	d.ui.touch({TouchType::Move, 0, 600, 400, d.t + 0.05});
	d.ui.touch({TouchType::Up, 0, 600, 400, d.t + 0.1});
	d.ui.update(d.st, d.t + 0.1);
	EXPECT(d.ui.take_intents().empty());
	// A second finger is ignored while the first is down.
	d.t += 1.0;
	d.ui.touch({TouchType::Down, 0, sh.x + 40, sh.y + 40, d.t});
	d.ui.touch({TouchType::Down, 1, 600, 400, d.t + 0.01});
	d.ui.touch({TouchType::Up, 1, 600, 400, d.t + 0.02});
	d.ui.touch({TouchType::Up, 0, sh.x + 40, sh.y + 40, d.t + 0.05});
	d.ui.update(d.st, d.t + 0.05);
	i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Shutter);

	// Recording rail.
	Driver r(scene("Recording"));
	EXPECT(has(r.tap_ctl(kCtlPause), IntentKind::PauseResume));
	EXPECT(has(r.tap_ctl(kCtlPhotoWhileRec), IntentKind::PhotoWhileRecording));
	EXPECT(has(r.tap_ctl(kCtlShutter), IntentKind::Shutter));

	// Pro panel: segmented, switches (whole row), close.
	Driver p(scene("Pro"));
	i = p.tap_ctl(kCtlFocusManual);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetFocusMode && i[0].value == (float)FocusMode::Manual);
	i = p.tap_ctl(kCtlPlaneHold);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetDepthPlaneMode && i[0].value == (float)DepthPlaneMode::Hold);
	i = p.tap_ctl(kCtlGrid);  // grid is on in the scene -> off
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetGrid && i[0].value == 0);
	i = p.tap_ctl(kCtlKeepOriginals);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetKeepOriginals && i[0].value == 1);
	i = p.tap(830, 512);  // on the "Keep originals" label, not the switch
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetKeepOriginals);
	i = p.tap_ctl(kCtlProClose);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetProOpen && i[0].value == 0);

	// Warning card action; review actions.
	Driver w(scene("DepthHint"));
	EXPECT(has(w.tap_ctl(kCtlWarningAction), IntentKind::WarningAction));
	Driver c(scene("CameraPaused"));
	EXPECT(has(c.tap_ctl(kCtlCameraCardAction), IntentKind::CameraCardAction));
	Driver v(scene("Review"));
	EXPECT(has(v.tap_ctl(kCtlBack), IntentKind::Back));
	i = v.tap_ctl(kCtlToggle2D);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Toggle2D && i[0].value == 1);
	EXPECT(has(v.tap_ctl(kCtlDelete), IntentKind::Delete));
	EXPECT(has(v.tap_ctl(kCtlOpenInPlayer), IntentKind::OpenInPlayer));
	EXPECT(has(v.tap_ctl(kCtlPostToGallery), IntentKind::PostToGallery));
}

static void test_sliders()
{
	Driver p(scene("Pro"));
	Rect fs = rect_of(p.ui, kCtlFocusSlider);
	// The track is the rect minus the 11 px knob overhang each side.
	float x0 = fs.x + 11, x1 = fs.x + fs.w - 11, y = fs.y + fs.h * 0.5f;
	p.ui.touch({TouchType::Down, 0, x0, y, p.t});
	p.ui.touch({TouchType::Move, 0, (x0 + x1) * 0.5f, y, p.t + 0.05});
	p.ui.touch({TouchType::Move, 0, x1 + 50, y, p.t + 0.10});
	p.ui.touch({TouchType::Up, 0, x1 + 50, y, p.t + 0.15});
	p.ui.update(p.st, p.t + 0.15);
	auto i = p.ui.take_intents();
	// Linked -> dragging focus switches to Manual first.
	EXPECT(i.size() == 5);
	if (i.size() == 5) {
		EXPECT(i[0].kind == IntentKind::SetFocusMode && i[0].value == (float)FocusMode::Manual);
		EXPECT(i[1].kind == IntentKind::SetFocusDistance && i[1].phase == Phase::Begin);
		NEAR(i[1].value, 0.11, 0.005);
		EXPECT(i[2].phase == Phase::Change);
		NEAR(focus_to_slider(i[2].value), 0.5, 0.01);
		EXPECT(i[3].phase == Phase::Change && std::isinf(i[3].value));  // clamped to the end: infinity
		EXPECT(i[4].phase == Phase::End && std::isinf(i[4].value));
	}
	// Exposure: centre detent snaps to 0 EV.
	Rect ex = rect_of(p.ui, kCtlExposureSlider);
	float mid = ex.x + ex.w * 0.5f + 0.5f;
	p.t += 1;
	p.ui.touch({TouchType::Down, 0, mid, ex.y + 14, p.t});
	p.ui.touch({TouchType::Up, 0, mid, ex.y + 14, p.t + 0.05});
	p.ui.update(p.st, p.t + 0.05);
	i = p.ui.take_intents();
	EXPECT(!i.empty() && i.back().kind == IntentKind::SetExposure && i.back().value == 0.0f);

	Driver v(scene("Review"));
	Rect b = rect_of(v.ui, kCtlBlurSlider);
	v.ui.touch({TouchType::Down, 0, b.x + 11 + (b.w - 22) * 0.25f, b.y + 14, v.t});
	v.ui.touch({TouchType::Up, 0, b.x + 11 + (b.w - 22) * 0.25f, b.y + 14, v.t + 0.05});
	v.ui.update(v.st, v.t + 0.05);
	i = v.ui.take_intents();
	EXPECT(i.size() == 2 && i[0].kind == IntentKind::SetBlur);
	if (i.size() == 2) NEAR(i[1].value, 0.25, 0.01);
}

static float max_alpha_in(const DrawList &dl, float x0, float y0, float x1, float y1)
{
	float a = 0;
	for (const Prim &p : dl.prims)
		if (p.quad[0] >= x0 && p.quad[2] <= x1 && p.quad[1] >= y0 && p.quad[3] <= y1 &&
		    (PrimKind)(uint32_t)p.params[1] == PrimKind::RRect && p.shape[2] - p.shape[0] > 330)  // the panel
			a = std::max(a, p.fill[3]);
	return a;
}

static void test_motion()
{
	// Opening the pro panel: 180 ms ease-out, deterministic in time.
	State st = scene("Main");
	Ui ui;
	ui.set_viewport(1280, 800, 1);
	ui.settle();
	ui.update(st, 0.0);
	st.pro.open = true;
	float a0 = max_alpha_in(ui.update(st, 1.0), 780, 0, 1140, 800);
	float a1 = max_alpha_in(ui.update(st, 1.06), 780, 0, 1140, 800);
	float a2 = max_alpha_in(ui.update(st, 1.18), 780, 0, 1140, 800);
	float a3 = max_alpha_in(ui.update(st, 2.0), 780, 0, 1140, 800);
	EXPECT(a0 == 0.0f);                 // starts closed
	EXPECT(a1 > 0.0f && a1 < a2);       // in motion
	NEAR(a2, 0.92, 0.001);              // done at 180 ms (panel alpha .92)
	NEAR(a3, 0.92, 0.001);
	// Same inputs, same frame: a fresh UI driven identically matches.
	Ui ui2;
	ui2.set_viewport(1280, 800, 1);
	ui2.settle();
	State s0 = scene("Main");
	ui2.update(s0, 0.0);
	ui2.update(st, 1.0);
	NEAR(max_alpha_in(ui2.update(st, 1.06), 780, 0, 1140, 800), a1, 1e-6);

	// The reticle relaxes after 2 s (the brackets' box shrinks).
	State r = scene("Main");
	Ui u;
	u.set_viewport(1280, 800, 1);
	u.settle();
	auto width_of_reticle = [&](double t) {
		const DrawList &dl = u.update(r, t);
		float x0 = 1e9, x1 = -1e9;
		for (const Prim &p : dl.prims) {
			if ((PrimKind)(uint32_t)p.params[1] != PrimKind::RRect || p.stroke[3] <= 0 || p.params[0] < 2) continue;
			if (std::fabs(p.stroke[0] - 0xF5 / 255.0f) > 0.01f) continue;  // accent brackets only
			x0 = std::min(x0, p.quad[0]);
			x1 = std::max(x1, p.quad[2]);
		}
		return x1 - x0;
	};
	float w0 = width_of_reticle(0.0);
	float w1 = width_of_reticle(1.5);
	float w2 = width_of_reticle(3.0);
	NEAR(w0, 140, 1.0);
	NEAR(w1, 140, 1.0);
	EXPECT(w2 < 110);
	// A new tap (serial) brings it back to full size.
	r.reticle.serial++;
	float w3 = width_of_reticle(3.5);
	EXPECT(w3 > 140);  // the appear "pop" starts slightly larger
	NEAR(width_of_reticle(3.8), 140, 1.0);
}

static void test_formatting()
{
	EXPECT(format_distance(1.4f) == "1.4 m");
	EXPECT(format_distance(0.3f) == "0.3 m");
	EXPECT(format_distance(0.11f) == "11 cm");
	EXPECT(format_distance(12.f) == "12 m");
	EXPECT(format_distance(INFINITY) == "\xE2\x88\x9E");
	EXPECT(format_ev(-0.3f) == "\xE2\x88\x92" "0.3 EV");
	EXPECT(format_ev(0.02f) == "0.0 EV");
	EXPECT(format_ev(1.0f) == "+1.0 EV");
	EXPECT(format_clock(12) == "00:12");
	EXPECT(format_clock(3723) == "1:02:03");
	NEAR(focus_to_slider(1.4f), 0.46, 0.005);  // the mock-up's knob
	NEAR(focus_to_slider(slider_to_focus(0.3f)), 0.3, 1e-4);
	EXPECT(std::isinf(slider_to_focus(1.0f)));
}

static void test_all_scenes_paint_at_all_sizes()
{
	const int sizes[][2] = {{1280, 800}, {2560, 1600}, {1280, 720}, {1024, 768}, {1920, 1200}, {800, 600}};
	const float dens[] = {1, 2, 1, 1, 1.5f, 1};
	for (const Scene &sc : scenes())
		for (int k = 0; k < 6; k++) {
			Ui ui;
			ui.set_viewport(sizes[k][0], sizes[k][1], dens[k]);
			ui.settle();
			const DrawList &dl = ui.update(sc.state, 1.0);
			EXPECT(!dl.prims.empty());
			bool inside = true;
			for (const Prim &p : dl.prims)
				if (p.quad[2] < -2 || p.quad[3] < -4 || p.quad[0] > sizes[k][0] + 2 || p.quad[1] > sizes[k][1] + 2)
					inside = false;
			EXPECT(inside);
		}
}

int main()
{
	test_layout_matches_mockups();
	test_density_scales();
	test_targets_at_least_44dp();
	test_hit_testing();
	test_intents();
	test_sliders();
	test_motion();
	test_formatting();
	test_all_scenes_paint_at_all_sizes();
	std::printf("%d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
