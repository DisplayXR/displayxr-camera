// camui host tests: layout positions vs the mock-ups, hit-testing, touch ->
// intents, motion determinism. No GPU. Run: ctest --test-dir build-ui
#include "camui/camui.h"
#include "internal.h"
#include "tools/scenes.h"

#include <algorithm>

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

// ── The layout grid: every scene at every supported surface ────────────────
//
// Densities 1, 1.5, 2, 2.625 x surfaces 1280x800, 2560x1600, 1920x1080,
// 2400x1080, 800x480, 1080x2400. A combination whose short side is under
// 320 dp is below the supported floor (no Android device is that small) and
// is skipped; the skipped list is printed.
struct Surface {
	int w, h;
	float d;
};
static std::vector<Surface> surfaces(std::vector<std::string> *skipped = nullptr)
{
	std::vector<Surface> v;
	const int sz[][2] = {{1280, 800}, {2560, 1600}, {1920, 1080}, {2400, 1080}, {800, 480}, {1080, 2400}};
	for (const auto &wh : sz)
		for (float d : {1.0f, 1.5f, 2.0f, 2.625f}) {
			if (std::min(wh[0], wh[1]) / d < 320.0f - 0.01f) {
				if (skipped) skipped->push_back(std::to_string(wh[0]) + "x" + std::to_string(wh[1]) + "@" + std::to_string(d).substr(0, 5));
				continue;
			}
			v.push_back({wh[0], wh[1], d});
		}
	// The phone's 3D tiles as the app draws them (0.75 of 2400x1080, 1800 / 1280
	// px per dp in both orientations: 1280x576 dp and 576x1280 dp).
	v.push_back({1800, 810, 1800.0f / 1280.0f});
	v.push_back({810, 1800, 1800.0f / 1280.0f});
	return v;
}

static bool rects_overlap(const Rect &a, const Rect &b, float slack = 0.5f)
{
	return a.x + slack < b.x + b.w && b.x + slack < a.x + a.w && a.y + slack < b.y + b.h && b.y + slack < a.y + a.h;
}

static std::string where(const Scene &sc, const Surface &s)
{
	char b[96];
	std::snprintf(b, sizeof b, "%s @ %dx%d d%.3g", sc.name.c_str(), s.w, s.h, s.d);
	return b;
}

static void test_targets_grid()
{
	std::vector<std::string> skipped;
	auto list = surfaces(&skipped);
	std::printf("  layout grid: %zu surfaces x %zu scenes; skipped (short side < 320 dp):", list.size(), scenes().size());
	for (auto &k : skipped) std::printf(" %s", k.c_str());
	std::printf("\n");
	for (const Scene &sc : scenes())
		for (const Surface &sf : list) {
			Driver dr(sc.state, sf.w, sf.h, sf.d);
			auto ctl = dr.ui.layout_controls();
			bool ok_size = true, ok_overlap = true, ok_reach = true, ok_inside = true;
			for (size_t i = 0; i < ctl.size(); i++) {
				const Rect &t = ctl[i].target;
				// at least 44 dp, unless partly scrolled out of the pro panel's view
				if (!ctl[i].clipped && (t.w < 44 * sf.d - 0.01f || t.h < 44 * sf.d - 0.01f)) {
					std::printf("  %s: control %d target %.1f x %.1f px\n", where(sc, sf).c_str(), ctl[i].id, t.w, t.h);
					ok_size = false;
				}
				if (t.x < -0.5f || t.y < -0.5f || t.x + t.w > sf.w + 0.5f || t.y + t.h > sf.h + 0.5f) {
					std::printf("  %s: control %d target off-screen\n", where(sc, sf).c_str(), ctl[i].id);
					ok_inside = false;
				}
				int hit = dr.ui.hit_test(t.x + t.w * 0.5f, t.y + t.h * 0.5f);
				if (hit != ctl[i].id) {
					std::printf("  %s: control %d not reachable at its centre (got %d)\n", where(sc, sf).c_str(), ctl[i].id, hit);
					ok_reach = false;
				}
				for (size_t j = i + 1; j < ctl.size(); j++)
					if (rects_overlap(t, ctl[j].target)) {
						std::printf("  %s: targets %d and %d overlap\n", where(sc, sf).c_str(), ctl[i].id, ctl[j].id);
						ok_overlap = false;
					}
			}
			EXPECT(ok_size);
			EXPECT(ok_overlap);
			EXPECT(ok_reach);
			EXPECT(ok_inside);
		}
}

// Nothing partly off-screen, no text over a control it does not label, no
// two chrome texts on top of each other.
static void test_paint_grid()
{
	for (const Scene &sc : scenes())
		for (const Surface &sf : surfaces()) {
			Driver dr(sc.state, sf.w, sf.h, sf.d);
			const DrawList &dl = dr.ui.update(dr.st, dr.t);
			bool inside = true;
			for (const Prim &p : dl.prims)
				if (p.quad[0] < -1.01f || p.quad[1] < -1.01f || p.quad[2] > sf.w + 1.01f || p.quad[3] > sf.h + 1.01f) {
					std::printf("  %s: prim partly off-screen (%.0f,%.0f)-(%.0f,%.0f)\n", where(sc, sf).c_str(), p.quad[0],
					            p.quad[1], p.quad[2], p.quad[3]);
					inside = false;
					break;
				}
			EXPECT(inside);
			auto texts = dr.ui.layout_texts();
			auto ctl = dr.ui.layout_controls();
			bool clear = true;
			for (const auto &t : texts) {
				if (t.rect.x < -0.5f || t.rect.y < -0.5f || t.rect.x + t.rect.w > sf.w + 0.5f ||
				    t.rect.y + t.rect.h > sf.h + 0.5f) {
					std::printf("  %s: text \"%s\" partly off-screen\n", where(sc, sf).c_str(), t.text.c_str());
					clear = false;
				}
				for (const auto &c : ctl)
					if (c.id != t.owner && rects_overlap(t.rect, c.drawn, 1.0f)) {
						std::printf("  %s: text \"%s\" over control %d\n", where(sc, sf).c_str(), t.text.c_str(), c.id);
						clear = false;
					}
			}
			for (size_t i = 0; i < texts.size(); i++)
				for (size_t j = i + 1; j < texts.size(); j++)
					if (texts[i].owner >= 0 && texts[j].owner >= 0 && rects_overlap(texts[i].rect, texts[j].rect, 1.0f)) {
						std::printf("  %s: texts \"%s\" and \"%s\" overlap\n", where(sc, sf).c_str(), texts[i].text.c_str(),
						            texts[j].text.c_str());
						clear = false;
					}
			EXPECT(clear);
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
	// A second finger cancels the first finger's press (a pinch is not a tap).
	d.t += 1.0;
	d.ui.touch({TouchType::Down, 0, sh.x + 40, sh.y + 40, d.t});
	d.ui.touch({TouchType::Down, 1, 600, 400, d.t + 0.01});
	d.ui.touch({TouchType::Up, 1, 600, 400, d.t + 0.02});
	d.ui.touch({TouchType::Up, 0, sh.x + 40, sh.y + 40, d.t + 0.05});
	d.ui.update(d.st, d.t + 0.05);
	EXPECT(d.ui.take_intents().empty());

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
	EXPECT(format_clip_target(10.5) == "10.5 s");
	EXPECT(format_clip_target(10) == "10 s");
	EXPECT(format_clip_target(9.96) == "10 s");
	EXPECT(format_clock(3723) == "1:02:03");
	NEAR(focus_to_slider(1.4f), 0.46, 0.005);  // the mock-up's knob
	NEAR(focus_to_slider(slider_to_focus(0.3f)), 0.3, 1e-4);
	EXPECT(std::isinf(slider_to_focus(1.0f)));
}

// The meter's labels (SCREEN + its distance, FAR / NEAR, the scene ends'
// distances, TOO NEAR / TOO DEEP) never sit on each other, with the SCREEN
// tick anywhere on the bar, its ends included, on every surface.
static void test_meter_screen_label()
{
	auto meter_texts = [](Ui &ui) {
		std::vector<Ui::TextItem> v;
		for (auto &t : ui.layout_texts())
			if (t.owner == -1 && t.rect.x < 0.3f * ui.picture_rect().w) v.push_back(t);
		return v;
	};
	auto find = [](const std::vector<Ui::TextItem> &v, const std::string &s, Rect *r) {
		for (auto &t : v)
			if (t.text == s) {
				if (r) *r = t.rect;
				return true;
			}
		return false;
	};
	// The distance sits on SCREEN's row, right of it, in the same line box.
	{
		Driver d(scene("Main"));
		auto v = meter_texts(d.ui);
		Rect sc{}, dist{};
		EXPECT(find(v, "SCREEN", &sc) && find(v, "1.5 m", &dist));
		NEAR(dist.y, sc.y, 0.01);
		NEAR(dist.h, sc.h, 0.01);
		EXPECT(dist.x > sc.x + sc.w);
		EXPECT(find(v, "45 cm", nullptr) && find(v, "> 5 m", nullptr));
		// No label: SCREEN alone, nothing beside it.
		d.st.meter.screen_label.clear();
		d.ui.update(d.st, d.t += 0.1);
		EXPECT(!find(meter_texts(d.ui), "1.5 m", nullptr));
	}
	// The extremes: SCREEN at the top (plane at infinity) and the bottom.
	{
		Driver top(scene("MeterScreenTop"));
		auto v = meter_texts(top.ui);
		Rect sc{}, inf{};
		EXPECT(find(v, "SCREEN", &sc));
		int infs = 0;
		for (auto &t : v)
			if (t.text == "\xE2\x88\x9E") {
				infs++;
				inf = t.rect;
			}
		EXPECT(infs == 1);  // the far end's "∞" gives way to SCREEN's
		NEAR(inf.y, sc.y, 0.01);
		EXPECT(!find(v, "FAR", nullptr));
		EXPECT(find(v, "1 m", nullptr) && find(v, "NEAR", nullptr));
		Driver bot(scene("MeterScreenBottom"));
		v = meter_texts(bot.ui);
		EXPECT(find(v, "SCREEN", &sc) && find(v, "12 cm", &inf));
		NEAR(inf.y, sc.y, 0.01);
		int n12 = 0;
		for (auto &t : v) n12 += t.text == "12 cm";
		EXPECT(n12 == 1);  // the near end's label gives way
		EXPECT(!find(v, "NEAR", nullptr));
		EXPECT(find(v, "> 5 m", nullptr) && find(v, "FAR", nullptr));
	}
	// Sweep the tick and both ends over the bar, with and without warnings
	// (one Ui per surface: the glyphs are rasterised once).
	bool clear = true;
	for (const Surface &sf : surfaces()) {
		Driver d(scene("Main"), sf.w, sf.h, sf.d);
		for (Warning w : {Warning::None, Warning::TooNear, Warning::TooDeep})
			for (float screen : {0.0f, 0.02f, 0.5f, 0.98f, 1.0f})
				for (float far : {0.0f, screen * 0.5f})
					for (float near : {1.0f, std::min(1.0f, screen + 0.03f)}) {
						State s = scene("Main");
						s.hint_visible = false;
						s.reticle.visible = false;
						s.warning.kind = w;
						s.meter.screen = screen;
						s.meter.scene_far = far;
						s.meter.scene_near = std::max(near, far);
						s.meter.screen_label = "> 15 m";
						s.meter.near_label = "< 6 cm";
						s.meter.far_label = "12 m";
						d.st = s;
						d.ui.settle();
						d.ui.update(d.st, d.t += 1.0);
						auto v = meter_texts(d.ui);
						if (!find(v, "> 15 m", nullptr)) {
							std::printf("  meter @ %dx%d screen %.2f: no SCREEN distance\n", sf.w, sf.h, screen);
							clear = false;
						}
						for (size_t i = 0; i < v.size(); i++)
							for (size_t j = i + 1; j < v.size(); j++)
								if (rects_overlap(v[i].rect, v[j].rect, 0.5f)) {
									std::printf("  meter @ %dx%d screen %.2f far %.2f near %.2f: \"%s\" on \"%s\"\n", sf.w,
									            sf.h, screen, far, near, v[i].text.c_str(), v[j].text.c_str());
									clear = false;
								}
					}
	}
	EXPECT(clear);
}

// ── Input robustness (review items 10-13) ──────────────────────────────────

static void test_input_robustness()
{
	Driver d(scene("Main"));
	Rect sh = rect_of(d.ui, kCtlShutter);
	float sx = sh.x + sh.w * 0.5f, sy = sh.y + sh.h * 0.5f;

	// Cancel (from any pointer id) ends the gesture: no intent.
	d.ui.touch({TouchType::Down, 0, sx, sy, d.t});
	d.ui.touch({TouchType::Cancel, 7, sx, sy, d.t + 0.02});
	d.ui.touch({TouchType::Up, 0, sx, sy, d.t + 0.04});
	d.ui.update(d.st, d.t + 0.05);
	EXPECT(d.ui.take_intents().empty());
	d.t += 1;

	// An Up from a pointer that is not tracked is ignored; the tracked Up fires.
	d.ui.touch({TouchType::Down, 3, sx, sy, d.t});
	d.ui.touch({TouchType::Up, 4, sx, sy, d.t + 0.02});
	d.ui.update(d.st, d.t + 0.03);
	EXPECT(d.ui.take_intents().empty());
	d.ui.touch({TouchType::Up, 3, sx, sy, d.t + 0.04});
	d.ui.update(d.st, d.t + 0.05);
	auto i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Shutter);
	d.t += 1;

	// A lost Up (pointer 0 goes down again): the stale gesture is dropped and
	// the fresh Down is honoured.
	d.ui.touch({TouchType::Down, 0, 300, 300, d.t});  // picture, never lifted
	d.ui.touch({TouchType::Down, 0, sx, sy, d.t + 0.1});
	d.ui.touch({TouchType::Up, 0, sx, sy, d.t + 0.15});
	d.ui.update(d.st, d.t + 0.15);
	i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Shutter);
	d.t += 1;

	// A different pointer after the tracked one went silent for > 2 s: stale.
	d.ui.touch({TouchType::Down, 0, 300, 300, d.t});
	d.ui.update(d.st, d.t);
	d.t += 3;
	d.ui.touch({TouchType::Down, 1, sx, sy, d.t});
	d.ui.touch({TouchType::Up, 1, sx, sy, d.t + 0.05});
	d.ui.update(d.st, d.t + 0.05);
	i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::Shutter);
	d.t += 1;

	// reset_input() (host pause / resize) drops a gesture in progress.
	d.ui.touch({TouchType::Down, 0, sx, sy, d.t});
	d.ui.update(d.st, d.t);
	d.ui.reset_input();
	d.ui.touch({TouchType::Up, 0, sx, sy, d.t + 0.05});
	d.ui.update(d.st, d.t + 0.05);
	EXPECT(d.ui.take_intents().empty());
	d.t += 1;

	// set_viewport (rotation) drops it too.
	d.ui.touch({TouchType::Down, 0, sx, sy, d.t});
	d.ui.update(d.st, d.t);
	d.ui.set_viewport(1280, 720, 1);
	d.ui.update(d.st, d.t + 0.01);
	d.ui.touch({TouchType::Up, 0, sx, sy, d.t + 0.05});
	d.ui.update(d.st, d.t + 0.05);
	EXPECT(d.ui.take_intents().empty());
	d.ui.set_viewport(1280, 800, 1);
	d.ui.update(d.st, d.t + 0.06);
	d.t += 1;

	// Pinch on the picture: the second finger cancels the pending tap.
	d.ui.touch({TouchType::Down, 0, 400, 400, d.t});
	d.ui.touch({TouchType::Down, 1, 600, 400, d.t + 0.02});
	d.ui.touch({TouchType::Up, 1, 600, 400, d.t + 0.10});
	d.ui.touch({TouchType::Up, 0, 400, 400, d.t + 0.12});
	d.ui.update(d.st, d.t + 0.12);
	EXPECT(d.ui.take_intents().empty());
	d.t += 1;

	// The clock going backwards between two taps is not a double tap.
	auto a = d.tap(500, 400);
	d.t -= 5.0;  // host clock regressed
	auto b = d.tap(500, 400);
	EXPECT(a.size() == 1 && a[0].kind == IntentKind::TapPicture);
	EXPECT(b.size() == 1 && b[0].kind == IntentKind::TapPicture);
	d.t += 10;

	// A gesture silent for 30 s is dropped by update() itself.
	d.ui.touch({TouchType::Down, 0, sx, sy, d.t});
	d.ui.update(d.st, d.t);
	d.ui.update(d.st, d.t + 31);
	d.ui.touch({TouchType::Up, 0, sx, sy, d.t + 31.1});
	d.ui.update(d.st, d.t + 31.1);
	EXPECT(d.ui.take_intents().empty());
}

static void test_slider_cancel()
{
	// ACTION_CANCEL mid-drag: Phase::Cancel with the value from before the
	// drag, plus the focus mode the drag had switched from.
	Driver p(scene("Pro"));
	Rect fs = rect_of(p.ui, kCtlFocusSlider);
	float y = fs.y + fs.h * 0.5f;
	p.ui.touch({TouchType::Down, 0, fs.x + 30, y, p.t});
	p.ui.touch({TouchType::Move, 0, fs.x + fs.w - 30, y, p.t + 0.05});
	p.ui.touch({TouchType::Cancel, 0, fs.x + fs.w - 30, y, p.t + 0.1});
	p.ui.update(p.st, p.t + 0.1);
	auto i = p.ui.take_intents();
	EXPECT(i.size() >= 5);
	if (i.size() >= 5) {
		const Intent &c = i[i.size() - 2], &m = i.back();
		EXPECT(c.kind == IntentKind::SetFocusDistance && c.phase == Phase::Cancel);
		NEAR(c.value, 1.4, 1e-5);
		EXPECT(m.kind == IntentKind::SetFocusMode && m.value == (float)FocusMode::Linked);
		bool no_end = true;
		for (const Intent &x : i)
			if (x.phase == Phase::End) no_end = false;
		EXPECT(no_end);
	}
	// reset_input() mid-drag: the same Cancel.
	Driver v(scene("Review"));
	Rect b = rect_of(v.ui, kCtlBlurSlider);
	v.ui.touch({TouchType::Down, 0, b.x + b.w * 0.8f, b.y + b.h * 0.5f, v.t});
	v.ui.update(v.st, v.t);
	v.ui.take_intents();
	v.ui.reset_input();
	i = v.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetBlur && i[0].phase == Phase::Cancel);
	if (!i.empty()) NEAR(i[0].value, 0.38, 1e-5);
}

static void test_scroll_panel()
{
	// 800x480 @1.5 (533x320 dp): the pro panel's content scrolls under a fixed header.
	State st = scene("Pro");
	Driver d(st, 800, 480, 1.5f);
	Rect close0 = rect_of(d.ui, kCtlProClose);
	Rect guide;
	bool guide_vis = d.ui.control_rect(kCtlDepthGuide, &guide);
	EXPECT(!guide_vis || guide.y + guide.h > 480 - 30);  // not reachable before scrolling
	Rect seg = rect_of(d.ui, kCtlPlaneHold);
	// drag up on a segment (a button inside the scroll view): scrolls, no press
	float x = seg.x + seg.w * 0.5f, y = seg.y + seg.h * 0.5f;
	d.ui.touch({TouchType::Down, 0, x, y, d.t});
	for (int k = 1; k <= 10; k++) d.ui.touch({TouchType::Move, 0, x, y - 40.0f * k, d.t + 0.01 * k});
	d.ui.touch({TouchType::Up, 0, x, y - 400, d.t + 0.12});
	d.ui.update(d.st, d.t + 0.12);
	EXPECT(d.ui.take_intents().empty());
	d.ui.update(d.st, d.t + 0.2);
	d.t += 1;
	Rect close1 = rect_of(d.ui, kCtlProClose);
	NEAR(close1.y, close0.y, 0.01);  // the header does not scroll
	EXPECT(d.ui.control_rect(kCtlDepthGuide, &guide));
	auto i = d.tap_ctl(kCtlDepthGuide);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetDepthGuide);
}

static void test_capture_sizes()
{
	// Hidden unless the camera offers both sizes (the Pro scene sets none).
	Driver p(scene("Pro"));
	Rect r;
	EXPECT(!p.ui.control_rect(kCtlPhotoFull, &r) && !p.ui.control_rect(kCtlVideoSmooth, &r));
	// The tablet's rear pair: two two-segment sections, the chosen size in the header.
	State st = scene("ProSizes");
	Driver d(st, 1280, 800, 1.0f);
	EXPECT(d.ui.control_rect(kCtlPhotoFull, &r) && d.ui.control_rect(kCtlPhotoFast, &r));
	EXPECT(d.ui.control_rect(kCtlVideoFull, &r) && d.ui.control_rect(kCtlVideoSmooth, &r));
	auto has_text = [&](const std::string &t) {
		for (const auto &ti : d.ui.layout_texts())
			if (ti.text == t) return true;
		return false;
	};
	EXPECT(has_text("PHOTO SIZE") && has_text("VIDEO SIZE"));
	EXPECT(has_text("1920 \xC3\x97 1440"));  // Fast photo, Full video: the stream's size
	EXPECT(has_text("Viewfinder resolution, saved at once"));
	EXPECT(has_text("Most detail"));
	// Taps (scrolling first when the panel is too short).
	auto i = d.tap_ctl(kCtlPhotoFull);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetPhotoSize && i[0].value == (float)PhotoSize::Full);
	i = d.tap_ctl(kCtlVideoSmooth);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetVideoSize && i[0].value == (float)VideoSize::Smooth);
	// Full photo chosen: its size and caption.
	d.st.pro.photo_size = PhotoSize::Full;
	d.ui.update(d.st, d.t);
	EXPECT(has_text("4096 \xC3\x97 3072"));
	EXPECT(has_text("Full resolution, takes a few seconds"));
	// One size missing hides that section only.
	d.st.pro.video_smooth_w = 0;
	d.ui.update(d.st, d.t);
	EXPECT(!d.ui.control_rect(kCtlVideoSmooth, &r) && d.ui.control_rect(kCtlPhotoFull, &r));
}

static void test_picture_shape()
{
	auto has_text = [](Ui &ui, const std::string &t) {
		for (const auto &ti : ui.layout_texts())
			if (ti.text == t) return true;
		return false;
	};
	// No label: no button, and the approved rail is untouched.
	Driver m(scene("Main"));
	Rect r;
	EXPECT(!m.ui.control_rect(kCtlShape, &r));
	// With the button the mock-up's group stays where it was (the tablet has the room).
	Driver w(scene("MainWhole"));
	EXPECT(w.ui.control_rect(kCtlShape, &r));
	EXPECT(r.w >= 44 && r.h >= 44);
	for (int id : {kCtlPro, kCtlModePhoto, kCtlModeVideo, kCtlShutter, kCtlFlip, kCtlThumbnail}) {
		Rect a = rect_of(m.ui, id), b = rect_of(w.ui, id);
		NEAR(a.x, b.x, 0.5);
		NEAR(a.y, b.y, 0.5);
	}
	// In the rail, between the pro button and the mode switch.
	Rect pro = rect_of(w.ui, kCtlPro), ph = rect_of(w.ui, kCtlModePhoto);
	EXPECT(r.x >= 1280 - 132 && r.y >= pro.y + pro.h && r.y + r.h <= ph.y);
	EXPECT(has_text(w.ui, "4:3"));
	// A tap asks for the other shape.
	auto i = w.tap_ctl(kCtlShape);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetPictureShape && i[0].value == 1.0f);
	Driver f(scene("MainFill"));
	EXPECT(has_text(f.ui, "16:10"));
	i = f.tap_ctl(kCtlShape);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetPictureShape && i[0].value == 0.0f);

	// Framed: everything outside the frame is opaque, nothing inside it is covered by the mat.
	{
		const DrawList &dl = w.ui.update(w.st, w.t);
		const float fx0 = w.st.frame_x * 1280, fx1 = (w.st.frame_x + w.st.frame_w) * 1280;
		NEAR(fx1, 1280 - 132, 0.01);     // against the rail
		NEAR(fx1 - fx0, 800.0 * 4 / 3, 0.01);
		auto covered = [&](float x, float y) {
			for (const Prim &p : dl.prims)
				if ((PrimKind)(int)p.params[1] == PrimKind::RRect && p.fill[3] >= 0.999f && p.params[2] >= 0.999f &&
				    p.fill[0] == 0 && p.fill[1] == 0 && p.fill[2] == 0 && x >= p.shape[0] && x < p.shape[2] &&
				    y >= p.shape[1] && y < p.shape[3])
					return true;
			return false;
		};
		EXPECT(covered(2, 400) && covered(fx0 - 1, 5) && covered(fx0 - 1, 795));   // the left strip
		EXPECT(covered(fx1 + 1, 400) && covered(1279, 2) && covered(1279, 798));    // under the rail
		EXPECT(!covered(fx0 + 1, 400) && !covered(fx1 - 1, 400) && !covered(640, 1) && !covered(640, 799));
		// The filling picture has no mat at all.
		const DrawList &df = f.ui.update(f.st, f.t);
		bool any = false;
		for (const Prim &p : df.prims)
			if ((PrimKind)(int)p.params[1] == PrimKind::RRect && p.fill[3] >= 0.999f && p.fill[0] == 0 &&
			    p.fill[1] == 0 && p.fill[2] == 0 && p.quad[2] - p.quad[0] > 40 && p.quad[3] - p.quad[1] > 400)
				any = true;
		EXPECT(!any);
	}
	// Video mode and recording: no shape button to tap (a clip always fills the screen).
	{
		State s = scene("MainWhole");
		s.mode = Mode::Video;
		Driver v(s);
		EXPECT(!v.ui.control_rect(kCtlShape, &r));
		State rs = scene("Recording");
		rs.shape_label = "16:10";
		Driver rc(rs);
		EXPECT(!rc.ui.control_rect(kCtlShape, &r));
	}
	// A short rail (phone landscape, portrait): the button is there, 44 dp, apart from its neighbours
	// (overlaps are asserted for every scene in the layout grid).
	for (const Surface &sf : {Surface{2400, 1080, 2.625f}, Surface{1080, 2400, 2.625f}, Surface{800, 480, 1.5f}}) {
		Driver d(scene("MainWhole"), sf.w, sf.h, sf.d);
		EXPECT(d.ui.control_rect(kCtlShape, &r));
		EXPECT(r.w >= 44 * sf.d - 0.01f && r.h >= 44 * sf.d - 0.01f);
	}
}

static int stage_of(Ui &ui)
{
	// pro button in the rail? thumbnail in the rail? (rail = right 132 dp / bottom 132 dp)
	(void)ui;
	return 0;
}

static void test_compact_rail()
{
	// Phone landscape 2400x1080 @2.625 (914x411 dp): the rail compacts, the
	// controls keep >= 44 dp and do not overlap (asserted for every scene in
	// test_targets_grid); here: the group still sits in the rail, in order.
	(void)stage_of;
	Driver d(scene("Main"), 2400, 1080, 2.625f);
	Rect pro = rect_of(d.ui, kCtlPro), ph = rect_of(d.ui, kCtlModePhoto), shu = rect_of(d.ui, kCtlShutter),
	     fl = rect_of(d.ui, kCtlFlip), th = rect_of(d.ui, kCtlThumbnail);
	EXPECT(pro.y + pro.h <= ph.y + 0.5f);
	EXPECT(ph.y + ph.h <= shu.y + 0.5f);
	EXPECT(shu.y + shu.h <= fl.y + 0.5f);
	EXPECT(fl.y + fl.h <= th.y + 0.5f);
	float rail_x = 2400 - 132 * 2.625f;
	EXPECT(shu.x >= rail_x - 0.5f);
	// 800x480 @1.5 (533x320 dp): pro and thumbnail leave the rail for the picture.
	Driver s(scene("Main"), 800, 480, 1.5f);
	Rect p2 = rect_of(s.ui, kCtlPro), t2 = rect_of(s.ui, kCtlThumbnail), s2 = rect_of(s.ui, kCtlShutter);
	float rail2 = 800 - 132 * 1.5f;
	EXPECT(p2.x + p2.w <= rail2 + 0.5f);
	EXPECT(t2.x + t2.w <= rail2 + 0.5f);
	EXPECT(s2.x >= rail2 - 0.5f);
}

static void test_portrait()
{
	// 1080x2400 @2.625 (411x914 dp): the rail is along the bottom edge, the
	// meter on the left, the picture above the rail.
	Driver d(scene("Main"), 1080, 2400, 2.625f);
	float rail_top = 2400 - 132 * 2.625f;
	for (int id : {kCtlShutter, kCtlModePhoto, kCtlModeVideo, kCtlFlip}) {
		Rect r = rect_of(d.ui, id);
		EXPECT(r.y >= rail_top - 0.5f);
	}
	Rect pic = d.ui.picture_rect();
	NEAR(pic.h, rail_top, 0.5);
	NEAR(pic.w, 1080, 0.5);
	Rect a = rect_of(d.ui, kCtlModePhoto), b = rect_of(d.ui, kCtlShutter), c = rect_of(d.ui, kCtlFlip);
	EXPECT(a.x < b.x && b.x < c.x);  // left to right
	auto texts = d.ui.layout_texts();
	bool meter_left = false;
	for (auto &t : texts)
		if (t.text == "SCREEN") meter_left = t.rect.x < 0.2f * 1080;
	EXPECT(meter_left);
	// a tap on the picture is normalised to the area above the rail
	auto i = d.tap(540, rail_top * 0.5f);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::TapPicture);
	if (!i.empty()) NEAR(i[0].y, 0.5, 0.01);
}

static void test_notice()
{
	// The host's notice ("Recording stopped: ...") shows in the hint pill, over any other hint.
	State s = scene("Main");
	s.notice = "Recording stopped: the camera restarted";
	Driver d(s);
	bool found = false;
	for (auto &t : d.ui.layout_texts())
		if (t.text == s.notice) found = true;
	EXPECT(found);
	d.st.notice.clear();
	d.ui.settle();
	d.ui.update(d.st, d.t += 1.0);
	found = false;
	for (auto &t : d.ui.layout_texts())
		if (t.text.rfind("Recording stopped", 0) == 0) found = true;
	EXPECT(!found);
}

static void test_warning_placement()
{
	// The card never covers the chips, the meter or the reticle when a free
	// spot exists, and swallows taps only within its own bounds.
	for (const Surface &sf : surfaces()) {
		Driver d(scene("DepthHint"), sf.w, sf.h, sf.d);
		Rect act = rect_of(d.ui, kCtlWarningAction);
		auto texts = d.ui.layout_texts();
		Rect card = act;
		bool found = false;
		for (auto &t : texts)
			if (t.text.rfind("Too close", 0) == 0) {
				card = t.rect;
				found = true;
			}
		EXPECT(found);
		bool clear = true;
		for (auto &t : texts)
			if ((t.text == "SCREEN" || t.text == "TOO NEAR" || t.text == "Rear camera" || t.text.find("30 cm") == 0) &&
			    rects_overlap(t.rect, card, 0.5f)) {
				std::printf("  DepthHint @ %dx%d d%.3g: card over \"%s\"\n", sf.w, sf.h, sf.d, t.text.c_str());
				clear = false;
			}
		EXPECT(clear);
	}
	// A tap on the picture right next to the card (outside it) is a picture tap.
	Driver d(scene("DepthHint"));
	Rect act = rect_of(d.ui, kCtlWarningAction);
	auto i = d.tap(act.x + act.w * 0.5f, act.y + act.h + 40);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::TapPicture);
}

static void test_ellipsis_and_fonts()
{
	Text t;
	TextStyle st{12, 500, 0, tok::ink};
	std::string longs = "R\xC3\xBC" "ckw\xC3\xA4rtige Kamera mit einem au\xC3\x9F" "ergew\xC3\xB6hnlich langen Namen";
	std::string cut = t.ellipsize(longs, st, 120);
	EXPECT(t.measure(cut, st) <= 120.01f);
	EXPECT(cut.size() >= 3 && cut.compare(cut.size() - 3, 3, "\xE2\x80\xA6") == 0);
	EXPECT(t.ellipsize("Rear camera", st, 200) == "Rear camera");
	EXPECT(t.ellipsize(longs, st, 2).empty());
	// a cut never splits a UTF-8 sequence
	for (float w = 10; w < 260; w += 3.7f) {
		std::string c = t.ellipsize(longs, st, w);
		bool valid = true;
		for (uint32_t cp : utf8_decode(c))
			if (cp == 0xFFFD) valid = false;
		EXPECT(valid);
	}
	// Latin Extended, Greek, Cyrillic, Vietnamese are in the bundled fonts;
	// CJK is not and shapes to the fallback mark, never a box glyph.
	std::vector<Text::Placed> run;
	for (const char *s : {"\xC5\x81\xC3\xB3" "d\xC5\xBA \xC8\x98", "\xCE\xA0\xCE\xAF\xCF\x83\xCF\x89",
	                      "\xD0\x97\xD0\xB0\xD0\xB4\xD0\xBD\xD1\x8F\xD1\x8F", "Ti\xE1\xBA\xBFng Vi\xE1\xBB\x87t"}) {
		t.shape(s, st, &run);
		bool all = true;
		for (auto &g : run)
			if (g.glyph == Text::kGlyphMissing || g.glyph == 0) all = false;
		EXPECT(all);
	}
	t.shape("\xE7\x9B\xB8\xE6\x9C\xBA", st, &run);
	EXPECT(run.size() == 3 && run[0].glyph == Text::kGlyphMissing && run[1].glyph == Text::kGlyphMissing);
	// Long and translated strings never run under the rail or the 2D button
	// (asserted for every surface by test_paint_grid); spot check here.
	Driver d(scene("LongStrings"));
	for (auto &x : d.ui.layout_texts()) EXPECT(x.rect.x + x.rect.w <= 1148 + 0.5f || x.owner > 0);
	Driver r(scene("ReviewLongStrings"));
	Rect b2d = rect_of(r.ui, kCtlToggle2D);
	for (auto &x : r.ui.layout_texts())
		if (x.rect.y < 72) EXPECT(x.owner == kCtlToggle2D || x.rect.x + x.rect.w <= b2d.x + 0.5f);
}

// Host-supplied camera card text, the WaitingForPermission card, and a card
// with no button (nothing the user can do).
static void test_camera_card_overrides()
{
	State s = scene("CameraPaused");
	s.camera_status = CameraStatus::WaitingForPermission;
	Driver a(s);
	EXPECT(has(a.tap_ctl(kCtlCameraCardAction), IntentKind::CameraCardAction));
	Rect def = rect_of(a.ui, kCtlCameraCardAction);

	s.camera_status = CameraStatus::Unavailable;
	s.camera_message = "Camera sharing was stopped.";
	s.camera_action = "Start camera and keep it running";  // longer label: wider button
	Driver b(s);
	Rect wide = rect_of(b.ui, kCtlCameraCardAction);
	EXPECT(wide.w > def.w);
	EXPECT(wide.w >= 44 && wide.h >= 44);
	EXPECT(has(b.tap_ctl(kCtlCameraCardAction), IntentKind::CameraCardAction));

	// Starting / switching: no card at all (three dots instead), so no action to tap.
	State busy = scene("CameraPaused");
	busy.camera_busy = true;
	Driver d(busy);
	Rect gone;
	EXPECT(!d.ui.control_rect(kCtlCameraCardAction, &gone));

	s.camera_message = "This device has no 3D camera source.";
	s.camera_action.clear();
	s.camera_action_hidden = true;
	Driver c(s);
	Rect none;
	EXPECT(!c.ui.control_rect(kCtlCameraCardAction, &none));
	// The card still swallows taps on its body; the picture behind gets none.
	const Rect pic = c.ui.picture_rect();
	auto i = c.tap(pic.x + pic.w * 0.5f, pic.y + pic.h * 0.5f);
	EXPECT(i.empty());
}

// An UNCALIBRATED focus: no distance in the header, the slider's ends read
// Near / Far, the slider still works.
static void test_focus_relative()
{
	State s = scene("Pro");
	Driver a(s);
	bool cm = false, inf = false;
	for (auto &t : a.ui.layout_texts()) {
		cm = cm || t.text == "11 cm";
		inf = inf || t.text == "\xE2\x88\x9E";
	}
	EXPECT(cm && inf);
	s.pro.focus_relative = true;
	Driver b(s);
	bool nearl = false, farl = false, dist = false;
	for (auto &t : b.ui.layout_texts()) {
		nearl = nearl || t.text == "Near";
		farl = farl || t.text == "Far";
		dist = dist || t.text == "1.4 m" || t.text == "11 cm";
	}
	EXPECT(nearl && farl && !dist);
	Rect sl;
	EXPECT(b.ui.control_rect(kCtlFocusSlider, &sl));
}

// The app's Review stage: arrows, swipes, play / pause, the delete card, the
// hidden player button, the dimmed Post button.
static void test_review_stage()
{
	Driver d(scene("ReviewStill"));
	auto i = d.tap_ctl(kCtlReviewNext);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::ReviewNext && i[0].value == 0);
	i = d.tap_ctl(kCtlReviewPrev);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::ReviewPrev);
	// Swipes on the picture: right to left = the older capture.
	Rect pic = d.ui.picture_rect();
	float cy = pic.y + pic.h * 0.5f;
	d.ui.touch({TouchType::Down, 0, 800, cy, d.t});
	d.ui.touch({TouchType::Move, 0, 600, cy + 10, d.t + 0.1});
	d.ui.touch({TouchType::Up, 0, 500, cy + 12, d.t + 0.2});
	d.ui.update(d.st, d.t + 0.2);
	i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::ReviewNext && i[0].value == 1);
	d.t += 1;
	d.ui.touch({TouchType::Down, 0, 400, cy, d.t});
	d.ui.touch({TouchType::Up, 0, 700, cy, d.t + 0.2});
	d.ui.update(d.st, d.t + 0.2);
	i = d.ui.take_intents();
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::ReviewPrev);
	d.t += 1;
	// Too short, or mostly vertical: not a swipe (and not a tap either).
	d.ui.touch({TouchType::Down, 0, 600, cy, d.t});
	d.ui.touch({TouchType::Up, 0, 560, cy, d.t + 0.1});
	d.ui.touch({TouchType::Down, 0, 600, cy - 100, d.t + 0.5});
	d.ui.touch({TouchType::Up, 0, 520, cy + 100, d.t + 0.6});
	d.ui.update(d.st, d.t + 0.6);
	EXPECT(d.ui.take_intents().empty());
	d.t += 1;
	// No older capture: a swipe to it does nothing; the arrow is not there.
	State last = scene("ReviewStill");
	last.review.has_next = false;
	Driver e(last);
	Rect dummy;
	EXPECT(!e.ui.control_rect(kCtlReviewNext, &dummy));
	e.ui.touch({TouchType::Down, 0, 800, cy, e.t});
	e.ui.touch({TouchType::Up, 0, 500, cy, e.t + 0.2});
	e.ui.update(e.st, e.t + 0.2);
	EXPECT(e.ui.take_intents().empty());
	// "Post to Gallery" answers (dimmed on a clip, where the host says video posting is coming).
	i = d.tap_ctl(kCtlPostToGallery);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::PostToGallery);
	EXPECT(d.ui.control_rect(kCtlOpenInPlayer, &dummy));
	// No player: the button is gone and Post takes its room.
	Driver n(scene("ReviewNotice"));
	EXPECT(!n.ui.control_rect(kCtlOpenInPlayer, &dummy));
	auto texts = n.ui.layout_texts();
	bool notice = false, adjusted = false;
	for (auto &t : texts) {
		if (t.text == "The gallery is busy. Try again in 2 min.") notice = true;
		if (t.text == "Adjusted") adjusted = true;  // no calibration: no distance
	}
	EXPECT(notice && adjusted);
	// A post running: the same button, same size, reads its progress; a tap (cancel) is PostToGallery.
	{
		Driver q(scene("ReviewPosting"));
		Driver idle(scene("ReviewNotice"));
		Rect qb = rect_of(q.ui, kCtlPostToGallery);
		bool progress = false;
		for (auto &t : q.ui.layout_texts())
			if (t.text == "Uploading\xE2\x80\xA6 42 %") progress = true;
		EXPECT(progress);
		Rect ib = rect_of(idle.ui, kCtlPostToGallery);
		EXPECT(qb.w >= ib.w - 0.5f && qb.y == ib.y);
		auto qi = q.tap_ctl(kCtlPostToGallery);
		EXPECT(qi.size() == 1 && qi[0].kind == IntentKind::PostToGallery);
	}
	// Clips: play / pause beside the scrubber.
	Driver c(scene("ReviewClip"));
	i = c.tap_ctl(kCtlPlayPause);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::PlayPause);
	Rect pp = rect_of(c.ui, kCtlPlayPause), sc = rect_of(c.ui, kCtlScrubSlider);
	EXPECT(pp.x + pp.w <= sc.x + 0.5f);
	// The delete card is modal: only its buttons answer.
	Driver x(scene("ReviewDelete"));
	EXPECT(!x.ui.control_rect(kCtlReviewNext, &dummy));
	auto back = x.tap(40, 36);  // the Back button under the dim layer
	EXPECT(back.empty());
	auto pic_tap = x.tap(200, 400);
	EXPECT(pic_tap.empty());
	i = x.tap_ctl(kCtlDeleteCancel);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::CancelDelete);
	i = x.tap_ctl(kCtlDeleteConfirm);
	EXPECT(i.size() == 1 && i[0].kind == IntentKind::ConfirmDelete);
	Rect cc = rect_of(x.ui, kCtlDeleteCancel), cd = rect_of(x.ui, kCtlDeleteConfirm);
	EXPECT(cc.x + cc.w <= cd.x + 0.5f);  // Cancel left, Delete right
	// The mock-up's Review is untouched by the stage's additions (defaults).
	Driver m(scene("Review"));
	Rect op = rect_of(m.ui, kCtlOpenInPlayer);
	NEAR(op.x, 901.02, 0.6);
	EXPECT(!m.ui.control_rect(kCtlReviewPrev, &dummy) && !m.ui.control_rect(kCtlPlayPause, &dummy));
}

static void test_portrait_screens()
{
	// docs/UI.md "Phone": 1080x2400 @2.625 (411x914 dp), every screen.
	const int W = 1080, H = 2400;
	const float D = 2.625f;
	const float rail_top = H - 132 * D;
	// Recording: stop, photo-while-recording and pause in the bottom rail, left to
	// right; the timer pill inside the picture; mode switch, flip and thumbnail gone.
	{
		Driver d(scene("Recording"), W, H, D);
		Rect pwr = rect_of(d.ui, kCtlPhotoWhileRec), stop = rect_of(d.ui, kCtlShutter),
		     pause = rect_of(d.ui, kCtlPause);
		for (const Rect &r : {pwr, stop, pause}) {
			EXPECT(r.w >= 44 * D - 0.5f && r.h >= 44 * D - 0.5f);
			EXPECT(r.y >= rail_top - 0.5f && r.y + r.h <= H + 0.5f);
		}
		EXPECT(pwr.x < stop.x && stop.x < pause.x);
		EXPECT(rect_of(d.ui, kCtlFlip).w == 0 && rect_of(d.ui, kCtlModeVideo).w == 0);
		bool timer = false;
		for (auto &t : d.ui.layout_texts())
			if (t.text.find(':') != std::string::npos && t.text.size() <= 8 && t.rect.y < rail_top &&
			    t.rect.x > W * 0.25f && t.rect.x + t.rect.w < W * 0.75f)
				timer = true;  // "00:12" near the top centre, above the rail
		EXPECT(timer);
	}
	// Pro: the panel sits above the rail and never covers it; its controls are
	// reachable and >= 44 dp; the rail's shutter stays where it was.
	{
		Driver closed(scene("Main"), W, H, D);
		Driver d(scene("Pro"), W, H, D);
		Rect close = rect_of(d.ui, kCtlProClose), grid = rect_of(d.ui, kCtlGrid);
		EXPECT(close.w >= 44 * D - 0.5f && close.y + close.h <= rail_top + 0.5f);
		EXPECT(grid.w > 0 && grid.y + grid.h <= rail_top + 0.5f);
		Rect sh = rect_of(d.ui, kCtlShutter), sh0 = rect_of(closed.ui, kCtlShutter);
		NEAR(sh.x, sh0.x, 0.5);
		NEAR(sh.y, sh0.y, 0.5);
		EXPECT(d.ui.hit_test(sh.x + sh.w * 0.5f, sh.y + sh.h * 0.5f) == kCtlShutter);
		auto i = d.tap_ctl(kCtlGrid);
		EXPECT(i.size() == 1 && i[0].kind == IntentKind::SetGrid);
	}
	// Review: top bar at the top, the two actions inside the screen at the
	// bottom, Post to Gallery to the right of Open in Player, all >= 44 dp.
	{
		Driver d(scene("Review"), W, H, D);
		Rect back = rect_of(d.ui, kCtlBack), del = rect_of(d.ui, kCtlDelete);
		Rect open = rect_of(d.ui, kCtlOpenInPlayer), post = rect_of(d.ui, kCtlPostToGallery);
		EXPECT(back.y < 72 * D && del.y < 72 * D);
		EXPECT(back.x < del.x);
		for (const Rect &r : {back, del, open, post}) {
			EXPECT(r.w >= 44 * D - 0.5f && r.h >= 44 * D - 0.5f);
			EXPECT(r.x >= -0.5f && r.y >= -0.5f && r.x + r.w <= W + 0.5f && r.y + r.h <= H + 0.5f);
		}
		EXPECT(open.y > H * 0.6f && post.y > H * 0.6f);
		EXPECT(open.x < post.x || open.y < post.y);
		auto i = d.tap_ctl(kCtlPostToGallery);
		EXPECT(i.size() == 1 && i[0].kind == IntentKind::PostToGallery);
	}
}

static void test_phone_physical_size()
{
	// The phone's portrait tile at the app's scale (576x1280 dp) draws every
	// piece at the dp sizes of the approved landscape: shutter 84, rail 132,
	// meter (FAR to NEAR) as on 1280x800, chips the same height.
	const float D = 1800.0f / 1280.0f;
	Driver land(scene("Main"));
	Driver port(scene("Main"), 810, 1800, D);
	Rect s0 = rect_of(land.ui, kCtlShutter), s1 = rect_of(port.ui, kCtlShutter);
	NEAR(s1.w / D, 84, 0.5);
	NEAR(s1.w / D, s0.w, 0.5);
	Rect pic = port.ui.picture_rect();
	NEAR((1800 - pic.h) / D, 132, 0.5);  // the bottom rail, 132 dp tall
	auto span = [](Ui &ui, float d, float *chip_h) {
		float far_y = 0, near_y = 0;
		*chip_h = 0;
		for (auto &t : ui.layout_texts()) {
			if (t.text == "FAR") far_y = t.rect.y;
			if (t.text == "NEAR") near_y = t.rect.y;
			if (t.text == "Rear camera") *chip_h = t.rect.h / d;
		}
		return (near_y - far_y) / d;
	};
	float ch0, ch1;
	const float m0 = span(land.ui, 1.0f, &ch0), m1 = span(port.ui, D, &ch1);
	EXPECT(m0 > 400);
	NEAR(m1, m0, 1.0);
	EXPECT(ch0 > 0);
	NEAR(ch1, ch0, 1.0);  // line boxes snap to whole pixels (14.2 vs 15 dp at 1.41 px/dp)
}

static void test_no_flip()
{
	// A device with cameras of one facing: no flip button, landscape or portrait,
	// its spot is not a target, and the rest of the idle group (mode switch +
	// shutter) is centred between the pro button and the thumbnail again.
	struct Sf {
		int w, h;
		float d;
		bool pro_in_rail;  // stage 0-2: the centring is between pro and thumbnail
	};
	for (const Sf &sf : {Sf{1280, 800, 1.0f, true}, Sf{810, 1800, 1800.0f / 1280.0f, true},
	                     Sf{1080, 2400, 2.625f, false}, Sf{2400, 1080, 2.625f, false}}) {
		Driver with(scene("FrontCamera"), sf.w, sf.h, sf.d);
		Driver d(scene("FrontOnly"), sf.w, sf.h, sf.d);
		Rect fl = rect_of(with.ui, kCtlFlip);
		EXPECT(fl.w > 0);
		EXPECT(rect_of(d.ui, kCtlFlip).w == 0);
		EXPECT(d.ui.hit_test(fl.x + fl.w * 0.5f, fl.y + fl.h * 0.5f) != kCtlFlip);
		auto i = d.tap(fl.x + fl.w * 0.5f, fl.y + fl.h * 0.5f);
		for (auto &x : i) EXPECT(x.kind != IntentKind::Flip);
		if (!sf.pro_in_rail) continue;  // compact rails may relax a stage without the flip
		// The pro button and the thumbnail stay put.
		for (int id : {kCtlThumbnail, kCtlPro}) {
			Rect a = rect_of(with.ui, id), b = rect_of(d.ui, id);
			NEAR(a.x, b.x, 0.5);
			NEAR(a.y, b.y, 0.5);
		}
		// Centred along the rail: the space before the mode switch (after the pro
		// button) equals the space after the shutter (before the thumbnail).
		const bool portrait = sf.h > sf.w;
		Rect pro = rect_of(d.ui, kCtlPro), th = rect_of(d.ui, kCtlThumbnail);
		Rect ph = rect_of(d.ui, kCtlModePhoto), sh = rect_of(d.ui, kCtlShutter);
		const float seg_pad = 4 * sf.d;  // the switch's inset around its segments
		float before, after;
		if (portrait) {
			before = (ph.x - seg_pad) - (pro.x + pro.w);
			after = th.x - (sh.x + sh.w);
		} else {
			before = (ph.y - seg_pad) - (pro.y + pro.h);
			after = th.y - (sh.y + sh.h);
		}
		NEAR(before, after, 1.0);
		EXPECT(before > 0);
	}
}

// The shutter blink: one black quad over the whole surface and one white
// frame inside the picture's edge, UNDER every control (first in painter's
// order), layout and touch untouched; and the
// thumbnail's pop for a new capture.
static void test_shutter_blink()
{
	Driver d(scene("Main"));
	const size_t n0 = d.ui.update(d.st, d.t).prims.size();
	const Rect sh0 = rect_of(d.ui, kCtlShutter), th0 = rect_of(d.ui, kCtlThumbnail);
	d.st.shutter_veil = 0.5f;
	const DrawList &dl = d.ui.update(d.st, d.t);
	EXPECT(dl.prims.size() == n0 + 2); // the veil, and the white frame inside the picture's edge
	if (dl.prims.size() > 1) {
		// The frame: stroke only, white, at full strength from a half-closed veil, inside the picture.
		const Prim &f = dl.prims[1];
		const Rect pic = d.ui.picture_rect();
		EXPECT((uint32_t)f.params[1] == (uint32_t)PrimKind::RRect && f.params[0] >= 1.0f);
		EXPECT(f.fill[3] == 0 && f.stroke[0] > 0.99f && f.stroke[1] > 0.99f && f.stroke[2] > 0.99f);
		NEAR(f.stroke[3] * f.params[2], 1.0, 1e-3);
		EXPECT(f.shape[0] > pic.x && f.shape[1] > pic.y && f.shape[2] < pic.x + pic.w && f.shape[3] < pic.y + pic.h);
	}
	if (!dl.prims.empty()) {
		const Prim &v = dl.prims[0];
		EXPECT((uint32_t)v.params[1] == (uint32_t)PrimKind::RRect);
		EXPECT(v.quad[0] <= 0 && v.quad[1] <= 0 && v.quad[2] >= 1280 && v.quad[3] >= 800);
		EXPECT(v.fill[0] == 0 && v.fill[1] == 0 && v.fill[2] == 0);
		NEAR(v.fill[3] * v.params[2], 0.5, 1e-3);
	}
	// Nothing moved, and the controls still answer under the veil.
	const Rect sh1 = rect_of(d.ui, kCtlShutter), th1 = rect_of(d.ui, kCtlThumbnail);
	EXPECT(sh0.x == sh1.x && sh0.y == sh1.y && sh0.w == sh1.w && th0.x == th1.x && th0.y == th1.y);
	EXPECT(has(d.tap_ctl(kCtlShutter), IntentKind::Shutter));
	EXPECT(has(d.tap_ctl(kCtlFlip), IntentKind::Flip));
	d.st.shutter_veil = 0.0f;
	EXPECT(d.ui.update(d.st, d.t).prims.size() == n0);

	// The thumbnail's image as drawn (px width).
	auto thumb_w = [&](const DrawList &l) {
		for (const Prim &p : l.prims)
			if ((uint32_t)p.params[1] == (uint32_t)PrimKind::Image && p.image == kSlotThumbnail) return p.shape[2] - p.shape[0];
		return -1.0f;
	};
	const float w0 = thumb_w(d.ui.update(d.st, d.t));
	EXPECT(w0 > 0);
	d.st.thumbnail_serial++;  // a new capture
	const float w_pop = thumb_w(d.ui.update(d.st, d.t));
	EXPECT(w_pop > w0 * 1.08f);
	const Rect th2 = rect_of(d.ui, kCtlThumbnail);
	EXPECT(th2.x == th0.x && th2.w == th0.w);  // the touch target stays put
	d.t += 0.5;
	NEAR(thumb_w(d.ui.update(d.st, d.t)), w0, 1e-3);
	// The session's first thumbnail (whatever its serial) does not pop.
	State s2 = scene("Main");
	s2.thumbnail_serial = 7;
	Driver e(s2);
	e.t += 0.01;
	NEAR(thumb_w(e.ui.update(e.st, e.t)), w0, 1e-3);
}

static void test_no_recorder()
{
	// No recorder: no PHOTO / VIDEO switch; the shutter sits where the group's centre is.
	State s = scene("Main");
	s.can_record = false;
	s.can_flip = false;
	Driver d(s);
	Rect r;
	EXPECT(!d.ui.control_rect(kCtlModePhoto, &r));
	EXPECT(!d.ui.control_rect(kCtlModeVideo, &r));
	Rect sh = rect_of(d.ui, kCtlShutter), pro = rect_of(d.ui, kCtlPro), th = rect_of(d.ui, kCtlThumbnail);
	NEAR(sh.y + sh.h * 0.5f, (pro.y + pro.h + th.y) * 0.5f, 1.0);
	EXPECT(has(d.tap_ctl(kCtlShutter), IntentKind::Shutter));
	// The rows a host can leave out of the pro panel.
	d.st.pro.open = true;
	d.ui.settle();
	d.ui.update(d.st, d.t);
	EXPECT(d.ui.control_rect(kCtlExposureSlider, &r) && d.ui.control_rect(kCtlGrid, &r));
	d.st.pro.show_exposure = d.st.pro.show_keep_originals = false;
	d.ui.update(d.st, d.t);
	EXPECT(!d.ui.control_rect(kCtlExposureSlider, &r));
	EXPECT(!d.ui.control_rect(kCtlKeepOriginals, &r));
	EXPECT(d.ui.control_rect(kCtlGrid, &r) && d.ui.control_rect(kCtlDepthGuide, &r));
}

static void test_source_picker()
{
	State s = scene("Main");
	Rect r;
	{
		Driver d(s);  // the phone app: the name chip is not a button
		EXPECT(!d.ui.control_rect(kCtlSource, &r));
	}
	s.source.available = true;
	s.camera_name = "USB stereo camera";
	s.source.items = {{"Tracking camera", "Never opened", true}, {"USB stereo camera", "3840 x 2160", false},
	                  {"Webcam", "", false}};
	s.source.selected = 1;
	for (float density : {1.0f, 1.5f}) {
		Driver d(s, (int)(1280 * density), (int)(720 * density), density);
		EXPECT(has(d.tap_ctl(kCtlSource), IntentKind::SetSourceOpen));
		EXPECT(!d.ui.control_rect(kCtlSourceClose, &r));
		d.st.source.open = true;
		d.ui.settle();
		d.ui.update(d.st, d.t);
		// A blocked camera is listed and is not a control, wherever it is tapped.
		EXPECT(!d.ui.control_rect(kCtlSourceItem0, &r));
		bool listed = false;
		for (const Ui::TextItem &t : d.ui.layout_texts())
			if (t.text == "Tracking camera") {
				listed = true;
				for (const Intent &i : d.tap(t.rect.x + 4, t.rect.y + 4)) EXPECT(i.kind != IntentKind::SelectSource);
			}
		EXPECT(listed);
		auto in = d.tap_ctl(kCtlSourceItem0 + 2);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SelectSource && in[0].value == 2.0f);
		in = d.tap_ctl(kCtlLayoutFull);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SetSourceLayout && in[0].value == 2.0f);
		in = d.tap_ctl(kCtlSwapEyes);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SetSwapEyes && in[0].value == 1.0f);
		EXPECT(has(d.tap_ctl(kCtlSourceRescan), IntentKind::RescanSources));
		// A tap beside the picker closes it and does not move the depth plane.
		in = d.tap(900 * density, 400 * density);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SetSourceOpen && in[0].value == 0.0f);
	}
	// The microphone: a row only for a host that records; its list takes the panel's place.
	{
		State m = s;
		m.source.open = true;
		Driver none(m);
		EXPECT(!none.ui.control_rect(kCtlMicrophone, &r));
		m.source.show_mic = true;
		m.source.mic_text = "Automatic";
		m.source.mics = {{"Automatic", "", false}, {"Off", "", false}, {"Headset", "", false}, {"Gone", "", true}};
		m.source.mic_selected = 1;
		Driver d(m);
		auto in = d.tap_ctl(kCtlMicrophone);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SetMicOpen && in[0].value == 1.0f);
		d.st.source.mic_open = true;
		d.ui.settle();
		d.ui.update(d.st, d.t);
		EXPECT(!d.ui.control_rect(kCtlSourceRescan, &r) && !d.ui.control_rect(kCtlSwapEyes, &r));
		EXPECT(!d.ui.control_rect(kCtlSourceItem0 + 3, &r));
		in = d.tap_ctl(kCtlSourceItem0 + 2);
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SelectMic && in[0].value == 2.0f);
		in = d.tap_ctl(kCtlSourceClose); // back to the cameras
		EXPECT(in.size() == 1 && in[0].kind == IntentKind::SetMicOpen && in[0].value == 0.0f);
	}
	// A recorder that cannot pause: the stop button alone.
	{
		State m = scene("Main");
		m.rec = RecState::Recording;
		m.can_pause = false;
		Driver d(m);
		d.ui.settle();
		d.ui.update(d.st, d.t);
		EXPECT(!d.ui.control_rect(kCtlPause, &r) && !d.ui.control_rect(kCtlPhotoWhileRec, &r));
		EXPECT(d.ui.control_rect(kCtlShutter, &r));
	}
	// More cameras than fit a small window: the panel stays inside, the chosen one shown.
	s.source.items.clear();
	for (int i = 0; i < 14; i++) s.source.items.push_back({"Camera " + std::to_string(i), "", false});
	s.source.selected = 13;
	s.source.open = true;
	Driver d(s, 1100, 560);
	EXPECT(d.ui.control_rect(kCtlSourceItem0 + 13, &r));
	EXPECT(rect_of(d.ui, kCtlSourceRescan).y + 44 <= 560);
}

int main()
{
	test_no_recorder();
	test_source_picker();
	test_shutter_blink();
	test_focus_relative();
	test_review_stage();
	test_layout_matches_mockups();
	test_density_scales();
	test_targets_grid();
	test_paint_grid();
	test_hit_testing();
	test_intents();
	test_sliders();
	test_motion();
	test_formatting();
	test_input_robustness();
	test_slider_cancel();
	test_scroll_panel();
	test_capture_sizes();
	test_picture_shape();
	test_compact_rail();
	test_portrait();
	test_portrait_screens();
	test_no_flip();
	test_phone_physical_size();
	test_warning_placement();
	test_ellipsis_and_fonts();
	test_camera_card_overrides();
	test_notice();
	test_meter_screen_label();
	std::printf("%d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
