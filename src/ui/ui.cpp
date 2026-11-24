// camui: the UI — layout, painting, touch -> intents, motion.
//
// Every number below is from docs/UI.md or read off the approved mock-ups
// (docs/ui/*.dc.html, 1280x800 dp); comments name the mock-up element when
// it is not obvious. Layout is in dp; the Painter converts to pixels.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace camui {

// ─── Value mappings ────────────────────────────────────────────────────────

namespace {
constexpr float kFocusMin = 0.11f;   // 11 cm
constexpr float kFocusMax = 28.0f;   // treated as infinity at the end of the slider (1.4 m -> 0.46, the mock-up)
}  // namespace

float focus_to_slider(float m)
{
	if (!std::isfinite(m) || m >= kFocusMax) return 1.0f;
	if (m <= kFocusMin) return 0.0f;
	return std::log(m / kFocusMin) / std::log(kFocusMax / kFocusMin);
}

float slider_to_focus(float t)
{
	if (t >= 0.995f) return INFINITY;
	t = std::max(0.0f, t);
	return kFocusMin * std::exp(t * std::log(kFocusMax / kFocusMin));
}

std::string format_distance(float m)
{
	char b[32];
	if (!std::isfinite(m) || m >= 100.0f) return "\xE2\x88\x9E";
	if (m < 0.2f)
		std::snprintf(b, sizeof b, "%d cm", (int)std::lround(m * 100.0f));
	else if (m < 9.95f)
		std::snprintf(b, sizeof b, "%.1f m", m);
	else
		std::snprintf(b, sizeof b, "%.0f m", m);
	return b;
}

std::string format_ev(float ev)
{
	float r = std::round(ev * 10.0f) / 10.0f;
	char b[32];
	if (std::abs(r) < 0.05f) return "0.0 EV";
	std::snprintf(b, sizeof b, "%s%.1f EV", r < 0 ? "\xE2\x88\x92" : "+", std::abs(r));
	return b;
}

std::string format_clock(double seconds)
{
	long s = std::max(0L, (long)std::floor(seconds));
	char b[32];
	if (s >= 3600)
		std::snprintf(b, sizeof b, "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
	else
		std::snprintf(b, sizeof b, "%02ld:%02ld", s / 60, s % 60);
	return b;
}

// ─── Strings (English; one place) ──────────────────────────────────────────

namespace str {
const char *kDot = " \xC2\xB7 ";  // " · "
const char *k3D = "3D", *k2D = "2D";
const char *kPhoto = "PHOTO", *kVideo = "VIDEO";
const char *kFar = "FAR", *kScreen = "SCREEN", *kNear = "NEAR", *kTooNear = "TOO NEAR", *kTooDeep = "TOO DEEP";
const char *kHintFocus = "Tap to set focus and depth \xC2\xB7 double-tap for auto";
const char *kHintDepth = "Tap to set depth \xC2\xB7 double-tap for auto";
const char *kHintViewerLost = "Showing 2D until your eyes are found";
const char *kFocusAndDepth = "focus and depth", *kDepth = "depth";
const char *kSubjectLocked = "Subject locked";
const char *kTooNearTitle = "Too close for comfortable 3D";
const char *kTooDeepTitle = "Too much depth for comfortable 3D";
const char *kTooDeepAdvice = "Tap something farther away to move the depth plane back";
const char *kUseFront = "Use front camera";
const char *kGalleryClip = "Gallery clip";
const char *kPaused = "The camera is paused.", *kResume = "Resume";
const char *kUnavailable = "The camera is not available right now.", *kTryAgain = "Try again";
const char *kProControls = "Pro controls";
const char *kFocus = "FOCUS", *kDepthPlane = "DEPTH PLANE", *kExposure = "EXPOSURE";
const char *kLinked = "Linked", *kLock = "Lock", *kManual = "Manual";
const char *kFollow = "Follow subject", *kHold = "Hold", *kAuto = "Auto", *kHeld = "Held";
const char *kMinFocus = "11 cm", *kInf = "\xE2\x88\x9E";
const char *kCapLinked = "Focus follows the depth plane";
const char *kCapLock = "Focus held";
const char *kCapManual = "Depth plane follows the focus";
const char *kGrid = "Grid", *kKeep = "Keep originals", *kKeepSub = "Also save the unprocessed pair";
const char *kGuide = "Depth guide";
const char *kCamera = "Camera";
const char *kBlur = "BACKGROUND BLUR", *kClip = "CLIP", *kAsShot = "As shot";
const char *kBlurOff = "Off", *kBlurSoft = "Soft", *kBlurMedium = "Medium", *kBlurStrong = "Strong";
const char *kOpenInPlayer = "Open in Player", *kPostToGallery = "Post to Gallery";
const char *kReviewHintStill = "Saved sharp. Blur and depth are adjustable and never change the original.";
const char *kReviewHintVideo = "Saved as shot. Depth is adjustable and never changes the original.";
}  // namespace str

// ─── Text styles (docs/UI.md "Type") ───────────────────────────────────────

namespace ts {
const TextStyle chip3d{12, 700, 0.04f, tok::ground};
const TextStyle chip{12, 500, 0, tok::ink};
const TextStyle seg_rail_on{12, 700, 0.06f, tok::ground, false};
const TextStyle seg_rail_off{12, 600, 0.06f, tok::ink, false};
const TextStyle meter{11, 600, 0.06f, tok::ink};
const TextStyle reticle{12, 600, 0, tok::accent};
const TextStyle hint{13, 500, 0, tok::ink};
const TextStyle card_title{15, 600, 0, tok::ink};
const TextStyle card_body{13, 400, 0, tok::ink_soft};
const TextStyle card_button{13, 600, 0, tok::ground, false};
const TextStyle timer{17, 600, 0.02f, tok::ink};
const TextStyle timer_target{13, 500, 0, tok::ink_soft};
const TextStyle panel_title{17, 600, 0, tok::ink};
const TextStyle section{12, 600, 0.06f, tok::ink_label};
const TextStyle section_value{15, 600, 0, tok::ink};
const TextStyle seg_on{13, 600, 0, tok::ground, false};
const TextStyle seg_off{13, 500, 0, tok::ink, false};
const TextStyle caption{11, 500, 0, tok::ink_label};
const TextStyle row_label{15, 500, 0, tok::ink};
const TextStyle row_sub{12, 400, 0, tok::ink_label};
const TextStyle back{15, 600, 0, tok::ink};
const TextStyle when{15, 500, 0, tok::ink};
const TextStyle info{13, 400, 0, tok::ink_dim};
const TextStyle small_button{13, 600, 0, tok::ink, false};
const TextStyle review_section{12, 600, 0.06f, tok::ink_dim};
const TextStyle review_value{14, 600, 0, tok::ink};
const TextStyle action{15, 600, 0, tok::ink, false};
const TextStyle primary{15, 700, 0, tok::ground, false};
const TextStyle card_action{15, 600, 0, tok::ground, false};
}  // namespace ts

// ─── Layout constants (dp) ─────────────────────────────────────────────────

namespace lay {
constexpr float kRail = 132, kRailPad = 24, kRound = 48, kShutter = 84, kThumb = 60, kGroupGap = 22;
constexpr float kEdge = 28, kChipTop = 24, kChipGap = 8;
constexpr float kMeterH = 420, kMeterW = 6;
constexpr float kReticle = 140, kArm = 26, kBracket = 2.5f;
constexpr float kPanelW = 340, kPanelGap = 16, kPanelPad = 22;
constexpr float kTopBar = 72;
constexpr float kSlop = 8;  // drag slop
constexpr double kDoubleTap = 0.30, kTapMax = 0.50;
constexpr double kReticleIdle = 2.0;
}  // namespace lay

// ─── Impl ──────────────────────────────────────────────────────────────────

struct Ui::Impl {
	int w = 0, h = 0;
	float s = 1;
	Atlas atlas{2048};
	Text text;
	Icons icons;
	DrawList dl;
	std::vector<Hit> hits;  // the last frame's, in paint order
	Rect picture;           // px
	std::vector<TouchEvent> queue;
	std::vector<Intent> intents;
	bool settle_next = true;
	double now = 0;

	// gesture
	bool g_active = false;
	int g_pointer = 0;
	float g_x0 = 0, g_y0 = 0;
	double g_t0 = 0;
	int g_target = 0;  // control id, -1 picture, -2 absorbed
	HitKind g_kind = HitKind::Button;
	bool g_moved = false;
	float g_tx0 = 0, g_tx1 = 0;
	double last_tap_t = -1e9;
	float last_tap_x = 0, last_tap_y = 0;
	int pressed = 0;
	int drag_ctl = 0;
	float drag_value = 0;

	// motion
	Anim pro_open, rec_on, video, warn_on, reticle_on, reticle_pop, reticle_relax, hint_on, review_hint_on, card_on;
	std::unordered_map<int, Anim> press;   // per control
	std::unordered_map<int, Anim> toggles; // switch knobs / segment highlights
	uint32_t reticle_serial = 0;
	bool reticle_visible = false;
	double reticle_t0 = -1e9;
	Warning last_warning = Warning::TooNear;
	CameraStatus last_status = CameraStatus::Paused;
	std::string last_hint;
	float last_rx = 0.5f, last_ry = 0.5f;

	Impl()
	{
		pro_open.dur = 0.18f;
		rec_on.dur = 0.18f;
		video.dur = 0.15f;
		warn_on.dur = 0.16f;
		reticle_on.dur = 0.15f;
		reticle_pop.dur = 0.15f;
		reticle_relax.dur = 0.18f;
		hint_on.dur = 0.15f;
		review_hint_on.dur = 0.15f;
		card_on.dur = 0.16f;
	}

	float W() const { return (float)w / s; }
	float H() const { return (float)h / s; }

	Anim &press_anim(int id)
	{
		auto it = press.find(id);
		if (it == press.end()) {
			Anim a;
			a.dur = 0.12f;
			it = press.emplace(id, a).first;
		}
		return it->second;
	}
	Anim &toggle_anim(int id, float initial)
	{
		auto it = toggles.find(id);
		if (it == toggles.end()) {
			Anim a;
			a.dur = 0.15f;
			a.snap(initial);
			it = toggles.emplace(id, a).first;
		}
		return it->second;
	}

	// ── hit testing ──
	int hit_test(float x, float y, const Hit **out = nullptr) const
	{
		for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
			if (it->r.contains(x, y)) {
				if (out) *out = &*it;
				return it->kind == HitKind::Absorb ? -2 : it->id;
			}
		}
		return picture.contains(x, y) ? -1 : -2;
	}

	void emit(IntentKind k, float v = 0, Phase ph = Phase::None, float x = 0, float y = 0)
	{
		Intent i;
		i.kind = k;
		i.value = v;
		i.phase = ph;
		i.x = x;
		i.y = y;
		intents.push_back(i);
	}

	void fire(int id, const State &st);
	void slider(int id, float t, Phase ph, const State &st);
	void process_touch(const TouchEvent &e, const State &st);
	void animate(const State &st, double t);
	void paint(Painter &p, const State &st, double t);
	void paint_viewfinder(Painter &p, const State &st, double t);
	void paint_review(Painter &p, const State &st, double t);

	// pieces
	float chips(Painter &p, const State &st, float x, float y);
	void meter(Painter &p, const State &st);
	void reticle(Painter &p, const State &st, double t, Rect pic);
	void pill(Painter &p, float cx, float bottom, const std::string &text, float alpha);
	void warning_card(Painter &p, const State &st, float pic_w, float chips_right, float chips_bottom);
	void record_pill(Painter &p, const State &st, float pic_w);
	void camera_card(Painter &p, const State &st, Rect pic);
	void rail(Painter &p, const State &st, double t);
	void pro_panel(Painter &p, const State &st, double t);
	float slider_ui(Painter &p, int id, Rect r, float value, bool fill, float mark, Color mark_color, bool enabled = true);
	void segmented(Painter &p, Rect r, const char *const *labels, const int *ids, int n, int selected, float radius_outer,
	               float radius_inner, Color bg);
	void toggle(Painter &p, int id, float x, float y, bool on);
	void slider_header(Painter &p, float x, float y, float w, const char *label, const std::string &value,
	                   const TextStyle &ls, const TextStyle &vs);

	float lh(float size) const { return text.line_height(size); }
	// A border width as laid out: whole device pixels, min 1 (1.5 dp is
	// 1 px at 1x, 3 px at 2x), matching what the Painter strokes.
	float border(float dp) const { return std::max(1.0f, std::floor(dp * s + 0.001f)) / s; }
};

// ─── Touch ─────────────────────────────────────────────────────────────────

void Ui::Impl::fire(int id, const State &st)
{
	switch (id) {
	case kCtlPro: emit(IntentKind::SetProOpen, st.pro.open ? 0.0f : 1.0f); break;
	case kCtlModePhoto: emit(IntentKind::SetMode, 0); break;
	case kCtlModeVideo: emit(IntentKind::SetMode, 1); break;
	case kCtlShutter: emit(IntentKind::Shutter); break;
	case kCtlFlip: emit(IntentKind::Flip); break;
	case kCtlThumbnail: emit(IntentKind::OpenReview); break;
	case kCtlPhotoWhileRec: emit(IntentKind::PhotoWhileRecording); break;
	case kCtlPause: emit(IntentKind::PauseResume); break;
	case kCtlProClose: emit(IntentKind::SetProOpen, 0); break;
	case kCtlFocusLinked: emit(IntentKind::SetFocusMode, (float)FocusMode::Linked); break;
	case kCtlFocusLock: emit(IntentKind::SetFocusMode, (float)FocusMode::Lock); break;
	case kCtlFocusManual: emit(IntentKind::SetFocusMode, (float)FocusMode::Manual); break;
	case kCtlPlaneFollow: emit(IntentKind::SetDepthPlaneMode, (float)DepthPlaneMode::FollowSubject); break;
	case kCtlPlaneHold: emit(IntentKind::SetDepthPlaneMode, (float)DepthPlaneMode::Hold); break;
	case kCtlGrid: emit(IntentKind::SetGrid, st.pro.grid ? 0.0f : 1.0f); break;
	case kCtlKeepOriginals: emit(IntentKind::SetKeepOriginals, st.pro.keep_originals ? 0.0f : 1.0f); break;
	case kCtlDepthGuide: emit(IntentKind::SetDepthGuide, st.pro.depth_guide ? 0.0f : 1.0f); break;
	case kCtlWarningAction: emit(IntentKind::WarningAction); break;
	case kCtlCameraCardAction: emit(IntentKind::CameraCardAction); break;
	case kCtlBack: emit(IntentKind::Back); break;
	case kCtlToggle2D: emit(IntentKind::Toggle2D, st.review.show_2d ? 0.0f : 1.0f); break;
	case kCtlDelete: emit(IntentKind::Delete); break;
	case kCtlOpenInPlayer: emit(IntentKind::OpenInPlayer); break;
	case kCtlPostToGallery: emit(IntentKind::PostToGallery); break;
	default: break;
	}
}

void Ui::Impl::slider(int id, float t, Phase ph, const State &st)
{
	t = std::min(1.0f, std::max(0.0f, t));
	switch (id) {
	case kCtlFocusSlider:
		if (ph == Phase::Begin && st.pro.focus_mode != FocusMode::Manual)
			emit(IntentKind::SetFocusMode, (float)FocusMode::Manual);
		emit(IntentKind::SetFocusDistance, slider_to_focus(t), ph);
		break;
	case kCtlExposureSlider: {
		float ev = st.pro.ev_min + t * (st.pro.ev_max - st.pro.ev_min);
		if (std::abs(ev) < 0.05f * (st.pro.ev_max - st.pro.ev_min) * 0.25f) ev = 0;  // centre detent
		t = (ev - st.pro.ev_min) / std::max(1e-6f, st.pro.ev_max - st.pro.ev_min);
		emit(IntentKind::SetExposure, ev, ph);
		break;
	}
	case kCtlBlurSlider: emit(IntentKind::SetBlur, t, ph); break;
	case kCtlReviewPlaneSlider:
		if (std::abs(t - st.review.depth_plane_as_shot) < 0.015f) t = st.review.depth_plane_as_shot;  // detent
		emit(IntentKind::SetReviewDepthPlane, t, ph);
		break;
	case kCtlScrubSlider: emit(IntentKind::Scrub, t, ph); break;
	default: break;
	}
	drag_value = t;
}

void Ui::Impl::process_touch(const TouchEvent &e, const State &st)
{
	if (e.type == TouchType::Down) {
		if (g_active) return;  // one pointer drives the UI; others are ignored
		const Hit *hit = nullptr;
		int id = hit_test(e.x, e.y, &hit);
		g_active = true;
		g_pointer = e.pointer_id;
		g_x0 = e.x;
		g_y0 = e.y;
		g_t0 = e.t;
		g_target = id;
		g_moved = false;
		g_kind = hit ? hit->kind : HitKind::Absorb;
		if (id > 0 && g_kind == HitKind::Slider) {
			g_tx0 = hit->x0;
			g_tx1 = hit->x1;
			drag_ctl = id;
			slider(id, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::Begin, st);
		} else if (id > 0) {
			pressed = id;
		}
		return;
	}
	if (!g_active || e.pointer_id != g_pointer) return;
	float dist = std::hypot(e.x - g_x0, e.y - g_y0);
	if (dist > lay::kSlop * s) g_moved = true;
	if (e.type == TouchType::Move) {
		if (drag_ctl)
			slider(drag_ctl, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::Change, st);
		else if (pressed && hit_test(e.x, e.y) != pressed)
			pressed = 0;  // slid off the control: the press is cancelled
		return;
	}
	if (e.type == TouchType::Up) {
		if (drag_ctl) {
			slider(drag_ctl, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::End, st);
		} else if (pressed && hit_test(e.x, e.y) == pressed) {
			fire(pressed, st);
		} else if (g_target == -1 && !g_moved && e.t - g_t0 <= lay::kTapMax && picture.w > 0 && picture.h > 0) {
			float nx = (e.x - picture.x) / picture.w, ny = (e.y - picture.y) / picture.h;
			bool dbl = e.t - last_tap_t <= lay::kDoubleTap &&
			           std::hypot(e.x - last_tap_x, e.y - last_tap_y) <= 48.0f * s;
			emit(dbl ? IntentKind::DoubleTapPicture : IntentKind::TapPicture, 0, Phase::None, nx, ny);
			last_tap_t = dbl ? -1e9 : e.t;
			last_tap_x = e.x;
			last_tap_y = e.y;
		}
	} else if (e.type == TouchType::Cancel) {
		if (drag_ctl) slider(drag_ctl, drag_value, Phase::End, st);
	}
	g_active = false;
	drag_ctl = 0;
	pressed = 0;
}

// ─── Motion ────────────────────────────────────────────────────────────────

void Ui::Impl::animate(const State &st, double t)
{
	bool vf = st.screen == Screen::Viewfinder;
	bool live = st.camera_status == CameraStatus::Live;
	pro_open.set(vf && st.pro.open && st.rec == RecState::Idle ? 1.0f : 0.0f, t);
	rec_on.set(st.rec != RecState::Idle ? 1.0f : 0.0f, t);
	video.set(st.mode == Mode::Video ? 1.0f : 0.0f, t);
	if (st.warning.kind != Warning::None) last_warning = st.warning.kind;
	warn_on.set(vf && live && st.warning.kind != Warning::None ? 1.0f : 0.0f, t);
	if (!live) last_status = st.camera_status;
	card_on.set(vf && !live ? 1.0f : 0.0f, t);

	bool hint = vf && live &&
	            (!st.viewer_tracked || (st.hint_visible && st.rec == RecState::Idle && !st.pro.open &&
	                                    st.warning.kind == Warning::None));
	hint_on.set(hint ? 1.0f : 0.0f, t);
	review_hint_on.set(st.screen == Screen::Review && st.review.hint_visible ? 1.0f : 0.0f, t);

	bool rv = vf && live && st.reticle.visible;
	if (rv && (!reticle_visible || st.reticle.serial != reticle_serial)) {
		reticle_t0 = t;
		reticle_pop.snap(1.12f);
		reticle_pop.set(1.0f, t);
	}
	if (rv) {
		last_rx = st.reticle.x;
		last_ry = st.reticle.y;
	}
	reticle_serial = st.reticle.serial;
	reticle_visible = rv;
	reticle_on.set(rv ? 1.0f : 0.0f, t);

	for (int id = 1; id < kCtlCount; id++) {
		if (id == pressed)
			press_anim(id).set(1.0f, t);
		else if (press.count(id))
			press_anim(id).set(0.0f, t);
	}

	if (settle_next) {
		for (Anim *a : {&pro_open, &rec_on, &video, &warn_on, &reticle_on, &reticle_pop, &reticle_relax, &hint_on,
		                &review_hint_on, &card_on})
			a->snap(a->to);
		for (auto &kv : press) kv.second.snap(kv.second.to);
		for (auto &kv : toggles) kv.second.snap(kv.second.to);
		settle_next = false;
	}
}

// ─── Shared pieces ─────────────────────────────────────────────────────────

float Ui::Impl::chips(Painter &p, const State &st, float x, float y)
{
	// Main: 3D chip (white, 12/700 +.04em, pad 5 9, r 6), then scrim-light
	// chips (12/500, pad 5 10). Viewer lost: the chip reads 2D, dim style.
	float ch = lh(12) + 10;
	bool tracked = st.viewer_tracked;
	const char *dim = tracked ? str::k3D : str::k2D;
	TextStyle s3 = ts::chip3d;
	if (!tracked) s3.color = tok::ink_dim;
	float w3 = text.measure(dim, s3) + 18;
	p.rrect({x, y, w3, ch}, 6, tracked ? tok::ink : tok::scrim_light);
	p.text(x + 9, y + 5, dim, s3);
	x += w3 + lay::kChipGap;
	for (const std::string *s : {&st.camera_name, &st.capture_text}) {
		if (s->empty()) continue;
		float cw = text.measure(*s, ts::chip) + 20;
		p.rrect({x, y, cw, ch}, 6, tok::scrim_light);
		p.text(x + 10, y + 5, *s, ts::chip);
		x += cw + lay::kChipGap;
	}
	return x - lay::kChipGap;
}

void Ui::Impl::pill(Painter &p, float cx, float bottom, const std::string &s, float alpha)
{
	if (alpha <= 0) return;
	float pa = p.alpha;
	p.alpha *= alpha;
	float tw = text.measure(s, ts::hint);
	float ph = lh(13) + 16;
	Rect r{cx - (tw + 28) * 0.5f, bottom - ph, tw + 28, ph};
	p.rrect(r, ph * 0.5f, tok::scrim_light);
	p.text(r.x + 14, r.y + 8, s, ts::hint);
	p.alpha = pa;
}


float Ui::Impl::slider_ui(Painter &p, int id, Rect r, float value, bool fill, float mark, Color mark_color, bool enabled)
{
	// 28 tall: 4 px track at 12, accent fill, 22 white knob centred on the
	// value; an optional 2x12 mark at 8 (exposure centre, "as shot").
	if (drag_ctl == id) value = drag_value;
	value = std::min(1.0f, std::max(0.0f, value));
	p.rrect({r.x, r.y + 12, r.w, 4}, 2, tok::track);
	if (fill && value > 0) p.rrect({r.x, r.y + 12, r.w * value, 4}, 2, tok::accent);
	if (mark >= 0) p.rrect({r.x + r.w * mark, r.y + 8, 2, 12}, 0, mark_color);
	float kx = r.x + r.w * value;
	float pr = press_anim(id).value(now);
	if (drag_ctl == id) pr = 1;
	if (pr > 0) p.circle(kx, r.y + 14, 22 + 14 * pr, rgb(0xFFFFFF, 0.14f * pr));  // press halo
	p.circle(kx, r.y + 14, 22, tok::ink);
	if (enabled) p.hit(id, {r.x - 11, r.y, r.w + 22, r.h}, HitKind::Slider, r.x, r.x + r.w);
	return kx;
}

void Ui::Impl::segmented(Painter &p, Rect r, const char *const *labels, const int *ids, int n, int selected,
                         float radius_outer, float radius_inner, Color bg)
{
	// Panel segmented: rgba(255,255,255,.08) r12 pad 4 gap 4, 44-tall
	// buttons; selected white r9 13/600 dark, the others 13/500 white. The
	// white highlight slides between segments.
	p.rrect(r, radius_outer, bg);
	float bw = (r.w - 8 - 4 * (float)(n - 1)) / (float)n;
	Anim &sel = toggle_anim(ids[0] + 1000, (float)selected);
	sel.set((float)selected, now);
	float sx = sel.value(now);
	p.rrect({r.x + 4 + sx * (bw + 4), r.y + 4, bw, r.h - 8}, radius_inner, tok::ink);
	for (int i = 0; i < n; i++) {
		Rect b{r.x + 4 + (float)i * (bw + 4), r.y + 4, bw, r.h - 8};
		float on = std::max(0.0f, 1.0f - std::abs(sx - (float)i));
		const TextStyle &base = i == selected ? ts::seg_on : ts::seg_off;
		TextStyle st = base;
		st.color = mix(tok::ink, tok::ground, on);
		float pr = press_anim(ids[i]).value(now);
		if (i != selected && pr > 0) p.rrect(b, radius_inner, rgb(0xFFFFFF, 0.08f * pr));
		float tw = text.measure(labels[i], st);
		p.text(b.x + (b.w - tw) * 0.5f, b.y + (b.h - lh(st.size)) * 0.5f, labels[i], st);
		p.hit(ids[i], b);
	}
}

void Ui::Impl::toggle(Painter &p, int id, float x, float y, bool on)
{
	// 50x30 r15: on = accent, dark 24 knob right; off = rgba(255,255,255,.2),
	// white knob left (Pro mock-up switches).
	Anim &a = toggle_anim(id, on ? 1.0f : 0.0f);
	a.set(on ? 1.0f : 0.0f, now);
	float k = a.value(now);
	p.rrect({x, y, 50, 30}, 15, mix(tok::switch_off, tok::accent, k));
	p.circle(x + 15 + 20 * k, y + 15, 24, mix(tok::ink, tok::ground, k));
}

void Ui::Impl::slider_header(Painter &p, float x, float y, float w, const char *label, const std::string &value,
                             const TextStyle &ls, const TextStyle &vs)
{
	// Label left, value right, baselines aligned (align-items: baseline).
	float row = std::max(lh(ls.size), lh(vs.size));
	float base = y + std::max(text.ascent(ls.size), text.ascent(vs.size));
	p.text(x, base - text.ascent(ls.size), label, ls);
	float vw = text.measure(value, vs);
	p.text(x + w - vw, base - text.ascent(vs.size), value, vs);
	(void)row;
}

// ─── Viewfinder pieces ─────────────────────────────────────────────────────

void Ui::Impl::meter(Painter &p, const State &st)
{
	// Left edge, 420 tall (shrinks on short screens), vertically centred.
	const DepthMeterState &m = st.meter;
	float H_ = H();
	float mh = std::min(lay::kMeterH, H_ - 220.0f);
	if (mh < 120) return;
	float mt = (H_ - mh) * 0.5f, mx = lay::kEdge;
	auto Y = [&](float f) { return mt + std::min(1.0f, std::max(0.0f, f)) * mh; };
	Warning wk = st.warning.kind;

	p.rrect({mx, mt, lay::kMeterW, mh}, 3, tok::scrim_light);
	// comfortable box: 12 wide, 1.5 px rgba(255,255,255,.75) border, r6
	p.rrect({mx - 3, Y(m.comfort_far), 12, Y(m.comfort_near) - Y(m.comfort_far)}, 6, tok::clear,
	        rgb(0xFFFFFF, 0.75f), 1.5f);
	// scene range: white inside the box, warn outside it when warning
	bool deep = wk == Warning::TooDeep && m.scene_far < m.comfort_far;
	bool near = wk == Warning::TooNear && m.scene_near > m.comfort_near;
	float a = deep ? m.comfort_far : m.scene_far, b = near ? m.comfort_near : m.scene_near;
	if (b > a) {
		float rr[4] = {deep ? 0.f : 3.f, deep ? 0.f : 3.f, near ? 0.f : 3.f, near ? 0.f : 3.f};
		p.rrect4({mx, Y(a), lay::kMeterW, Y(b) - Y(a)}, rr, tok::ink, tok::clear, 0);
	}
	if (near) {
		float rr[4] = {0, 0, 4, 4};
		p.rrect4({mx - 2, Y(m.comfort_near), 10, Y(m.scene_near) - Y(m.comfort_near)}, rr, tok::warn, tok::clear, 0);
	}
	if (deep) {
		float rr[4] = {4, 4, 0, 0};
		p.rrect4({mx - 2, Y(m.scene_far), 10, Y(m.comfort_far) - Y(m.scene_far)}, rr, tok::warn, tok::clear, 0);
	}
	// screen-plane tick: 20x3 accent, centred on the bar
	float tick = Y(m.screen) - 1.5f;
	p.rrect({mx - 7, tick, 20, 3}, 1.5f, tok::accent);

	// Labels (11/600 +.06em, dark text shadow), column at x + 16.
	float lx = mx + lay::kMeterW + 10, l11 = lh(11);
	float screen_top = tick - 6;
	TextStyle acc = ts::meter;
	acc.color = tok::accent;
	TextStyle wrn = ts::meter;
	wrn.color = tok::warn;
	p.text(lx, screen_top, str::kScreen, acc, true);
	if (near) {
		float c = (Y(m.comfort_near) + Y(m.scene_near)) * 0.5f;
		p.text(lx, std::max(screen_top + l11 + 2, c - 10), str::kTooNear, wrn, true);
	} else if (screen_top + l11 + 2 < mt + mh - l11) {
		p.text(lx, mt + mh - l11, str::kNear, ts::meter, true);
	}
	if (deep) {
		float c = (Y(m.scene_far) + Y(m.comfort_far)) * 0.5f;
		p.text(lx, std::min(screen_top - l11 - 2, c - 10), str::kTooDeep, wrn, true);
	} else if (screen_top > mt + l11 + 2) {
		p.text(lx, mt, str::kFar, ts::meter, true);
	}
}

void Ui::Impl::reticle(Painter &p, const State &st, double t, Rect pic)
{
	float on = reticle_on.value(t);
	if (on <= 0) return;
	// Relaxes to the idle size 2 s after it was set (a pure function of
	// time, so a frame at any t is the same however frames were spaced);
	// held while locked or warning.
	bool hold = st.reticle.locked || st.warning.kind != Warning::None;
	float relax = hold ? 0.0f : ease_out((float)((t - reticle_t0 - lay::kReticleIdle) / reticle_relax.dur));
	float scale = reticle_pop.value(t) * (1.0f - 0.28f * relax);
	float size = lay::kReticle * scale, arm = lay::kArm * (0.75f + 0.25f * scale);
	float cx = pic.x + last_rx * pic.w, cy = pic.y + last_ry * pic.h;
	cx = std::min(pic.x + pic.w - size * 0.5f - 12, std::max(pic.x + size * 0.5f + 12, cx));
	cy = std::min(pic.y + pic.h - size * 0.5f - 48, std::max(pic.y + size * 0.5f + 12, cy));
	bool warn = st.warning.kind != Warning::None;
	Color c = warn ? tok::warn : tok::accent;
	float pa = p.alpha;
	p.alpha *= on;
	float x0 = cx - size * 0.5f, y0 = cy - size * 0.5f, x1 = x0 + size, y1 = y0 + size;
	// Four corner brackets: a 6-radius rounded box stroked 2.5 inside,
	// clipped to each arm-sized corner (CSS one-sided borders + radius).
	const float k = 30;  // how far the hidden sides extend past the clip
	{
		float r[4] = {6, 0, 0, 0};
		Rect clip{x0, y0, arm, arm};
		p.rrect4({x0, y0, arm + k, arm + k}, r, tok::clear, c, lay::kBracket, &clip);
	}
	{
		float r[4] = {0, 6, 0, 0};
		Rect clip{x1 - arm, y0, arm, arm};
		p.rrect4({x1 - arm - k, y0, arm + k, arm + k}, r, tok::clear, c, lay::kBracket, &clip);
	}
	{
		float r[4] = {0, 0, 6, 0};
		Rect clip{x1 - arm, y1 - arm, arm, arm};
		p.rrect4({x1 - arm - k, y1 - arm - k, arm + k, arm + k}, r, tok::clear, c, lay::kBracket, &clip);
	}
	{
		float r[4] = {0, 0, 0, 6};
		Rect clip{x0, y1 - arm, arm, arm};
		p.rrect4({x0, y1 - arm - k, arm + k, arm + k}, r, tok::clear, c, lay::kBracket, &clip);
	}
	// Label chip, 12 below the box: 12/600, pad 4 9, r6, scrim .72.
	std::string d = st.reticle.distance_m > 0 ? format_distance(st.reticle.distance_m) : std::string();
	std::string label;
	bool lock = !warn && st.reticle.locked;
	if (warn)
		label = d;
	else if (lock)
		label = d.empty() ? std::string(str::kSubjectLocked) : std::string(str::kSubjectLocked) + str::kDot + d;
	else {
		const char *what = st.can_focus ? str::kFocusAndDepth : str::kDepth;
		label = d.empty() ? std::string(what) : d + str::kDot + what;
	}
	if (!label.empty()) {
		TextStyle ls = ts::reticle;
		ls.color = c;
		float tw = text.measure(label, ls) + (lock ? 18 : 0);
		float lhh = lh(12) + 8;
		Rect r{cx - (tw + 18) * 0.5f, y1 + 12, tw + 18, lhh};
		p.rrect(r, 6, tok::scrim);
		float tx = r.x + 9;
		if (lock) {
			p.icon(Icon::Lock, tx, r.y + (lhh - 12) * 0.5f, 12, c);
			tx += 18;
		}
		p.text(tx, r.y + 4, label, ls);
	}
	p.alpha = pa;
}

void Ui::Impl::warning_card(Painter &p, const State &st, float pic_w, float chips_right, float chips_bottom)
{
	float a = warn_on.value(now);
	if (a <= 0) return;
	Warning kind = last_warning;
	std::string title = kind == Warning::TooDeep ? str::kTooDeepTitle : str::kTooNearTitle;
	std::string body;
	bool action = false;
	if (kind == Warning::TooDeep) {
		body = str::kTooDeepAdvice;
	} else {
		body = "Step back to about " + format_distance(st.warning.suggest_m);
		if (st.warning.offer_front_camera) {
			body += ", or use the front camera for close-ups";
			action = true;
		}
	}
	// DepthHint card: bg .82, 1.5 warn border, pad 12 18, r14, gap 12; icon 22;
	// title 15/600 over advice 13/400 (gap 2); one white button (r10, 13/600,
	// pad 0 14, min-height 44, margin-left 8).
	float tw = std::max(text.measure(title, ts::card_title), text.measure(body, ts::card_body));
	float th = lh(15) + 2 + lh(13);
	float bw = action ? text.measure(str::kUseFront, ts::card_button) + 28 : 0;
	float content_h = std::max(22.0f, std::max(th, action ? 44.0f : 0.0f));
	float bd = border(1.5f);
	float cw = bd * 2 + 18 * 2 + 22 + 12 + tw + (action ? 20 + bw : 0);
	float ch = bd * 2 + 12 * 2 + content_h;
	float x = (pic_w - cw) * 0.5f, y = 28;
	// Never cover the chips (the mock-up's card overlaps the size chip at
	// 1280 wide; the native card drops below them instead).
	if (x < chips_right + 12 && y < chips_bottom + 12) y = chips_bottom + 12;
	y -= (1 - a) * 8;
	float pa = p.alpha;
	p.alpha *= a;
	Rect card{x, y, cw, ch};
	p.rrect(card, 14, tok::scrim_card, tok::warn, 1.5f);
	p.absorb(card);
	float cy = y + ch * 0.5f, cx = x + bd + 18;
	p.icon(Icon::Warning, cx, cy - 11, 22, tok::warn);
	cx += 22 + 12;
	p.text(cx, cy - th * 0.5f, title, ts::card_title);
	p.text(cx, cy - th * 0.5f + lh(15) + 2, body, ts::card_body);
	if (action) {
		Rect b{cx + tw + 20, cy - 22, bw, 44};
		p.rrect(b, 10, tok::ink);
		float pr = press_anim(kCtlWarningAction).value(now);
		if (pr > 0) p.rrect(b, 10, rgb(0x0B0C0F, 0.12f * pr));
		p.text(b.x + 14, cy - lh(13) * 0.5f, str::kUseFront, ts::card_button);
		if (a >= 1) p.hit(kCtlWarningAction, b);
	}
	p.alpha = pa;
}

void Ui::Impl::record_pill(Painter &p, const State &st, float pic_w)
{
	float a = rec_on.value(now);
	if (a <= 0) return;
	float pa = p.alpha;
	p.alpha *= a;
	// 4 px progress line along the top of the picture, mark at the clip target.
	if (st.clip_target_s > 0) {
		double scale = std::max(st.rec_elapsed_s, st.clip_target_s);
		float f = (float)(st.rec_elapsed_s / scale), m = (float)(st.clip_target_s / scale);
		p.rrect({0, 0, pic_w, 4}, 0, rgb(0x0A0B0E, 0.5f));
		p.rrect({0, 0, pic_w * f, 4}, 0, tok::record);
		p.rrect({std::min(pic_w - 2, pic_w * m), -3, 2, 10}, 0, tok::ink);
	}
	// Timer pill: bg .78, pad 9 16, r999, gap 10: 10 px dot, 17/600 time,
	// 13/500 clip target.
	std::string time = format_clock(st.rec_elapsed_s);
	std::string target;
	if (st.clip_target_s > 0) {
		char b[32];
		std::snprintf(b, sizeof b, "%.0f s", st.clip_target_s);
		target = std::string(str::kGalleryClip) + str::kDot + b;
	}
	float w1 = text.measure(time, ts::timer), w2 = target.empty() ? 0 : text.measure(target, ts::timer_target);
	float pw = 16 + 10 + 10 + w1 + (target.empty() ? 0 : 10 + w2) + 16;
	float ph = lh(17) + 18;
	Rect r{(pic_w - pw) * 0.5f, 22, pw, ph};
	p.rrect(r, ph * 0.5f, tok::scrim_rec);
	float cy = r.y + ph * 0.5f, x = r.x + 16;
	bool paused = st.rec == RecState::Paused;
	p.circle(x + 5, cy, 10, paused ? tok::ink_dim : tok::record);
	x += 20;
	TextStyle tst = ts::timer;
	if (paused) tst.color = tok::ink_dim;
	p.text(x, cy - lh(17) * 0.5f, time, tst);
	x += w1 + 10;
	if (!target.empty()) {
		// baseline-aligned with the time (align-items: center on boxes)
		p.text(x, cy - lh(13) * 0.5f, target, ts::timer_target);
	}
	p.alpha = pa;
}

void Ui::Impl::camera_card(Painter &p, const State &st, Rect pic)
{
	float a = card_on.value(now);
	if (a <= 0) return;
	(void)st;
	const char *msg = last_status == CameraStatus::Paused ? str::kPaused : str::kUnavailable;
	const char *act = last_status == CameraStatus::Paused ? str::kResume : str::kTryAgain;
	// Panel style (UI.md "States not drawn"): .92 panel, 1 px border, r20;
	// one sentence (15/500) and one white action (44 tall, r12, 15/600).
	float tw = text.measure(msg, ts::row_label);
	float bw = text.measure(act, ts::card_action) + 36;
	float cw = std::max(tw, bw) + 48;
	float ch = 24 + lh(15) + 16 + 44 + 24;
	Rect r{pic.x + (pic.w - cw) * 0.5f, pic.y + (pic.h - ch) * 0.5f + (1 - a) * 8, cw, ch};
	float pa = p.alpha;
	p.alpha *= a;
	p.rrect(r, 20, tok::panel, tok::panel_border, 1);
	p.absorb(r);
	p.text(r.x + (cw - tw) * 0.5f, r.y + 24, msg, ts::row_label);
	Rect b{r.x + (cw - bw) * 0.5f, r.y + 24 + lh(15) + 16, bw, 44};
	p.rrect(b, 12, tok::ink);
	float pr = press_anim(kCtlCameraCardAction).value(now);
	if (pr > 0) p.rrect(b, 12, rgb(0x0B0C0F, 0.12f * pr));
	p.text(b.x + 18, b.y + (44 - lh(15)) * 0.5f, act, ts::card_action);
	if (a >= 1) p.hit(kCtlCameraCardAction, b);
	p.alpha = pa;
}

void Ui::Impl::rail(Painter &p, const State &st, double t)
{
	float W_ = W(), H_ = H();
	float rx = W_ - lay::kRail, cx = rx + lay::kRail * 0.5f;
	p.rrect({rx, 0, lay::kRail, H_}, 0, tok::scrim);
	p.absorb({rx, 0, lay::kRail, H_});
	float rec = rec_on.value(t), vid = video.value(t);
	bool idle = st.rec == RecState::Idle;
	float pa = p.alpha;

	// flex column, space-between, padding 24: [pro 48] [group] [thumb 60]
	float seg_bw = std::max(text.measure(str::kPhoto, ts::seg_rail_on), text.measure(str::kVideo, ts::seg_rail_off)) + 28;
	float seg_w = seg_bw + 8, seg_h = 4 + 44 + 4 + 44 + 4;
	float g_idle = seg_h + lay::kGroupGap + lay::kShutter + lay::kGroupGap + lay::kRound;
	float g_rec = lay::kRound + lay::kGroupGap + lay::kShutter + lay::kGroupGap + lay::kRound;
	float inner = H_ - 2 * lay::kRailPad;
	float y_idle = lay::kRailPad + lay::kRound + (inner - lay::kRound - g_idle - lay::kThumb) * 0.5f;
	float y_rec = lay::kRailPad + lay::kRound + (inner - lay::kRound - g_rec - lay::kThumb) * 0.5f;

	// Pro button (top): control fill, white while the panel is open.
	{
		float open = pro_open.value(t), pr = press_anim(kCtlPro).value(t);
		p.alpha = pa * (1 - rec);
		float cy = lay::kRailPad + 24;
		Color bg = mix(rgb(0xFFFFFF, 0.12f + 0.12f * pr), tok::ink, open);
		p.circle(cx, cy, lay::kRound, bg);
		p.icon(Icon::Sliders, cx - 11, cy - 11, 22, mix(tok::ink, tok::ground, open));
		if (idle) p.hit(kCtlPro, {cx - 24, cy - 24, 48, 48});
	}
	// Thumbnail (bottom): 60, r14, 2 px white border over the last capture.
	{
		p.alpha = pa * (1 - rec);
		Rect r{cx - 30, H_ - lay::kRailPad - lay::kThumb, lay::kThumb, lay::kThumb};
		float pr = press_anim(kCtlThumbnail).value(t);
		if (st.thumbnail_available) {
			p.rrect(r, 14, rgb(0x33395A));
			p.image(kSlotThumbnail, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, 12, st.thumbnail_aspect);
			if (pr > 0) p.rrect(r, 14, rgb(0x000000, 0.25f * pr));
			p.rrect(r, 14, tok::clear, tok::ink, 2);
			if (idle) p.hit(kCtlThumbnail, r);
		} else {
			p.rrect(r, 14, rgb(0xFFFFFF, 0.06f), rgb(0xFFFFFF, 0.35f), 2);
		}
	}
	// Mode switch (vertical segmented): rgba(.1) r14 pad 4 gap 4; buttons
	// 44 tall r10; PHOTO/VIDEO 12 caps +.06em, 700 on white / 600 off.
	{
		p.alpha = pa * (1 - rec);
		float y = y_idle;
		Rect r{cx - seg_w * 0.5f, y, seg_w, seg_h};
		p.rrect(r, 14, tok::segment_bg_rail);
		p.rrect({r.x + 4, r.y + 4 + vid * 48, seg_bw, 44}, 10, tok::ink);
		const char *labels[2] = {str::kPhoto, str::kVideo};
		int ids[2] = {kCtlModePhoto, kCtlModeVideo};
		for (int i = 0; i < 2; i++) {
			Rect b{r.x + 4, r.y + 4 + 48 * (float)i, seg_bw, 44};
			float on = 1.0f - std::abs(vid - (float)i);
			TextStyle s = (i == (int)st.mode) ? ts::seg_rail_on : ts::seg_rail_off;
			s.color = mix(tok::ink, tok::ground, std::max(0.0f, on));
			float pr = press_anim(ids[i]).value(t);
			if (pr > 0 && i != (int)st.mode) p.rrect(b, 10, rgb(0xFFFFFF, 0.08f * pr));
			float tw = text.measure(labels[i], s);
			p.text(b.x + (b.w - tw) * 0.5f, b.y + (44 - lh(12)) * 0.5f, labels[i], s);
			if (idle) p.hit(ids[i], b);
		}
	}
	// Shutter: 84 ring (4 px), 5 px gap, 66 disc; video idle = record-red
	// disc; recording = 32 r8 record square (stop).
	{
		p.alpha = pa;
		float cy_idle = y_idle + seg_h + lay::kGroupGap + lay::kShutter * 0.5f;
		float cy_rec = y_rec + lay::kRound + lay::kGroupGap + lay::kShutter * 0.5f;
		float cy = cy_idle + (cy_rec - cy_idle) * rec;
		p.circle(cx, cy, lay::kShutter, tok::clear, tok::ink, 4);
		float pr = press_anim(kCtlShutter).value(t);
		float d = (66.0f + (32.0f - 66.0f) * rec) * (1.0f - 0.1f * pr);
		float rad = (33.0f + (8.0f - 33.0f) * rec) * (1.0f - 0.1f * pr);
		Color c = mix(mix(tok::ink, tok::record, vid), tok::record, rec);
		p.rrect({cx - d * 0.5f, cy - d * 0.5f, d, d}, rad, c);
		p.hit(kCtlShutter, {cx - 42, cy - 42, 84, 84});
	}
	// Flip camera (idle) / pause (recording) share the bottom slot; the
	// photo-while-recording button appears above the shutter.
	{
		p.alpha = pa * (1 - rec);
		float cy = y_idle + seg_h + lay::kGroupGap + lay::kShutter + lay::kGroupGap + 24;
		float pr = press_anim(kCtlFlip).value(t);
		p.circle(cx, cy, lay::kRound, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(Icon::Flip, cx - 11, cy - 11, 22, tok::ink);
		if (idle) p.hit(kCtlFlip, {cx - 24, cy - 24, 48, 48});
	}
	if (rec > 0) {
		p.alpha = pa * rec;
		float cy = y_rec + 24;
		float pr = press_anim(kCtlPhotoWhileRec).value(t);
		p.circle(cx, cy, lay::kRound, tok::clear, tok::ink, 2);
		float d = 36 * (1.0f - 0.1f * pr);
		p.circle(cx, cy, d, tok::ink);
		if (!idle) p.hit(kCtlPhotoWhileRec, {cx - 24, cy - 24, 48, 48});
		cy = y_rec + lay::kRound + lay::kGroupGap + lay::kShutter + lay::kGroupGap + 24;
		pr = press_anim(kCtlPause).value(t);
		p.circle(cx, cy, lay::kRound, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(st.rec == RecState::Paused ? Icon::Play : Icon::Pause, cx - 10, cy - 10, 20, tok::ink);
		if (!idle) p.hit(kCtlPause, {cx - 24, cy - 24, 48, 48});
	}
	p.alpha = pa;
}

void Ui::Impl::pro_panel(Painter &p, const State &st, double t)
{
	float a = pro_open.value(t);
	if (a <= 0) return;
	float W_ = W(), H_ = H();
	float pa = p.alpha, pox = p.ox;
	p.alpha *= a;
	p.ox += (1 - a) * 24;
	// 340 wide, 16 from the rail and the edges; .92 panel, 1 px border, r20,
	// padding 22, sections 22 apart.
	Rect panel{W_ - lay::kRail - lay::kPanelGap - lay::kPanelW, lay::kPanelGap, lay::kPanelW, H_ - 2 * lay::kPanelGap};
	p.rrect(panel, 20, tok::panel, tok::panel_border, 1);
	p.absorb(panel);
	bool live = a >= 1;
	float x = panel.x + 1 + lay::kPanelPad, w = panel.w - 2 - 2 * lay::kPanelPad;
	float y = panel.y + 1 + lay::kPanelPad;

	// Header: 17/600 title; 44 close button with -10 margins.
	{
		float row = 24;
		p.text(x, y + (row - lh(17)) * 0.5f, str::kProControls, ts::panel_title);
		Rect b{x + w + 10 - 44, y - 10, 44, 44};
		float pr = press_anim(kCtlProClose).value(t);
		if (pr > 0) p.circle(b.x + 22, b.y + 22, 36, rgb(0xFFFFFF, 0.10f * pr));
		p.icon(Icon::Close, b.x + 12, b.y + 12, 20, tok::ink);
		if (live) p.hit(kCtlProClose, b);
		y += row + 22;
	}
	float hdr = lh(15);
	if (st.can_focus) {
		TextStyle v = ts::section_value;
		v.color = tok::accent;
		slider_header(p, x, y, w, str::kFocus, format_distance(st.pro.focus_m), ts::section, v);
		y += hdr + 10;
		const char *labels[3] = {str::kLinked, str::kLock, str::kManual};
		int ids[3] = {kCtlFocusLinked, kCtlFocusLock, kCtlFocusManual};
		segmented(p, {x, y, w, 52}, labels, ids, 3, (int)st.pro.focus_mode, 12, 9, tok::segment_bg_panel);
		y += 52 + 10;
		slider_ui(p, kCtlFocusSlider, {x, y, w, 28}, focus_to_slider(st.pro.focus_m), true, -1, tok::clear, live);
		y += 28 + 10;
		const char *cap = st.pro.focus_mode == FocusMode::Linked ? str::kCapLinked
		                  : st.pro.focus_mode == FocusMode::Lock ? str::kCapLock
		                                                         : str::kCapManual;
		float w0 = text.measure(str::kMinFocus, ts::caption), w1 = text.measure(cap, ts::caption),
		      w2 = text.measure(str::kInf, ts::caption);
		float gap = (w - w0 - w1 - w2) * 0.5f;
		p.text(x, y, str::kMinFocus, ts::caption);
		p.text(x + w0 + gap, y, cap, ts::caption);
		p.text(x + w - w2, y, str::kInf, ts::caption);
		y += lh(11) + 22;
	}
	{
		std::string v = st.pro.depth_plane == DepthPlaneMode::FollowSubject
		                    ? std::string(str::kAuto)
		                    : std::string(str::kHeld) + str::kDot + format_distance(st.pro.depth_plane_m);
		slider_header(p, x, y, w, str::kDepthPlane, v, ts::section, ts::section_value);
		y += hdr + 10;
		const char *labels[2] = {str::kFollow, str::kHold};
		int ids[2] = {kCtlPlaneFollow, kCtlPlaneHold};
		segmented(p, {x, y, w, 52}, labels, ids, 2, (int)st.pro.depth_plane, 12, 9, tok::segment_bg_panel);
		y += 52 + 22;
	}
	{
		float range = std::max(1e-6f, st.pro.ev_max - st.pro.ev_min);
		float ev = st.pro.ev;
		if (drag_ctl == kCtlExposureSlider) ev = st.pro.ev_min + drag_value * range;
		slider_header(p, x, y, w, str::kExposure, format_ev(ev), ts::section, ts::section_value);
		y += hdr + 10;
		float centre = (0 - st.pro.ev_min) / range;
		slider_ui(p, kCtlExposureSlider, {x, y, w, 28}, (st.pro.ev - st.pro.ev_min) / range, false, centre,
		          rgb(0xFFFFFF, 0.5f), live);
		y += 28 + 22;
	}
	// Switch list: top divider, 52-tall rows each with a bottom divider.
	{
		p.line_h(x, x + w, y, 1, tok::divider);
		y += 1;
		struct Row {
			int id;
			const char *label, *sub;
			bool on;
		} rows[3] = {{kCtlGrid, str::kGrid, nullptr, st.pro.grid},
		             {kCtlKeepOriginals, str::kKeep, str::kKeepSub, st.pro.keep_originals},
		             {kCtlDepthGuide, str::kGuide, nullptr, st.pro.depth_guide}};
		for (int i = 0; i < 3; i++) {
			const Row &r = rows[i];
			float rh = 52, cy = y + rh * 0.5f;
			float pr = press_anim(r.id).value(t);
			if (pr > 0) p.rrect({x - 8, y, w + 16, rh}, 8, rgb(0xFFFFFF, 0.05f * pr));
			if (r.sub) {
				float th = lh(15) + 2 + lh(12);
				p.text(x, cy - th * 0.5f, r.label, ts::row_label);
				p.text(x, cy - th * 0.5f + lh(15) + 2, r.sub, ts::row_sub);
			} else {
				p.text(x, cy - lh(15) * 0.5f, r.label, ts::row_label);
			}
			toggle(p, r.id, x + w - 50, cy - 15, r.on);
			if (live) p.hit(r.id, {x, y, w, rh});
			y += rh;
			if (i < 2) {
				p.line_h(x, x + w, y, 1, tok::divider);
				y += 1;
			}
		}
	}
	p.alpha = pa;
	p.ox = pox;
}

void Ui::Impl::paint_viewfinder(Painter &p, const State &st, double t)
{
	float W_ = W(), H_ = H();
	float pic_w = W_ - lay::kRail;
	Rect pic{0, 0, pic_w, H_};
	picture = {0, 0, pic_w * s, H_ * s};
	bool live = st.camera_status == CameraStatus::Live;

	if (st.pro.grid && live) {
		// Rule of thirds over the picture: 1 px, 28 % white.
		for (int i = 1; i <= 2; i++) {
			p.line_v(pic_w * (float)i / 3.0f - 0.5f, 0, H_, 1, tok::grid);
			p.line_h(0, pic_w, H_ * (float)i / 3.0f - 0.5f, 1, tok::grid);
		}
	}
	if (st.meter.visible && live) meter(p, st);
	reticle(p, st, t, pic);
	float chips_right = chips(p, st, lay::kEdge, lay::kChipTop);
	float chips_bottom = lay::kChipTop + lh(12) + 10;

	std::string hint = !st.viewer_tracked ? str::kHintViewerLost : st.can_focus ? str::kHintFocus : str::kHintDepth;
	if (hint_on.to > 0) last_hint = hint;
	pill(p, pic_w * 0.5f, H_ - 26, last_hint, hint_on.value(t));

	warning_card(p, st, pic_w, chips_right, chips_bottom);
	record_pill(p, st, pic_w);
	camera_card(p, st, pic);
	rail(p, st, t);
	pro_panel(p, st, t);
}

void Ui::Impl::paint_review(Painter &p, const State &st, double t)
{
	const ReviewState &rv = st.review;
	float W_ = W(), H_ = H();

	// Top bar: 72, scrim, padding 0 20, space-between.
	p.rrect({0, 0, W_, lay::kTopBar}, 0, tok::scrim);
	p.absorb({0, 0, W_, lay::kTopBar});
	float cy = lay::kTopBar * 0.5f;
	float back_w = 6 + 22 + 8 + text.measure(str::kCamera, ts::back) + 12;
	bool two_d = rv.show_2d || !st.viewer_tracked;
	TextStyle s3 = ts::chip3d;
	if (two_d) s3.color = tok::ink_dim;
	const char *dim = two_d ? str::k2D : str::k3D;
	float chip_w = text.measure(dim, s3) + 18;
	float when_w = text.measure(rv.when, ts::when), info_w = text.measure(rv.info, ts::info);
	float centre_w = chip_w + 10 + when_w + 10 + info_w;
	float b2d_w = std::max(44.0f, text.measure(str::k2D, ts::small_button) + 24);
	float right_w = b2d_w + 6 + 44;
	float free = W_ - 40 - back_w - centre_w - right_w;
	{
		Rect b{20, cy - 22, back_w, 44};
		float pr = press_anim(kCtlBack).value(t);
		if (pr > 0) p.rrect(b, 12, rgb(0xFFFFFF, 0.12f * pr));
		p.icon(Icon::Back, b.x + 6, cy - 11, 22, tok::ink);
		p.text(b.x + 36, cy - lh(15) * 0.5f, str::kCamera, ts::back);
		p.hit(kCtlBack, b);
	}
	{
		float x = 20 + back_w + std::max(0.0f, free * 0.5f);
		float ch = lh(12) + 10;
		p.rrect({x, cy - ch * 0.5f, chip_w, ch}, 6, two_d ? tok::scrim_light : tok::ink);
		p.text(x + 9, cy - ch * 0.5f + 5, dim, s3);
		x += chip_w + 10;
		// texts share a baseline (align-items: center on equal-ascent boxes)
		p.text(x, cy - lh(15) * 0.5f, rv.when, ts::when);
		x += when_w + 10;
		p.text(x, cy - lh(13) * 0.5f, rv.info, ts::info);
	}
	{
		float x = W_ - 20 - right_w;
		Rect b{x, cy - 22, b2d_w, 44};
		float pr = press_anim(kCtlToggle2D).value(t);
		p.rrect(b, 12, rv.show_2d ? tok::ink : rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		TextStyle bs = ts::small_button;
		if (rv.show_2d) bs.color = tok::ground;
		float tw = text.measure(str::k2D, bs);
		p.text(b.x + (b.w - tw) * 0.5f, cy - lh(13) * 0.5f, str::k2D, bs);
		p.hit(kCtlToggle2D, b);
		Rect d{x + b2d_w + 6, cy - 22, 44, 44};
		pr = press_anim(kCtlDelete).value(t);
		p.rrect(d, 12, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(Icon::Trash, d.x + 12, d.y + 12, 20, tok::ink);
		p.hit(kCtlDelete, d);
	}

	// Bottom bar: bg .78, padding 18 24, gap 36: [slider][slider][actions].
	float col_h = lh(14) + 8 + 28;
	float bar_h = 36 + std::max(52.0f, col_h);
	float by = H_ - bar_h;
	p.rrect({0, by, W_, bar_h}, 0, tok::scrim_rec);
	p.absorb({0, by, W_, bar_h});
	float bcy = by + bar_h * 0.5f;
	float bd = border(1.5f);
	float player_w = bd * 2 + 18 + 20 + 8 + text.measure(str::kOpenInPlayer, ts::action) + 18;
	float gallery_w = 20 + 20 + 8 + text.measure(str::kPostToGallery, ts::primary) + 20;
	float actions_w = player_w + 10 + gallery_w;
	bool first_col = rv.is_video || rv.has_depth_map;
	int ncol = first_col ? 2 : 1;
	float col_w = (W_ - 48 - actions_w - 36.0f * (float)ncol) / (float)ncol;
	float x = 24, ytop = bcy - col_h * 0.5f;
	if (first_col) {
		if (rv.is_video) {
			double pos = rv.position * rv.duration_s;
			if (drag_ctl == kCtlScrubSlider) pos = drag_value * rv.duration_s;
			std::string v = format_clock(pos) + " / " + format_clock(rv.duration_s);
			slider_header(p, x, ytop, col_w, str::kClip, v, ts::review_section, ts::review_value);
			slider_ui(p, kCtlScrubSlider, {x, ytop + lh(14) + 8, col_w, 28}, rv.position, true, -1, tok::clear);
		} else {
			float b = drag_ctl == kCtlBlurSlider ? drag_value : rv.blur;
			const char *lvl = b <= 0.005f ? str::kBlurOff : b <= 0.5f ? str::kBlurSoft : b <= 0.8f ? str::kBlurMedium : str::kBlurStrong;
			TextStyle vs = ts::review_value;
			vs.color = tok::accent;
			slider_header(p, x, ytop, col_w, str::kBlur, lvl, ts::review_section, vs);
			slider_ui(p, kCtlBlurSlider, {x, ytop + lh(14) + 8, col_w, 28}, rv.blur, true, -1, tok::clear);
		}
		x += col_w + 36;
	}
	{
		float v = drag_ctl == kCtlReviewPlaneSlider ? drag_value : rv.depth_plane;
		bool as_shot = std::abs(v - rv.depth_plane_as_shot) < 0.002f;
		std::string val = as_shot ? std::string(str::kAsShot) + str::kDot + format_distance(rv.depth_plane_m)
		                          : format_distance(rv.depth_plane_m);
		slider_header(p, x, ytop, col_w, str::kDepthPlane, val, ts::review_section, ts::review_value);
		slider_ui(p, kCtlReviewPlaneSlider, {x, ytop + lh(14) + 8, col_w, 28}, rv.depth_plane, false,
		          rv.depth_plane_as_shot, tok::accent);
		x += col_w + 36;
	}
	{
		Rect b{x, bcy - 26, player_w, 52};
		float pr = press_anim(kCtlOpenInPlayer).value(t);
		p.rrect(b, 14, rgb(0xFFFFFF, 0.10f * pr), rgb(0xFFFFFF, 0.55f), 1.5f);
		p.icon(Icon::Player, b.x + bd + 18, bcy - 10, 20, tok::ink);
		p.text(b.x + bd + 18 + 28, bcy - lh(15) * 0.5f, str::kOpenInPlayer, ts::action);
		p.hit(kCtlOpenInPlayer, b);
		Rect g{x + player_w + 10, bcy - 26, gallery_w, 52};
		pr = press_anim(kCtlPostToGallery).value(t);
		p.rrect(g, 14, tok::ink);
		if (pr > 0) p.rrect(g, 14, rgb(0x0B0C0F, 0.12f * pr));
		p.icon(Icon::Upload, g.x + 20, bcy - 10, 20, tok::ground);
		p.text(g.x + 48, bcy - lh(15) * 0.5f, str::kPostToGallery, ts::primary);
		p.hit(kCtlPostToGallery, g);
	}

	picture = {0, lay::kTopBar * s, W_ * s, (by - lay::kTopBar) * s};
	// "Saved sharp..." pill: left 24, 24 under the top bar.
	float ha = review_hint_on.value(t);
	if (ha > 0) {
		const char *h = rv.is_video ? str::kReviewHintVideo : str::kReviewHintStill;
		float pa = p.alpha;
		p.alpha *= ha;
		float tw = text.measure(h, ts::hint), ph = lh(13) + 16;
		p.rrect({24, lay::kTopBar + 24, tw + 28, ph}, ph * 0.5f, tok::scrim_light);
		p.text(24 + 14, lay::kTopBar + 24 + 8, h, ts::hint);
		p.alpha = pa;
	}
}

void Ui::Impl::paint(Painter &p, const State &st, double t)
{
	if (st.screen == Screen::Review)
		paint_review(p, st, t);
	else
		paint_viewfinder(p, st, t);
}

// ─── Public API ────────────────────────────────────────────────────────────

Ui::Ui() : m_(new Impl()) {}
Ui::~Ui() { delete m_; }

void Ui::set_viewport(int w, int h, float density)
{
	density = density > 0 ? density : 1.0f;
	if (w == m_->w && h == m_->h && density == m_->s) return;
	if (density != m_->s) {
		// new pixel sizes: drop every cached raster
		m_->atlas.reset();
		m_->text.reset_cache();
		m_->icons.reset_cache();
	}
	m_->w = w;
	m_->h = h;
	m_->s = density;
	m_->text.set_scale(density);
}

void Ui::touch(const TouchEvent &e) { m_->queue.push_back(e); }

const DrawList &Ui::update(const State &st, double t)
{
	Impl &m = *m_;
	m.now = t;
	for (const TouchEvent &e : m.queue) m.process_touch(e, st);
	m.queue.clear();
	m.animate(st, t);
	for (int attempt = 0; attempt < 2; attempt++) {
		m.dl.width = m.w;
		m.dl.height = m.h;
		m.dl.prims.clear();
		Painter p(m.dl, m.atlas, m.text, m.icons, m.s);
		m.paint(p, st, t);
		m.hits = std::move(p.hits);
		if (!p.atlas_full) break;
		m.atlas.reset();
		m.text.reset_cache();
		m.icons.reset_cache();
	}
	return m.dl;
}

std::vector<Intent> Ui::take_intents()
{
	std::vector<Intent> out;
	out.swap(m_->intents);
	return out;
}

void Ui::settle() { m_->settle_next = true; }

AtlasView Ui::atlas() const { return m_->atlas.view(); }
void Ui::clear_atlas_dirty() { m_->atlas.clear_dirty(); }
Rect Ui::picture_rect() const { return m_->picture; }
int Ui::hit_test(float x, float y) const { return m_->hit_test(x, y); }

bool Ui::control_rect(int id, Rect *out) const
{
	for (auto it = m_->hits.rbegin(); it != m_->hits.rend(); ++it) {
		if (it->id == id && it->kind != HitKind::Absorb) {
			*out = it->r;
			return true;
		}
	}
	return false;
}

}  // namespace camui
