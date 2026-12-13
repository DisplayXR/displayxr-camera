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

std::string format_clip_target(double seconds)
{
	char b[32];
	const double r = std::round(seconds * 10.0) / 10.0;
	if (std::fabs(r - std::round(r)) < 1e-9)
		std::snprintf(b, sizeof b, "%.0f s", r);
	else
		std::snprintf(b, sizeof b, "%.1f s", r);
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
const char *kWaitingPermission = "Waiting for camera permission.", *kAllow = "Allow camera";
const char *kProControls = "Pro controls";
const char *kFocus = "FOCUS", *kDepthPlane = "DEPTH PLANE", *kExposure = "EXPOSURE";
const char *kLinked = "Linked", *kLock = "Lock", *kManual = "Manual";
const char *kFollow = "Follow subject", *kHold = "Hold", *kAuto = "Auto", *kHeld = "Held";
const char *kMinFocus = "11 cm", *kInf = "\xE2\x88\x9E";
const char *kRelNear = "Near", *kRelFar = "Far";
const char *kCapLinked = "Focus follows the depth plane";
const char *kCapLock = "Focus held";
const char *kCapManual = "Depth plane follows the focus";
const char *kGrid = "Grid", *kKeep = "Keep originals", *kKeepSub = "Also save the unprocessed pair";
const char *kGuide = "Depth guide";
const char *kPhotoSize = "PHOTO SIZE", *kVideoSize = "VIDEO SIZE";
const char *kSizeFull = "Full", *kSizeFast = "Fast", *kSizeSmooth = "Smooth";
const char *kCapPhotoFull = "Full resolution, takes a few seconds";
const char *kCapPhotoFast = "Viewfinder resolution, saved at once";
const char *kCapVideoFull = "Most detail";
const char *kCapVideoSmooth = "Smoother in low light";
const char *kCamera = "Camera";
const char *kBlur = "BACKGROUND BLUR", *kClip = "CLIP", *kAsShot = "As shot";
const char *kBlurOff = "Off", *kBlurSoft = "Soft", *kBlurMedium = "Medium", *kBlurStrong = "Strong";
const char *kOpenInPlayer = "Open in Player", *kPostToGallery = "Post to Gallery";
const char *kReviewHintStill = "Saved sharp. Blur and depth are adjustable and never change the original.";
const char *kReviewHintVideo = "Saved as shot. Depth is adjustable and never changes the original.";
const char *kReviewHintNoBlur = "Saved as shot. Depth is adjustable and never changes the original.";
const char *kAdjusted = "Adjusted", *kLoading = "Loading\xE2\x80\xA6";
const char *kDeletePhoto = "Delete this photo?", *kDeleteClip = "Delete this clip?";
const char *kDeleteWhere = "It is removed from the camera and from the gallery.";
const char *kDelete = "Delete", *kCancel = "Cancel";
const char *kSourceTitle = "Cameras", *kRescan = "Look again", *kNoSources = "No camera found";
const char *kMicTitle = "Microphone", *kMicNote = "Open only while you record a video";
const char *kLayoutTitle = "LEFT AND RIGHT", *kLayoutAuto = "Auto", *kLayoutHalf = "Half", *kLayoutFull = "Full";
const char *kLayoutCaption = "Half: each eye is squeezed to half its width";
const char *kSwapEyes = "Swap left and right";
}  // namespace str

// ─── Text styles (docs/UI.md "Type") ───────────────────────────────────────

namespace ts {
const TextStyle chip3d{12, 700, 0.04f, tok::ground};
const TextStyle chip{12, 500, 0, tok::ink};
const TextStyle seg_rail_on{12, 700, 0.06f, tok::ground, false};
const TextStyle seg_rail_off{12, 600, 0.06f, tok::ink, false};
const TextStyle shape{12, 700, 0, tok::ink, false};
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
constexpr float kRail = 132, kRound = 48, kShutter = 84;  // the rail's paddings / gaps: RailLayout stages
constexpr float kEdge = 28, kChipTop = 24, kChipGap = 8;
constexpr float kMeterH = 420, kMeterW = 6;
constexpr float kReticle = 140, kArm = 26, kBracket = 2.5f;
constexpr float kPanelW = 340, kPanelGap = 16, kPanelPad = 22;
constexpr float kTopBar = 72;
constexpr float kSlop = 8;  // drag slop
constexpr double kDoubleTap = 0.30, kTapMax = 0.50;
constexpr double kReticleIdle = 2.0;
}  // namespace lay

// ─── Geometry helpers ──────────────────────────────────────────────────────

namespace {
bool overlaps(const Rect &a, const Rect &b, float inflate = 0)
{
	return a.x - inflate < b.x + b.w && b.x - inflate < a.x + a.w && a.y - inflate < b.y + b.h &&
	       b.y - inflate < a.y + a.h;
}
struct Pt {
	float x = 0, y = 0;
};
}  // namespace

// The viewfinder's arrangement for one surface: where the rail is, how
// compact it has to be, and where each rail control sits. Landscape puts the
// rail on the right edge; portrait (height > width) on the bottom edge
// (docs/UI.md "Phone"). Compaction stages, applied in order until the rail's
// contents fit its length (nothing overlaps, every target stays >= 44 dp):
//   0  the approved layout: padding 24, gaps 22, 60 dp thumbnail
//   1  padding and gaps 12
//   2  thumbnail 48
//   3  the pro button leaves the rail for the picture's top-right corner
//   4  the thumbnail leaves the rail for the picture's bottom-right corner
//   5  the picture shape button (when there is one) leaves the rail too, for
//      the picture's right edge under the pro button
struct RailLayout {
	bool portrait = false;
	int stage = 0;
	Rect rail, pic;
	float pad = 24, gap = 22, thumb = 60;
	bool pro_in_rail = true, thumb_in_rail = true;
	Rect pro, thumb_r;
	bool has_shape = false, shape_in_rail = true;
	Pt shape;           // the picture shape button (48 round), after the pro button
	Rect seg;           // segmented mode switch container
	float seg_bw = 0;   // one segment button's length along the switch
	Pt shutter_idle, shutter_rec, flip, pwr, pause;
};

// ─── Impl ──────────────────────────────────────────────────────────────────

struct Ui::Impl {
	int w = 0, h = 0;
	float s = 1;
	Atlas atlas{2048};
	Text text;
	Icons icons;
	DrawList dl;
	std::vector<Hit> hits;  // the last frame's, in paint order
	std::vector<TextRunRec> runs;
	Rect picture;           // px
	std::vector<TouchEvent> queue;
	std::vector<Intent> intents;
	bool settle_next = true;
	double now = 0;

	// gesture (one tracked pointer)
	bool g_active = false;
	int g_pointer = 0;
	float g_x0 = 0, g_y0 = 0;
	double g_t0 = 0, g_seen = 0;
	int g_target = 0;  // control id, -1 picture, -2 chrome
	HitKind g_kind = HitKind::Button;
	bool g_moved = false, g_multi = false;
	float g_tx0 = 0, g_tx1 = 0;
	bool g_scroll_ok = false, g_scrolling = false;
	float g_scroll0 = 0;
	double last_tap_t = -1e9;
	float last_tap_x = 0, last_tap_y = 0;
	int pressed = 0;
	int drag_ctl = 0;
	float drag_value = 0;
	float drag_orig = 0;          // intent value before the drag (Cancel restores it)
	int drag_orig_focus = -1;     // focus mode to restore when the drag switched it
	float pro_scroll = 0, pro_scroll_max = 0;  // dp

	// motion
	Anim source_open;
	Anim pro_open, rec_on, video, warn_on, reticle_on, reticle_pop, hint_on, review_hint_on, card_on, thumb_pop, busy_on;
	uint32_t thumb_serial = 0;
	bool thumb_serial_seen = false;
	bool busy_seen = false;
	double busy_since = 0;
	std::unordered_map<int, Anim> press;   // per control
	std::unordered_map<int, Anim> toggles; // switch knobs / segment highlights
	uint32_t reticle_serial = 0;
	bool reticle_visible = false;
	double reticle_t0 = -1e9;
	Warning last_warning = Warning::TooNear;
	CameraStatus last_status = CameraStatus::Paused;
	std::string last_card_message, last_card_action;  // host overrides, latched with last_status
	bool last_card_action_hidden = false;
	std::string last_hint;
	float last_rx = 0.5f, last_ry = 0.5f;

	// per-frame layout facts shared by the pieces
	RailLayout L;
	std::vector<Rect> chip_rects;  // dp
	float chips_bottom = 0;
	Rect meter_rect, reticle_rect, rec_pill_rect, panel_rect;
	bool reticle_shown = false, rec_shown = false;

	Impl()
	{
		pro_open.dur = 0.18f;
		source_open.dur = 0.16f;
		rec_on.dur = 0.18f;
		video.dur = 0.15f;
		warn_on.dur = 0.16f;
		reticle_on.dur = 0.15f;
		reticle_pop.dur = 0.15f;
		hint_on.dur = 0.15f;
		review_hint_on.dur = 0.15f;
		card_on.dur = 0.16f;
		thumb_pop.dur = 0.18f;
		thumb_pop.snap(1.0f);
		busy_on.dur = 0.18f;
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

	int hit_test(float x, float y, const Hit **out = nullptr) const
	{
		for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
			if (it->r.contains(x, y)) {
				if (out) *out = &*it;
				return (it->kind == HitKind::Absorb || it->kind == HitKind::Scroll) ? -2 : it->id;
			}
		}
		if (out) *out = nullptr;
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
	float slider_value_now(int id, const State &st) const;
	void cancel_gesture();
	void start_gesture(const TouchEvent &e, const State &st);
	void process_touch(const TouchEvent &e, const State &st);
	void animate(const State &st, double t);
	void paint(Painter &p, const State &st, double t);
	void paint_viewfinder(Painter &p, const State &st, double t);
	void paint_review(Painter &p, const State &st, double t);
	void review_overlays(Painter &p, const ReviewState &rv, double t, Rect pic);

	RailLayout rail_layout(const State &st) const;
	void chips(Painter &p, const State &st, float x, float y, float limit);
	void meter(Painter &p, const State &st);
	void reticle(Painter &p, const State &st, double t, Rect pic);
	void pill(Painter &p, float cx, float bottom, const std::string &text, float alpha, float max_w);
	void warning_card(Painter &p, const State &st);
	void record_pill(Painter &p, const State &st);
	void camera_card(Painter &p, const State &st, Rect pic);
	void rail(Painter &p, const State &st, double t);
	void pro_panel(Painter &p, const State &st, double t);
	float pro_content(Painter &p, const State &st, float x, float y, float w, bool live);
	void source_panel(Painter &p, const State &st, double t);
	float slider_ui(Painter &p, int id, Rect r, float value, bool fill, float mark, Color mark_color, bool enabled = true);
	void segmented(Painter &p, Rect r, const char *const *labels, const int *ids, int n, int selected,
	               float radius_outer, float radius_inner, Color bg);
	void toggle(Painter &p, int id, float x, float y, bool on);
	void slider_header(Painter &p, float x, float y, float w, const char *label, const std::string &value,
	                   const TextStyle &ls, const TextStyle &vs);

	float lh(float size) const { return text.line_height(size); }
	// A border width as laid out: whole device pixels, min 1 (1.5 dp is
	// 1 px at 1x, 3 px at 2x), matching what the Painter strokes.
	float border(float dp) const { return std::max(1.0f, std::floor(dp * s + 0.001f)) / s; }
	std::string fit(const std::string &str, const TextStyle &st, float max_w) const
	{
		return text.ellipsize(str, st, max_w);
	}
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
	case kCtlPhotoFull: emit(IntentKind::SetPhotoSize, (float)PhotoSize::Full); break;
	case kCtlPhotoFast: emit(IntentKind::SetPhotoSize, (float)PhotoSize::Fast); break;
	case kCtlVideoFull: emit(IntentKind::SetVideoSize, (float)VideoSize::Full); break;
	case kCtlVideoSmooth: emit(IntentKind::SetVideoSize, (float)VideoSize::Smooth); break;
	case kCtlShape: emit(IntentKind::SetPictureShape, st.shape_fill ? 0.0f : 1.0f); break;
	case kCtlWarningAction: emit(IntentKind::WarningAction); break;
	case kCtlCameraCardAction: emit(IntentKind::CameraCardAction); break;
	case kCtlBack: emit(IntentKind::Back); break;
	case kCtlToggle2D: emit(IntentKind::Toggle2D, st.review.show_2d ? 0.0f : 1.0f); break;
	case kCtlDelete: emit(IntentKind::Delete); break;
	case kCtlOpenInPlayer: emit(IntentKind::OpenInPlayer); break;
	case kCtlPostToGallery: emit(IntentKind::PostToGallery); break;
	case kCtlReviewPrev: emit(IntentKind::ReviewPrev); break;
	case kCtlReviewNext: emit(IntentKind::ReviewNext); break;
	case kCtlPlayPause: emit(IntentKind::PlayPause); break;
	case kCtlDeleteConfirm: emit(IntentKind::ConfirmDelete); break;
	case kCtlDeleteCancel: emit(IntentKind::CancelDelete); break;
	case kCtlSource: emit(IntentKind::SetSourceOpen, st.source.open ? 0.0f : 1.0f); break;
	case kCtlSourceClose: emit(st.source.mic_open ? IntentKind::SetMicOpen : IntentKind::SetSourceOpen, 0); break;
	case kCtlMicrophone: emit(IntentKind::SetMicOpen, 1); break;
	case kCtlSourceRescan: emit(IntentKind::RescanSources); break;
	case kCtlLayoutAuto: emit(IntentKind::SetSourceLayout, 0); break;
	case kCtlLayoutHalf: emit(IntentKind::SetSourceLayout, 1); break;
	case kCtlLayoutFull: emit(IntentKind::SetSourceLayout, 2); break;
	case kCtlSwapEyes: emit(IntentKind::SetSwapEyes, st.source.swap_eyes ? 0.0f : 1.0f); break;
	default:
		if (const auto &items = st.source.mic_open ? st.source.mics : st.source.items;
		    id >= kCtlSourceItem0 && id < kCtlSourceItem0 + (int)items.size() && !items[(size_t)(id - kCtlSourceItem0)].blocked)
			emit(st.source.mic_open ? IntentKind::SelectMic : IntentKind::SelectSource, (float)(id - kCtlSourceItem0));
		break;
	}
}

static IntentKind slider_kind(int id)
{
	switch (id) {
	case kCtlFocusSlider: return IntentKind::SetFocusDistance;
	case kCtlExposureSlider: return IntentKind::SetExposure;
	case kCtlBlurSlider: return IntentKind::SetBlur;
	case kCtlReviewPlaneSlider: return IntentKind::SetReviewDepthPlane;
	default: return IntentKind::Scrub;
	}
}

// The value a slider's intent carries before any drag (what Cancel restores).
float Ui::Impl::slider_value_now(int id, const State &st) const
{
	switch (id) {
	case kCtlFocusSlider: return st.pro.focus_m;
	case kCtlExposureSlider: return st.pro.ev;
	case kCtlBlurSlider: return st.review.blur;
	case kCtlReviewPlaneSlider: return st.review.depth_plane;
	default: return st.review.position;
	}
}

void Ui::Impl::slider(int id, float t, Phase ph, const State &st)
{
	t = std::min(1.0f, std::max(0.0f, t));
	switch (id) {
	case kCtlFocusSlider:
		if (ph == Phase::Begin && st.pro.focus_mode != FocusMode::Manual) {
			drag_orig_focus = (int)st.pro.focus_mode;
			emit(IntentKind::SetFocusMode, (float)FocusMode::Manual);
		}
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

// End the tracked gesture without committing anything: a slider drag
// reports Phase::Cancel with its value from before the drag.
void Ui::Impl::cancel_gesture()
{
	if (g_active && drag_ctl) {
		emit(slider_kind(drag_ctl), drag_orig, Phase::Cancel);
		if (drag_ctl == kCtlFocusSlider && drag_orig_focus >= 0)
			emit(IntentKind::SetFocusMode, (float)drag_orig_focus);
	}
	g_active = false;
	g_multi = false;
	g_scrolling = false;
	drag_ctl = 0;
	drag_orig_focus = -1;
	pressed = 0;
}

void Ui::Impl::start_gesture(const TouchEvent &e, const State &st)
{
	const Hit *hit = nullptr;
	int id = hit_test(e.x, e.y, &hit);
	g_active = true;
	g_pointer = e.pointer_id;
	g_x0 = e.x;
	g_y0 = e.y;
	g_t0 = e.t;
	g_seen = e.t;
	g_target = id;
	g_moved = false;
	g_multi = false;
	g_kind = hit ? hit->kind : HitKind::Absorb;
	g_scroll_ok = hit && (hit->in_scroll || hit->kind == HitKind::Scroll) && hit->kind != HitKind::Slider;
	g_scrolling = false;
	g_scroll0 = pro_scroll;
	drag_orig_focus = -1;
	if (id > 0 && g_kind == HitKind::Slider) {
		g_tx0 = hit->x0;
		g_tx1 = hit->x1;
		drag_ctl = id;
		drag_orig = slider_value_now(id, st);
		slider(id, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::Begin, st);
	} else if (id > 0) {
		pressed = id;
	}
}

void Ui::Impl::process_touch(const TouchEvent &e, const State &st)
{
	if (e.type == TouchType::Cancel) {
		// ACTION_CANCEL ends the whole gesture, whichever pointer it names.
		cancel_gesture();
		return;
	}
	if (e.type == TouchType::Down) {
		if (g_active) {
			bool same = e.pointer_id == g_pointer;              // its Up was lost
			bool stale = e.t - g_seen > 2.0 || e.t < g_seen;    // not seen for 2 s, or the clock jumped back
			if (same || stale) {
				cancel_gesture();
			} else {
				// A second finger: no tap, no button press from this gesture
				// (a pinch must not focus); a slider drag carries on.
				g_multi = true;
				pressed = 0;
				return;
			}
		}
		start_gesture(e, st);
		return;
	}
	if (!g_active || e.pointer_id != g_pointer) return;  // other fingers' moves / lifts
	g_seen = e.t;
	float dx = e.x - g_x0, dy = e.y - g_y0;
	if (std::hypot(dx, dy) > lay::kSlop * s) g_moved = true;
	if (e.type == TouchType::Move) {
		if (drag_ctl) {
			slider(drag_ctl, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::Change, st);
		} else if (g_scroll_ok && (g_scrolling || std::abs(dy) > lay::kSlop * s)) {
			g_scrolling = true;
			pressed = 0;
			pro_scroll = std::min(pro_scroll_max, std::max(0.0f, g_scroll0 - dy / s));
		} else if (pressed && hit_test(e.x, e.y) != pressed) {
			pressed = 0;  // slid off the control: the press is cancelled
		}
		return;
	}
	// Up of the tracked pointer
	if (drag_ctl) {
		slider(drag_ctl, (e.x - g_tx0) / std::max(1.0f, g_tx1 - g_tx0), Phase::End, st);
	} else if (g_scrolling || g_multi) {
		// a scroll or a pinch: no tap
	} else if (pressed && hit_test(e.x, e.y) == pressed) {
		fire(pressed, st);
	} else if (g_target == -1 && st.screen == Screen::Review && !st.review.confirm_delete &&
	           std::abs(dx) >= 64.0f * s && std::abs(dx) > 1.5f * std::abs(dy) && e.t - g_t0 >= 0 && e.t - g_t0 <= 1.0) {
		// Review: a horizontal swipe on the picture steps through the captures
		// (right to left = the older one, as in a gallery).
		if (dx < 0 && st.review.has_next) emit(IntentKind::ReviewNext, 1);
		if (dx > 0 && st.review.has_prev) emit(IntentKind::ReviewPrev, 1);
	} else if (g_target == -1 && !g_moved && st.screen == Screen::Viewfinder && st.source.available && st.source.open) {
		emit(IntentKind::SetSourceOpen, 0);  // a tap beside the open picker closes it, and does nothing else
	} else if (g_target == -1 && !g_moved && e.t - g_t0 <= lay::kTapMax && picture.w > 0 && picture.h > 0) {
		float nx = (e.x - picture.x) / picture.w, ny = (e.y - picture.y) / picture.h;
		double dt = e.t - last_tap_t;  // negative: the clock went back, "long ago"
		bool dbl = dt >= 0 && dt <= lay::kDoubleTap && std::hypot(e.x - last_tap_x, e.y - last_tap_y) <= 48.0f * s;
		emit(dbl ? IntentKind::DoubleTapPicture : IntentKind::TapPicture, 0, Phase::None, nx, ny);
		last_tap_t = dbl ? -1e9 : e.t;
		last_tap_x = e.x;
		last_tap_y = e.y;
	}
	g_active = false;
	g_multi = false;
	g_scrolling = false;
	drag_ctl = 0;
	drag_orig_focus = -1;
	pressed = 0;
}

// ─── Motion ────────────────────────────────────────────────────────────────

void Ui::Impl::animate(const State &st, double t)
{
	bool vf = st.screen == Screen::Viewfinder;
	bool live = st.camera_status == CameraStatus::Live;
	bool open = vf && st.pro.open && st.rec == RecState::Idle;
	if (!open && pro_open.to > 0) pro_scroll = 0;  // a re-opened panel starts at the top
	pro_open.set(open ? 1.0f : 0.0f, t);
	source_open.set(vf && st.source.available && st.source.open && st.rec == RecState::Idle ? 1.0f : 0.0f, t);
	rec_on.set(st.rec != RecState::Idle ? 1.0f : 0.0f, t);
	video.set(st.mode == Mode::Video ? 1.0f : 0.0f, t);
	if (st.warning.kind != Warning::None) last_warning = st.warning.kind;
	warn_on.set(vf && live && st.warning.kind != Warning::None ? 1.0f : 0.0f, t);
	bool busy = vf && !live && st.camera_busy;
	if (!live && !busy) {
		last_status = st.camera_status;
		last_card_message = st.camera_message;
		last_card_action = st.camera_action;
		last_card_action_hidden = st.camera_action_hidden;
	}
	card_on.set(vf && !live && !busy ? 1.0f : 0.0f, t);
	// Starting / switching: no card. The dots only after a moment, so a
	// switch that takes a few frames shows nothing.
	if (busy && !busy_seen) busy_since = t;
	busy_seen = busy;
	busy_on.set(busy && t - busy_since >= 0.25 ? 1.0f : 0.0f, t);

	bool hint = vf && (!st.notice.empty() ||
	                   (live && (!st.viewer_tracked || (st.hint_visible && st.rec == RecState::Idle && !st.pro.open &&
	                                                    st.warning.kind == Warning::None))));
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

	// A new capture's thumbnail pops once (not the one the session starts with).
	if (thumb_serial_seen && st.thumbnail_serial != thumb_serial && st.thumbnail_available) {
		thumb_pop.snap(1.14f);
		thumb_pop.set(1.0f, t);
	}
	thumb_serial = st.thumbnail_serial;
	thumb_serial_seen = true;

	for (int id = 1; id < kCtlCount; id++) {
		if (id == pressed)
			press_anim(id).set(1.0f, t);
		else if (press.count(id))
			press_anim(id).set(0.0f, t);
	}

	if (settle_next) {
		for (Anim *a : {&source_open, &pro_open, &rec_on, &video, &warn_on, &reticle_on, &reticle_pop, &hint_on, &review_hint_on,
		                &card_on, &thumb_pop, &busy_on})
			a->snap(a->to);
		for (auto &kv : press) kv.second.snap(kv.second.to);
		for (auto &kv : toggles) kv.second.snap(kv.second.to);
		settle_next = false;
	}
}

// ─── Rail layout ───────────────────────────────────────────────────────────

RailLayout Ui::Impl::rail_layout(const State &st) const
{
	// No flip button (a one-facing device): the idle group is the mode switch
	// and the shutter only, centred the same way.
	const float flip_len = st.can_flip ? lay::kRound : 0.0f;
	RailLayout r;
	r.has_shape = !st.shape_label.empty();
	float W_ = W(), H_ = H();
	r.portrait = H_ > W_;
	r.rail = r.portrait ? Rect{0, H_ - lay::kRail, W_, lay::kRail} : Rect{W_ - lay::kRail, 0, lay::kRail, H_};
	r.pic = r.portrait ? Rect{0, 0, W_, H_ - lay::kRail} : Rect{0, 0, W_ - lay::kRail, H_};
	r.seg_bw = std::max(text.measure(str::kPhoto, ts::seg_rail_on), text.measure(str::kVideo, ts::seg_rail_off)) + 28;
	float len = r.portrait ? W_ : H_;
	// the mode switch's length along the rail: vertical in landscape,
	// horizontal in portrait
	float seg_len = r.portrait ? 4 + r.seg_bw + 4 + r.seg_bw + 4 : 4 + 44 + 4 + 44 + 4;
	// No mode switch (a host that cannot record): the group starts at the shutter.
	const bool seg = st.can_record;
	if (!seg) seg_len = 0;

	struct Stage {
		float pad, gap, thumb;
		bool pro_in, thumb_in, shape_in;
	} stages[6] = {{24, 22, 60, true, true, true},   {12, 12, 60, true, true, true},
	               {12, 12, 48, true, true, true},   {12, 12, 48, false, true, true},
	               {12, 12, 48, false, false, true}, {12, 12, 48, false, false, false}};
	for (int i = 0; i < 6; i++) {
		const Stage &sg = stages[i];
		float group = std::max(seg_len + (seg ? sg.gap : 0.0f) + lay::kShutter + (st.can_flip ? sg.gap + flip_len : 0.0f),
		                       lay::kRound + sg.gap + lay::kShutter + sg.gap + lay::kRound);
		float need = 2 * sg.pad + (sg.pro_in ? lay::kRound + sg.gap : 0) + (r.has_shape && sg.shape_in ? lay::kRound + sg.gap : 0) +
		             group + (sg.thumb_in ? sg.gap + sg.thumb : 0);
		r.stage = i;
		r.pad = sg.pad;
		r.gap = sg.gap;
		r.thumb = sg.thumb;
		r.pro_in_rail = sg.pro_in;
		r.thumb_in_rail = sg.thumb_in;
		r.shape_in_rail = sg.shape_in;
		if (need <= len) break;
	}

	// Positions along the rail ("main") and across it ("cross" centre).
	float cross = r.portrait ? r.rail.y + lay::kRail * 0.5f : r.rail.x + lay::kRail * 0.5f;
	auto at = [&](float main_centre) {
		return r.portrait ? Pt{main_centre, cross} : Pt{cross, main_centre};
	};
	float a = r.pad + (r.pro_in_rail ? lay::kRound + r.gap : 0);
	float b = len - r.pad - (r.thumb_in_rail ? r.thumb + r.gap : 0);
	const float seg_gap = seg ? r.gap : 0.0f;
	float g_idle = seg_len + seg_gap + lay::kShutter + (st.can_flip ? r.gap + flip_len : 0.0f);
	float g_rec = lay::kRound + r.gap + lay::kShutter + r.gap + lay::kRound;
	// Stage 0 is the mock-up's space-between: the group centred between the
	// pro button and the thumbnail.
	float s_idle = a - (r.pro_in_rail ? r.gap : 0) + ((b + (r.thumb_in_rail ? r.gap : 0)) - (a - (r.pro_in_rail ? r.gap : 0)) - g_idle) * 0.5f;
	if (r.has_shape && r.shape_in_rail) {
		// The shape button follows the pro button. The group keeps the
		// mock-up's place while a gap is left before it; else it is centred
		// in what the button leaves.
		float c0 = r.pad + (r.pro_in_rail ? lay::kRound + r.gap : 0);
		r.shape = at(c0 + lay::kRound * 0.5f);
		float lo = c0 + lay::kRound, hi = b + (r.thumb_in_rail ? r.gap : 0);
		if (s_idle < lo + r.gap) s_idle = std::max(lo + r.gap, lo + (hi - lo - g_idle) * 0.5f);
	}
	float s_rec = a - (r.pro_in_rail ? r.gap : 0) + ((b + (r.thumb_in_rail ? r.gap : 0)) - (a - (r.pro_in_rail ? r.gap : 0)) - g_rec) * 0.5f;
	if (r.portrait) {
		r.seg = {s_idle, cross - 26, seg_len, 52};
	} else {
		float sw = r.seg_bw + 8;
		r.seg = {cross - sw * 0.5f, s_idle, sw, seg_len};
	}
	r.shutter_idle = at(s_idle + seg_len + seg_gap + lay::kShutter * 0.5f);
	r.flip = at(s_idle + seg_len + seg_gap + lay::kShutter + r.gap + lay::kRound * 0.5f);
	r.pwr = at(s_rec + lay::kRound * 0.5f);
	r.shutter_rec = at(s_rec + lay::kRound + r.gap + lay::kShutter * 0.5f);
	r.pause = at(s_rec + lay::kRound + r.gap + lay::kShutter + r.gap + lay::kRound * 0.5f);

	if (r.pro_in_rail) {
		Pt c = at(r.pad + lay::kRound * 0.5f);
		r.pro = {c.x - 24, c.y - 24, 48, 48};
	} else {
		r.pro = {r.pic.x + r.pic.w - 16 - 48, r.pic.y + 16, 48, 48};
	}
	if (r.has_shape && !r.shape_in_rail) r.shape = {r.pro.x + 24, r.pro.y + 48 + 12 + 24};
	if (r.thumb_in_rail) {
		Pt c = at(len - r.pad - r.thumb * 0.5f);
		r.thumb_r = {c.x - r.thumb * 0.5f, c.y - r.thumb * 0.5f, r.thumb, r.thumb};
	} else {
		r.thumb_r = {r.pic.x + r.pic.w - 16 - r.thumb, r.pic.y + r.pic.h - 16 - r.thumb, r.thumb, r.thumb};
	}
	return r;
}

// ─── Shared pieces ─────────────────────────────────────────────────────────

void Ui::Impl::chips(Painter &p, const State &st, float x, float y, float limit)
{
	// Main: 3D chip (white, 12/700 +.04em, pad 5 9, r 6), then scrim-light
	// chips (12/500, pad 5 10). Viewer lost: the chip reads 2D, dim style.
	// Chips never pass `limit` (dp): long names end in an ellipsis, and a chip
	// with no room for at least a few characters is left out.
	chip_rects.clear();
	float ch = lh(12) + 10;
	chips_bottom = y + ch;
	bool tracked = st.viewer_tracked;
	const char *dim = tracked ? str::k3D : str::k2D;
	TextStyle s3 = ts::chip3d;
	if (!tracked) s3.color = tok::ink_dim;
	float w3 = text.measure(dim, s3) + 18;
	if (x + w3 > limit) return;
	p.rrect({x, y, w3, ch}, 6, tracked ? tok::ink : tok::scrim_light);
	p.text(x + 9, y + 5, dim, s3);
	chip_rects.push_back({x, y, w3, ch});
	x += w3 + lay::kChipGap;
	// The picker's button is the name chip itself, with a chevron after the name.
	const bool pick = st.source.available && st.rec == RecState::Idle;
	const float chev = pick ? 16.0f : 0.0f;
	const std::string &name = st.camera_name, &cap = st.capture_text;
	float nw = name.empty() ? 0 : text.measure(name, ts::chip) + 20 + chev;
	float cw = cap.empty() ? 0 : text.measure(cap, ts::chip) + 20;
	float avail = limit - x;
	const float kMinChip = 20 + 36;  // padding + a few characters
	if (nw + (cw > 0 ? lay::kChipGap + cw : 0) > avail) {
		// Share the row: the name keeps at least 55 %, the size chip the rest.
		if (cw > 0) {
			float name_max = std::max(avail * 0.55f, avail - cw - lay::kChipGap);
			nw = std::min(nw, name_max);
			cw = std::min(cw, avail - nw - lay::kChipGap);
			if (cw < kMinChip) {
				cw = 0;
				nw = std::min(text.measure(name, ts::chip) + 20 + chev, avail);
			}
		} else {
			nw = std::min(nw, avail);
		}
	}
	struct C {
		const std::string *s;
		float w;
	} list[2] = {{&name, nw}, {&cap, cw}};
	for (const C &c : list) {
		if (c.w < kMinChip || c.s->empty()) continue;
		const bool button = pick && c.s == &name;
		std::string t = fit(*c.s, ts::chip, c.w - 20 - (button ? chev : 0));
		if (t.empty()) continue;
		float ww = text.measure(t, ts::chip) + 20 + (button ? chev : 0);
		p.rrect({x, y, ww, ch}, 6, tok::scrim_light);
		if (button) {
			float pr = std::max(press_anim(kCtlSource).value(now), source_open.value(now));
			if (pr > 0) p.rrect({x, y, ww, ch}, 6, rgb(0xFFFFFF, 0.16f * pr));
			p.owner = kCtlSource;
			p.icon(Icon::Down, x + ww - 10 - 10, y + (ch - 10) * 0.5f, 10, tok::ink);
		}
		p.text(x + 10, y + 5, t, ts::chip);
		p.owner = 0;
		if (button) p.hit(kCtlSource, {x, y, ww, ch});
		chip_rects.push_back({x, y, ww, ch});
		x += ww + lay::kChipGap;
	}
}

void Ui::Impl::pill(Painter &p, float cx, float bottom, const std::string &str_, float alpha, float max_w)
{
	if (alpha <= 0) return;
	std::string s_ = fit(str_, ts::hint, max_w - 28);
	if (s_.empty()) return;
	float pa = p.alpha;
	p.alpha *= alpha;
	float tw = text.measure(s_, ts::hint);
	float ph = lh(13) + 16;
	Rect r{cx - (tw + 28) * 0.5f, bottom - ph, tw + 28, ph};
	p.rrect(r, ph * 0.5f, tok::scrim_light);
	p.text(r.x + 14, r.y + 8, s_, ts::hint);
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
		std::string l = fit(labels[i], st, b.w - 12);
		float tw = text.measure(l, st);
		p.owner = ids[i];
		p.text(b.x + (b.w - tw) * 0.5f, b.y + (b.h - lh(st.size)) * 0.5f, l, st);
		p.owner = 0;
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
	// Label left, value right, baselines aligned (align-items: baseline);
	// the value keeps its width, the label gives way.
	float base = y + std::max(text.ascent(ls.size), text.ascent(vs.size));
	std::string v = fit(value, vs, w * 0.6f);
	float vw = text.measure(v, vs);
	std::string l = fit(label, ls, w - vw - 12);
	p.text(x, base - text.ascent(ls.size), l, ls);
	p.text(x + w - vw, base - text.ascent(vs.size), v, vs);
}

// ─── Viewfinder pieces ─────────────────────────────────────────────────────

void Ui::Impl::meter(Painter &p, const State &st)
{
	// Left edge of the picture, 420 tall (shrinks on short screens), centred.
	const DepthMeterState &m = st.meter;
	Rect pic = L.pic;
	float mh = std::min(lay::kMeterH, pic.h - 140.0f);
	meter_rect = {};
	if (mh < 120) return;
	float mt = pic.y + (pic.h - mh) * 0.5f, mx = lay::kEdge;
	auto Y = [&](float f) { return mt + std::min(1.0f, std::max(0.0f, f)) * mh; };
	Warning wk = st.warning.kind;
	int po = p.owner;
	p.owner = -1;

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
	float tick = Y(m.screen) - 1.5f;
	p.rrect({mx - 7, tick, 20, 3}, 1.5f, tok::accent);

	// Labels (11/600 +.06em, dark text shadow), column at x + 16.
	float lx = mx + lay::kMeterW + 10, l11 = lh(11);
	float screen_top = tick - 6;
	TextStyle acc = ts::meter;
	acc.color = tok::accent;
	TextStyle wrn = ts::meter;
	wrn.color = tok::warn;
	float label_w = text.measure(str::kScreen, acc);
	p.text(lx, screen_top, str::kScreen, acc, true);
	if (!m.screen_label.empty()) {
		// The plane's distance on SCREEN's own row (same style): no new row,
		// so it can never land on a FAR / NEAR / distance / warning label.
		float sx = lx + label_w + text.measure(" ", acc);
		p.text(sx, screen_top, m.screen_label, acc, true);
		label_w = sx - lx + text.measure(m.screen_label, acc);
	}
	// Rows already taken in the label column, so a distance never covers a word.
	float rows[6];
	int nrows = 0;
	rows[nrows++] = screen_top;
	auto row_free = [&](float y) {
		for (int i = 0; i < nrows; i++) {
			if (std::abs(rows[i] - y) < l11 + 2) return false;
		}
		return true;
	};
	if (near) {
		float c = (Y(m.comfort_near) + Y(m.scene_near)) * 0.5f;
		float y = std::max(screen_top + l11 + 2, c - 10);
		p.text(lx, y, str::kTooNear, wrn, true);
		rows[nrows++] = y;
		label_w = std::max(label_w, text.measure(str::kTooNear, wrn));
	}
	if (deep) {
		float c = (Y(m.scene_far) + Y(m.comfort_far)) * 0.5f;
		float y = std::min(screen_top - l11 - 2, c - 10);
		p.text(lx, y, str::kTooDeep, wrn, true);
		rows[nrows++] = y;
		label_w = std::max(label_w, text.measure(str::kTooDeep, wrn));
	}
	// Distances at the scene's ends (camera to content), centred on each end.
	// They take the place of FAR / NEAR when they would land on them.
	bool near_end_taken = false, far_end_taken = false;
	auto distance = [&](const std::string &s, float f, bool *end_taken, float end_y) {
		if (s.empty()) return;
		float y = std::min(mt + mh - l11, std::max(mt, Y(f) - l11 * 0.5f));
		if (!row_free(y)) return;
		p.text(lx, y, s, ts::meter, true);
		rows[nrows++] = y;
		label_w = std::max(label_w, text.measure(s, ts::meter));
		if (std::abs(y - end_y) < l11 + 2) *end_taken = true;
	};
	distance(m.near_label, m.scene_near, &near_end_taken, mt + mh - l11);
	distance(m.far_label, m.scene_far, &far_end_taken, mt);
	if (!near && !near_end_taken && row_free(mt + mh - l11)) {
		p.text(lx, mt + mh - l11, str::kNear, ts::meter, true);
	}
	if (!deep && !far_end_taken && row_free(mt)) {
		p.text(lx, mt, str::kFar, ts::meter, true);
	}
	p.owner = po;
	meter_rect = {mx - 7, mt, lx + label_w - (mx - 7), mh};
}

void Ui::Impl::reticle(Painter &p, const State &st, double t, Rect pic)
{
	float on = reticle_on.value(t);
	reticle_shown = false;
	if (on <= 0) return;
	// Relaxes to the idle size 2 s after it was set (a pure function of
	// time, so a frame at any t is the same however frames were spaced);
	// held while locked or warning.
	bool hold = st.reticle.locked || st.warning.kind != Warning::None;
	float relax = hold ? 0.0f : ease_out((float)((t - reticle_t0 - lay::kReticleIdle) / 0.18));
	float scale = reticle_pop.value(t) * (1.0f - 0.28f * relax);
	float size = lay::kReticle * scale, arm = lay::kArm * (0.75f + 0.25f * scale);
	float cx = pic.x + last_rx * pic.w, cy = pic.y + last_ry * pic.h;
	cx = std::min(pic.x + pic.w - size * 0.5f - 12, std::max(pic.x + size * 0.5f + 12, cx));
	cy = std::min(pic.y + pic.h - size * 0.5f - 48, std::max(pic.y + size * 0.5f + 12, cy));
	bool warn = st.warning.kind != Warning::None;
	Color c = warn ? tok::warn : tok::accent;
	float pa = p.alpha;
	int po = p.owner;
	p.owner = -1;
	p.alpha *= on;
	float x0 = cx - size * 0.5f, y0 = cy - size * 0.5f, x1 = x0 + size, y1 = y0 + size;
	// Four corner brackets: a 6-radius rounded box stroked 2.5 inside,
	// clipped to each arm-sized corner (CSS one-sided borders + radius).
	const float k = 30;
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
	reticle_rect = {x0, y0, size, size};
	reticle_shown = true;
	// Label chip, 12 below the box: 12/600, pad 4 9, r6, scrim .72.
	std::string d = !st.reticle.distance_text.empty() ? st.reticle.distance_text
	                : st.reticle.distance_m > 0      ? format_distance(st.reticle.distance_m)
	                                                 : std::string();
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
	TextStyle ls = ts::reticle;
	ls.color = c;
	label = fit(label, ls, pic.w - 24 - 18 - (lock ? 18 : 0));
	if (!label.empty()) {
		float tw = text.measure(label, ls) + (lock ? 18 : 0);
		float lhh = lh(12) + 8;
		float lx = std::min(pic.x + pic.w - 12 - (tw + 18), std::max(pic.x + 12, cx - (tw + 18) * 0.5f));
		Rect r{lx, y1 + 12, tw + 18, lhh};
		p.rrect(r, 6, tok::scrim);
		float tx = r.x + 9;
		if (lock) {
			p.icon(Icon::Lock, tx, r.y + (lhh - 12) * 0.5f, 12, c);
			tx += 18;
		}
		p.text(tx, r.y + 4, label, ls);
		reticle_rect.h = r.y + r.h - y0;
		reticle_rect.x = std::min(x0, r.x);
		reticle_rect.w = std::max(x1, r.x + r.w) - reticle_rect.x;
	}
	p.alpha = pa;
	p.owner = po;
}

void Ui::Impl::warning_card(Painter &p, const State &st)
{
	float a = warn_on.value(now);
	if (a <= 0) return;
	Rect pic = L.pic;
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
	float bd = border(1.5f);
	float bw = action ? text.measure(str::kUseFront, ts::card_button) + 28 : 0;
	// Two arrangements. Wide (the mock-up): [icon][title / advice][button] in
	// one row. Stacked, when the title would not fit beside the button: the
	// button goes under the text and the advice may take two lines.
	float fixed_row = bd * 2 + 18 * 2 + 22 + 12 + (action ? 20 + bw : 0);
	float fixed_col = bd * 2 + 18 * 2 + 22 + 12;
	float title_w = text.measure(title, ts::card_title);
	bool stacked = action && pic.w - 32 - fixed_row < title_w;
	struct Shape {
		float w = 0, h = 0, tw = 0;
		std::string title;
		std::vector<std::string> body;
	};
	auto shape = [&](float room) {
		Shape sh;
		float tw_max = std::max(40.0f, room - (stacked ? fixed_col : fixed_row));
		sh.title = fit(title, ts::card_title, tw_max);
		if (stacked) {
			// greedy word wrap, two lines at most, the last one cut with "…"
			std::string line, rest = body;
			while (!rest.empty() && sh.body.size() < 2) {
				if (sh.body.size() == 1 || text.measure(rest, ts::card_body) <= tw_max) {
					sh.body.push_back(fit(rest, ts::card_body, tw_max));
					break;
				}
				size_t cut = 0;
				for (size_t i = 0; i < rest.size(); i++)
					if (rest[i] == ' ' && text.measure(rest.substr(0, i), ts::card_body) <= tw_max) cut = i;
				if (!cut) {
					sh.body.push_back(fit(rest, ts::card_body, tw_max));
					break;
				}
				sh.body.push_back(rest.substr(0, cut));
				rest = rest.substr(cut + 1);
			}
		} else {
			sh.body.push_back(fit(body, ts::card_body, tw_max));
		}
		sh.tw = text.measure(sh.title, ts::card_title);
		for (const std::string &l : sh.body) sh.tw = std::max(sh.tw, text.measure(l, ts::card_body));
		float th = lh(15) + 2 + lh(13) * (float)sh.body.size();
		if (stacked) {
			sh.tw = std::max(sh.tw, bw);
			sh.w = fixed_col + sh.tw;
			sh.h = bd * 2 + 12 * 2 + th + 12 + 44;
		} else {
			sh.w = fixed_row + sh.tw;
			sh.h = bd * 2 + 12 * 2 + std::max(22.0f, std::max(th, action ? 44.0f : 0.0f));
		}
		return sh;
	};

	// Placement: the first spot clear of the chips, the meter, the reticle,
	// the timer and any rail control living in the picture, trying in order
	// top centre (the mock-up), under the chips, under the timer, the bottom
	// of the picture; at each height centred first, then beside the meter
	// (narrower, texts cut). With no clear spot, the least-covering one at
	// the bottom.
	std::vector<Rect> avoid = chip_rects;
	if (meter_rect.w > 0) avoid.push_back(meter_rect);
	if (reticle_shown) avoid.push_back(reticle_rect);
	if (rec_shown) avoid.push_back(rec_pill_rect);
	if (!L.pro_in_rail) avoid.push_back(L.pro);
	if (L.has_shape && !L.shape_in_rail) avoid.push_back({L.shape.x - 24, L.shape.y - 24, 48, 48});
	if (!L.thumb_in_rail) avoid.push_back(L.thumb_r);
	float beside = meter_rect.w > 0 ? meter_rect.x + meter_rect.w + 12 : pic.x + 16;
	float right_of_thumb = L.thumb_in_rail ? pic.x + pic.w - 16 : L.thumb_r.x - 12;
	// horizontal spans to centre the card in: the whole picture, beside the
	// meter, and both again stopping short of a thumbnail living in the picture
	struct Span {
		float l, r;
	} spans[4] = {{pic.x + 16, pic.x + pic.w - 16}, {beside, pic.x + pic.w - 16}, {pic.x + 16, right_of_thumb},
	              {beside, right_of_thumb}};
	float best = 1e30f;
	Shape card_shape;
	Rect card{};
	for (int slot = 0; slot < 4 && best > 0; slot++) {
		for (int mode = 0; mode < 4; mode++) {
			float room = spans[mode].r - spans[mode].l;
			if (room < 200) continue;
			Shape sh = shape(room);
			float cy = slot == 0 ? pic.y + 28
			           : slot == 1 ? chips_bottom + 12
			           : slot == 2 ? (rec_shown ? rec_pill_rect.y + rec_pill_rect.h + 12 : -1)
			                       : pic.y + pic.h - 16 - sh.h;
			if (cy < 0 || cy + sh.h > pic.y + pic.h - 8) continue;
			Rect r{spans[mode].l + (room - sh.w) * 0.5f, cy, sh.w, sh.h};
			float cover = 0;
			for (const Rect &o : avoid) {
				if (o.w <= 0 || !overlaps(r, o, 6)) continue;
				float ix = std::min(r.x + r.w, o.x + o.w) - std::max(r.x, o.x);
				float iy = std::min(r.y + r.h, o.y + o.h) - std::max(r.y, o.y);
				cover += std::max(1.0f, std::max(0.0f, ix) * std::max(0.0f, iy));
			}
			float score = cover == 0 ? 0 : cover + (slot == 3 ? 0 : 1e6f);
			if (score < best) {
				best = score;
				card = r;
				card_shape = sh;
			}
			if (cover == 0) break;
		}
	}
	if (card.w <= 0) {
		card_shape = shape(pic.w - 32);
		card = {pic.x + (pic.w - card_shape.w) * 0.5f, pic.y + 28, card_shape.w, card_shape.h};
	}
	card.y -= (1 - a) * 8;
	float pa = p.alpha;
	p.alpha *= a;
	p.rrect(card, 14, tok::scrim_card, tok::warn, 1.5f);
	if (a >= 1) p.absorb(card);  // only its own bounds: the reticle around it stays tappable
	float th = lh(15) + 2 + lh(13) * (float)card_shape.body.size();
	float text_top = stacked ? card.y + bd + 12 : card.y + card.h * 0.5f - th * 0.5f;
	float cx = card.x + bd + 18;
	p.icon(Icon::Warning, cx, stacked ? text_top + (lh(15) - 22) * 0.5f : card.y + card.h * 0.5f - 11, 22, tok::warn);
	cx += 22 + 12;
	p.text(cx, text_top, card_shape.title, ts::card_title);
	float ly = text_top + lh(15) + 2;
	for (const std::string &l : card_shape.body) {
		p.text(cx, ly, l, ts::card_body);
		ly += lh(13);
	}
	if (action) {
		Rect b = stacked ? Rect{cx, ly + 12, bw, 44} : Rect{cx + card_shape.tw + 20, card.y + card.h * 0.5f - 22, bw, 44};
		p.rrect(b, 10, tok::ink);
		float pr = press_anim(kCtlWarningAction).value(now);
		if (pr > 0) p.rrect(b, 10, rgb(0x0B0C0F, 0.12f * pr));
		p.owner = kCtlWarningAction;
		p.text(b.x + 14, b.y + 22 - lh(13) * 0.5f, str::kUseFront, ts::card_button);
		p.owner = 0;
		if (a >= 1) p.hit(kCtlWarningAction, b);
	}
	p.alpha = pa;
}

void Ui::Impl::record_pill(Painter &p, const State &st)
{
	float a = rec_on.value(now);
	rec_shown = false;
	if (a <= 0) return;
	Rect pic = L.pic;
	float pa = p.alpha;
	p.alpha *= a;
	// 4 px progress line along the top of the picture, mark at the clip target.
	if (st.clip_target_s > 0) {
		double scale = std::max(st.rec_elapsed_s, st.clip_target_s);
		float f = (float)(st.rec_elapsed_s / scale), m = (float)(st.clip_target_s / scale);
		p.rrect({pic.x, pic.y, pic.w, 4}, 0, rgb(0x0A0B0E, 0.5f));
		p.rrect({pic.x, pic.y, pic.w * f, 4}, 0, tok::record);
		p.rrect({pic.x + std::min(pic.w - 2, pic.w * m), pic.y, 2, 7}, 0, tok::ink);
	}
	// Timer pill: bg .78, pad 9 16, r999, gap 10: 10 px dot, 17/600 time,
	// 13/500 clip target. Top centre; under the chips when they would meet.
	std::string time = format_clock(st.rec_elapsed_s);
	std::string target;
	if (st.clip_target_s > 0) {
		target = std::string(str::kGalleryClip) + str::kDot + format_clip_target(st.clip_target_s);
	}
	float w1 = text.measure(time, ts::timer);
	float room = pic.w - 32 - (16 + 20 + w1 + 16);
	if (!target.empty()) target = fit(target, ts::timer_target, room - 10);
	float w2 = target.empty() ? 0 : text.measure(target, ts::timer_target);
	float pw = 16 + 10 + 10 + w1 + (target.empty() ? 0 : 10 + w2) + 16;
	float ph = lh(17) + 18;
	Rect r{pic.x + (pic.w - pw) * 0.5f, pic.y + 22, pw, ph};
	bool clash = false;
	for (const Rect &c : chip_rects)
		if (overlaps(r, c, 8)) clash = true;
	if (!L.pro_in_rail && overlaps(r, L.pro, 8)) clash = true;
	if (clash) r.y = std::max(chips_bottom, L.pro_in_rail ? 0.0f : L.pro.y + L.pro.h) + 10;
	rec_pill_rect = r;
	rec_shown = true;
	p.rrect(r, ph * 0.5f, tok::scrim_rec);
	float cy = r.y + ph * 0.5f, x = r.x + 16;
	bool paused = st.rec == RecState::Paused;
	p.circle(x + 5, cy, 10, paused ? tok::ink_dim : tok::record);
	x += 20;
	TextStyle tst = ts::timer;
	if (paused) tst.color = tok::ink_dim;
	p.text(x, cy - lh(17) * 0.5f, time, tst);
	x += w1 + 10;
	if (!target.empty()) p.text(x, cy - lh(13) * 0.5f, target, ts::timer_target);
	p.alpha = pa;
}

void Ui::Impl::camera_card(Painter &p, const State &st, Rect pic)
{
	float a = card_on.value(now);
	if (a <= 0) return;
	(void)st;
	std::string msg = last_status == CameraStatus::Paused                 ? str::kPaused
	                  : last_status == CameraStatus::WaitingForPermission ? str::kWaitingPermission
	                                                                      : str::kUnavailable;
	std::string act = last_status == CameraStatus::Paused                 ? str::kResume
	                  : last_status == CameraStatus::WaitingForPermission ? str::kAllow
	                                                                      : str::kTryAgain;
	if (!last_card_message.empty()) msg = last_card_message;
	if (!last_card_action.empty()) act = last_card_action;
	const bool button = !last_card_action_hidden;
	// Panel style (UI.md "States not drawn"): .92 panel, 1 px border, r20;
	// one sentence (15/500) and one white action (44 tall, r12, 15/600).
	std::string m = fit(msg, ts::row_label, pic.w - 32 - 48);
	float tw = text.measure(m, ts::row_label);
	float bw = button ? text.measure(act, ts::card_action) + 36 : 0.0f;
	float cw = std::max(tw, bw) + 48;
	float ch = button ? 24 + lh(15) + 16 + 44 + 24 : 24 + lh(15) + 24;
	Rect r{pic.x + (pic.w - cw) * 0.5f, pic.y + (pic.h - ch) * 0.5f + (1 - a) * 8, cw, ch};
	float pa = p.alpha;
	p.alpha *= a;
	p.rrect(r, 20, tok::panel, tok::panel_border, 1);
	if (a >= 1) p.absorb(r);
	p.text(r.x + (cw - tw) * 0.5f, r.y + 24, m, ts::row_label);
	if (!button) {
		p.alpha = pa;
		return;
	}
	Rect b{r.x + (cw - bw) * 0.5f, r.y + 24 + lh(15) + 16, bw, 44};
	p.rrect(b, 12, tok::ink);
	float pr = press_anim(kCtlCameraCardAction).value(now);
	if (pr > 0) p.rrect(b, 12, rgb(0x0B0C0F, 0.12f * pr));
	p.owner = kCtlCameraCardAction;
	p.text(b.x + 18, b.y + (44 - lh(15)) * 0.5f, act, ts::card_action);
	p.owner = 0;
	if (a >= 1) p.hit(kCtlCameraCardAction, b);
	p.alpha = pa;
}

void Ui::Impl::rail(Painter &p, const State &st, double t)
{
	const RailLayout &R = L;
	p.rrect(R.rail, 0, tok::scrim);
	p.absorb(R.rail);
	float rec = rec_on.value(t), vid = video.value(t);
	bool idle = st.rec == RecState::Idle;
	float pa = p.alpha;
	// Rail controls living in the picture hide under an open pro panel
	// (landscape: it spans the picture's right side top to bottom).
	bool panel_covers_pro = !R.pro_in_rail && !R.portrait && pro_open.value(t) > 0;
	bool panel_covers_thumb = !R.thumb_in_rail && !R.portrait && pro_open.value(t) > 0;

	// Pro button: control fill (scrim when it sits on the picture), white
	// while the panel is open.
	if (!panel_covers_pro) {
		float open = pro_open.value(t), pr = press_anim(kCtlPro).value(t);
		p.alpha = pa * (1 - rec);
		float cx = R.pro.x + 24, cy = R.pro.y + 24;
		Color base = R.pro_in_rail ? rgb(0xFFFFFF, 0.12f + 0.12f * pr) : mix(tok::scrim, rgb(0x2A2B30, 0.9f), pr);
		p.circle(cx, cy, lay::kRound, mix(base, tok::ink, open));
		p.icon(Icon::Sliders, cx - 11, cy - 11, 22, mix(tok::ink, tok::ground, open));
		if (idle) p.hit(kCtlPro, R.pro);
	}
	// Thumbnail: r14, 2 px white border over the last capture.
	if (!panel_covers_thumb) {
		p.alpha = pa * (1 - rec);
		Rect r = R.thumb_r;
		float pr = press_anim(kCtlThumbnail).value(t);
		if (st.thumbnail_available) {
			// A new capture: drawn a little larger for a moment (the touch target stays put).
			float pop = thumb_pop.value(t);
			Rect d = {r.x - r.w * (pop - 1) * 0.5f, r.y - r.h * (pop - 1) * 0.5f, r.w * pop, r.h * pop};
			p.rrect(d, 14, rgb(0xFFFFFF, 0.06f));
			p.image(kSlotThumbnail, {d.x + 2, d.y + 2, d.w - 4, d.h - 4}, 12, st.thumbnail_aspect);
			if (pr > 0) p.rrect(d, 14, rgb(0x000000, 0.25f * pr));
			p.rrect(d, 14, tok::clear, tok::ink, 2);
			if (idle) p.hit(kCtlThumbnail, r);
		} else {
			p.rrect(r, 14, rgb(0xFFFFFF, 0.06f), rgb(0xFFFFFF, 0.35f), 2);
		}
	}
	// Picture shape: a round control reading the shape in force ("4:3",
	// "16:10"); photo mode only (a clip always fills the screen).
	if (R.has_shape && (R.shape_in_rail || !panel_covers_pro)) {
		p.alpha = pa * (1 - rec) * (1 - vid);
		float pr = press_anim(kCtlShape).value(t);
		Color base = R.shape_in_rail ? rgb(0xFFFFFF, 0.12f + 0.12f * pr) : mix(tok::scrim, rgb(0x2A2B30, 0.9f), pr);
		p.circle(R.shape.x, R.shape.y, lay::kRound, base);
		std::string label = fit(st.shape_label, ts::shape, lay::kRound - 8);
		float tw = text.measure(label, ts::shape);
		p.owner = kCtlShape;
		p.text(R.shape.x - tw * 0.5f, R.shape.y - lh(12) * 0.5f, label, ts::shape);
		p.owner = 0;
		if (idle && st.mode == Mode::Photo) p.hit(kCtlShape, {R.shape.x - 24, R.shape.y - 24, 48, 48});
	}
	// Mode switch: rgba(.1) r14 pad 4 gap 4; buttons 44 r10; PHOTO/VIDEO 12
	// caps +.06em, 700 on white / 600 off. Vertical in landscape.
	if (st.can_record) {
		p.alpha = pa * (1 - rec);
		Rect r = R.seg;
		p.rrect(r, 14, tok::segment_bg_rail);
		auto seg_btn = [&](float i) {
			return R.portrait ? Rect{r.x + 4 + i * (R.seg_bw + 4), r.y + 4, R.seg_bw, 44}
			                  : Rect{r.x + 4, r.y + 4 + i * 48, R.seg_bw, 44};
		};
		p.rrect(seg_btn(vid), 10, tok::ink);
		const char *labels[2] = {str::kPhoto, str::kVideo};
		int ids[2] = {kCtlModePhoto, kCtlModeVideo};
		for (int i = 0; i < 2; i++) {
			Rect b = seg_btn((float)i);
			float on = 1.0f - std::abs(vid - (float)i);
			TextStyle sty = (i == (int)st.mode) ? ts::seg_rail_on : ts::seg_rail_off;
			sty.color = mix(tok::ink, tok::ground, std::max(0.0f, on));
			float pr = press_anim(ids[i]).value(t);
			if (pr > 0 && i != (int)st.mode) p.rrect(b, 10, rgb(0xFFFFFF, 0.08f * pr));
			float tw = text.measure(labels[i], sty);
			p.owner = ids[i];
			p.text(b.x + (b.w - tw) * 0.5f, b.y + (44 - lh(12)) * 0.5f, labels[i], sty);
			p.owner = 0;
			if (idle) p.hit(ids[i], b);
		}
	}
	// Shutter: 84 ring (4 px), 5 px gap, 66 disc; video idle = record-red
	// disc; recording = 32 r8 record square (stop).
	{
		p.alpha = pa;
		float cx = R.shutter_idle.x + (R.shutter_rec.x - R.shutter_idle.x) * rec;
		float cy = R.shutter_idle.y + (R.shutter_rec.y - R.shutter_idle.y) * rec;
		p.circle(cx, cy, lay::kShutter, tok::clear, tok::ink, 4);
		// Pressed in under the finger, and for as long as the shutter blink is up.
		float pr = std::max(press_anim(kCtlShutter).value(t), std::min(1.0f, std::max(0.0f, st.shutter_veil) * 2.0f));
		float d = (66.0f + (32.0f - 66.0f) * rec) * (1.0f - 0.1f * pr);
		float rad = (33.0f + (8.0f - 33.0f) * rec) * (1.0f - 0.1f * pr);
		Color c = mix(mix(tok::ink, tok::record, vid), tok::record, rec);
		p.rrect({cx - d * 0.5f, cy - d * 0.5f, d, d}, rad, c);
		p.hit(kCtlShutter, {cx - 42, cy - 42, 84, 84});
	}
	if (st.can_flip) {  // a one-facing device has nothing to flip to
		p.alpha = pa * (1 - rec);
		float pr = press_anim(kCtlFlip).value(t);
		p.circle(R.flip.x, R.flip.y, lay::kRound, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(Icon::Flip, R.flip.x - 11, R.flip.y - 11, 22, tok::ink);
		if (idle) p.hit(kCtlFlip, {R.flip.x - 24, R.flip.y - 24, 48, 48});
	}
	if (rec > 0 && st.can_pause) {
		p.alpha = pa * rec;
		float pr = press_anim(kCtlPhotoWhileRec).value(t);
		p.circle(R.pwr.x, R.pwr.y, lay::kRound, tok::clear, tok::ink, 2);
		p.circle(R.pwr.x, R.pwr.y, 36 * (1.0f - 0.1f * pr), tok::ink);
		if (!idle) p.hit(kCtlPhotoWhileRec, {R.pwr.x - 24, R.pwr.y - 24, 48, 48});
		pr = press_anim(kCtlPause).value(t);
		p.circle(R.pause.x, R.pause.y, lay::kRound, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(st.rec == RecState::Paused ? Icon::Play : Icon::Pause, R.pause.x - 10, R.pause.y - 10, 20, tok::ink);
		if (!idle) p.hit(kCtlPause, {R.pause.x - 24, R.pause.y - 24, 48, 48});
	}
	p.alpha = pa;
}

// The panel's scrolling content (focus, depth plane, exposure, switches),
// from (x, y) dp, `w` wide. Returns its height. Painted for real or in a
// dry pass that only measures.
float Ui::Impl::pro_content(Painter &p, const State &st, float x, float y0, float w, bool live)
{
	float y = y0;
	float hdr = lh(15);
	if (st.can_focus) {
		TextStyle v = ts::section_value;
		v.color = tok::accent;
		slider_header(p, x, y, w, str::kFocus, st.pro.focus_relative ? std::string() : format_distance(st.pro.focus_m),
		              ts::section, v);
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
		const char *lo = st.pro.focus_relative ? str::kRelNear : str::kMinFocus;
		const char *hi = st.pro.focus_relative ? str::kRelFar : str::kInf;
		float w0 = text.measure(lo, ts::caption), w2 = text.measure(hi, ts::caption);
		std::string c = fit(cap, ts::caption, w - w0 - w2 - 16);
		float w1 = text.measure(c, ts::caption);
		float gap = (w - w0 - w1 - w2) * 0.5f;
		p.text(x, y, lo, ts::caption);
		p.text(x + w0 + gap, y, c, ts::caption);
		p.text(x + w - w2, y, hi, ts::caption);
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
	if (st.pro.show_exposure) {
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
	// Capture sizes: a two-segment control each, the chosen size per eye in
	// the header, one caption. Shown only when the camera offers both sizes.
	auto size_section = [&](const char *title, int sel, const char *const labels2[2], const int ids2[2],
	                        uint32_t w0, uint32_t h0, uint32_t w1, uint32_t h1, const char *const caps[2]) {
		if (w0 == 0 || h0 == 0 || w1 == 0 || h1 == 0) return;
		char v[48];
		std::snprintf(v, sizeof(v), "%u \xC3\x97 %u", sel == 0 ? w0 : w1, sel == 0 ? h0 : h1);
		slider_header(p, x, y, w, title, v, ts::section, ts::section_value);
		y += hdr + 10;
		const char *l[2] = {labels2[0], labels2[1]};
		int ids[2] = {ids2[0], ids2[1]};
		segmented(p, {x, y, w, 52}, l, ids, 2, sel, 12, 9, tok::segment_bg_panel);
		y += 52 + 10;
		p.text(x, y, fit(caps[sel == 0 ? 0 : 1], ts::caption, w), ts::caption);
		y += lh(11) + 22;
	};
	{
		const char *labels2[2] = {str::kSizeFull, str::kSizeFast};
		const int ids2[2] = {kCtlPhotoFull, kCtlPhotoFast};
		const char *caps[2] = {str::kCapPhotoFull, str::kCapPhotoFast};
		size_section(str::kPhotoSize, (int)st.pro.photo_size, labels2, ids2, st.pro.photo_full_w, st.pro.photo_full_h,
		             st.pro.photo_fast_w, st.pro.photo_fast_h, caps);
	}
	{
		const char *labels2[2] = {str::kSizeFull, str::kSizeSmooth};
		const int ids2[2] = {kCtlVideoFull, kCtlVideoSmooth};
		const char *caps[2] = {str::kCapVideoFull, str::kCapVideoSmooth};
		size_section(str::kVideoSize, (int)st.pro.video_size, labels2, ids2, st.pro.video_full_w, st.pro.video_full_h,
		             st.pro.video_smooth_w, st.pro.video_smooth_h, caps);
	}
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
			if (r.id == kCtlKeepOriginals && !st.pro.show_keep_originals) continue;
			float rh = 52, cy = y + rh * 0.5f;
			float pr = press_anim(r.id).value(now);
			if (pr > 0) p.rrect({x - 8, y, w + 16, rh}, 8, rgb(0xFFFFFF, 0.05f * pr));
			float lw = w - 50 - 12;
			p.owner = r.id;
			if (r.sub) {
				float th = lh(15) + 2 + lh(12);
				p.text(x, cy - th * 0.5f, fit(r.label, ts::row_label, lw), ts::row_label);
				p.text(x, cy - th * 0.5f + lh(15) + 2, fit(r.sub, ts::row_sub, lw), ts::row_sub);
			} else {
				p.text(x, cy - lh(15) * 0.5f, fit(r.label, ts::row_label, lw), ts::row_label);
			}
			p.owner = 0;
			toggle(p, r.id, x + w - 50, cy - 15, r.on);
			if (live) p.hit(r.id, {x, y, w, rh});
			y += rh;
			if (i < 2) {
				p.line_h(x, x + w, y, 1, tok::divider);
				y += 1;
			}
		}
	}
	return y - y0;
}

void Ui::Impl::pro_panel(Painter &p, const State &st, double t)
{
	float a = pro_open.value(t);
	panel_rect = {};
	if (a <= 0) return;
	Rect pic = L.pic;
	float pa = p.alpha, pox = p.ox;
	p.alpha *= a;
	p.ox += (1 - a) * 24;
	bool live = a >= 1;
	// 340 wide, 16 from the rail and the picture's edges; .92 panel, 1 px
	// border, r20, padding 22, sections 22 apart. Landscape: full height (the
	// mock-up). Portrait: above the rail, as tall as its content allows.
	float pw = std::min(lay::kPanelW, pic.w - 32);
	float inner_w = pw - 2 - 2 * lay::kPanelPad;
	float header = 24 + 22;
	Painter dry = p;
	dry.dry = true;
	float content_h = pro_content(dry, st, 0, 0, inner_w, false);
	Rect panel;
	if (L.portrait) {
		float top_min = std::max(chips_bottom, L.pro_in_rail ? 0.0f : L.pro.y + L.pro.h) + 12;
		float want = 1 + lay::kPanelPad + header + content_h + lay::kPanelPad + 1;
		float bottom = pic.y + pic.h - lay::kPanelGap;
		float top = std::max(top_min, bottom - want);
		panel = {pic.x + pic.w - lay::kPanelGap - pw, top, pw, bottom - top};
	} else {
		panel = {pic.x + pic.w - lay::kPanelGap - pw, pic.y + lay::kPanelGap, pw, pic.h - 2 * lay::kPanelGap};
	}
	panel_rect = panel;
	p.rrect(panel, 20, tok::panel, tok::panel_border, 1);
	p.absorb(panel);
	float x = panel.x + 1 + lay::kPanelPad;
	float y = panel.y + 1 + lay::kPanelPad;

	// Header (fixed): 17/600 title; 44 close button with -10 margins.
	{
		float row = 24;
		std::string title = fit(str::kProControls, ts::panel_title, inner_w - 44);
		p.text(x, y + (row - lh(17)) * 0.5f, title, ts::panel_title);
		Rect b{x + inner_w + 10 - 44, y - 10, 44, 44};
		float pr = press_anim(kCtlProClose).value(t);
		if (pr > 0) p.circle(b.x + 22, b.y + 22, 36, rgb(0xFFFFFF, 0.10f * pr));
		p.icon(Icon::Close, b.x + 12, b.y + 12, 20, tok::ink);
		if (live) p.hit(kCtlProClose, b);
		y += header;
	}
	// Content: scrolls inside the panel when taller than the room left.
	float view_top = y, view_bottom = panel.y + panel.h - 1 - 8;
	float view_h = std::max(0.0f, view_bottom - view_top);
	pro_scroll_max = std::max(0.0f, content_h - view_h + (content_h > view_h ? lay::kPanelPad - 8 : 0));
	pro_scroll = std::min(pro_scroll, pro_scroll_max);
	Rect view{panel.x + 1, view_top - 6, panel.w - 2, view_h + 6};
	if (pro_scroll_max > 0 && live) p.hit(-3, view, HitKind::Scroll);
	p.clip(view);
	p.in_scroll = pro_scroll_max > 0;
	pro_content(p, st, x, y - pro_scroll, inner_w, live);
	p.in_scroll = false;
	p.clip_off();
	if (pro_scroll_max > 0) {
		// scroll position: a 3 dp bar inside the right edge
		float frac = view_h / (view_h + pro_scroll_max);
		float bh = std::max(24.0f, view_h * frac);
		float by = view_top + (view_h - bh) * (pro_scroll / pro_scroll_max);
		p.rrect({panel.x + panel.w - 8, by, 3, bh}, 1.5f, rgb(0xFFFFFF, 0.3f));
	}
	p.alpha = pa;
	p.ox = pox;
}

// The camera picker, under the camera chip: the list (one row each, the open
// one marked, a blocked one dimmed and dead), how the eyes lie in the frame,
// and the button that looks for cameras again.
void Ui::Impl::source_panel(Painter &p, const State &st, double t)
{
	float a = source_open.value(t);
	if (a <= 0) return;
	const SourceState &so = st.source;
	const bool mics = so.show_mic && so.mic_open, layout = so.show_layout && !mics, mic_row = so.show_mic && !mics;
	const std::vector<SourceState::Item> &items = mics ? so.mics : so.items;
	const int selected = mics ? so.mic_selected : so.selected;
	const Rect pic = L.pic;
	const bool live = a >= 1;
	const float pw = std::min(lay::kPanelW + 20, pic.w - 32), pad = lay::kPanelPad;
	const float inner = pw - 2 - 2 * pad, row_h = 52, header = 24 + 14;
	const float tail = mics ? 14 + lh(11)
	                        : 14 + 44 + (layout ? lh(15) + 10 + 52 + 10 + lh(11) + 14 + row_h + 14 : 0) + (mic_row ? row_h + 14 : 0);
	const float top = chips_bottom + 10, room = pic.y + pic.h - 16 - top;
	// As many rows as fit, the selected one always among them.
	const int n = std::min(kMaxSourceItems, (int)items.size());
	int fit_n = std::max(1, (int)((room - 2 - 2 * pad - header - tail) / row_h));
	const int shown = std::min(n, fit_n);
	const int first = std::min(std::max(0, selected - shown + 1), n - shown);
	const float h_ = 2 + 2 * pad + header + row_h * (float)std::max(1, shown) + tail;
	float pa = p.alpha, poy = p.oy;
	p.alpha *= a;
	p.oy -= (1 - a) * 12;
	Rect panel{pic.x + 16, top, pw, h_};
	p.rrect(panel, 20, tok::panel, tok::panel_border, 1);
	p.absorb(panel);
	const float x = panel.x + 1 + pad;
	float y = panel.y + 1 + pad;
	{
		p.text(x, y + (24 - lh(17)) * 0.5f, fit(mics ? str::kMicTitle : str::kSourceTitle, ts::panel_title, inner - 44), ts::panel_title);
		Rect b{x + inner + 10 - 44, y - 10, 44, 44};
		float pr = press_anim(kCtlSourceClose).value(t);
		if (pr > 0) p.circle(b.x + 22, b.y + 22, 36, rgb(0xFFFFFF, 0.10f * pr));
		p.icon(Icon::Close, b.x + 12, b.y + 12, 20, tok::ink);
		if (live) p.hit(kCtlSourceClose, b);
		y += header;
	}
	if (n == 0) {
		TextStyle none = ts::row_label;
		none.color = tok::ink_dim;
		p.text(x, y + (row_h - lh(15)) * 0.5f, fit(str::kNoSources, none, inner), none);
		y += row_h;
	}
	for (int i = first; i < first + shown; i++) {
		const SourceState::Item &it = items[(size_t)i];
		const int id = kCtlSourceItem0 + i;
		const bool sel = i == selected;
		float pr = press_anim(id).value(t);
		if (sel || pr > 0) p.rrect({x - 10, y + 2, inner + 20, row_h - 4}, 10, rgb(0xFFFFFF, sel ? 0.12f : 0.06f * pr));
		TextStyle ls = ts::row_label, ds = ts::row_sub;
		if (it.blocked) {
			ls.color = tok::ink.with_alpha(0.45f);
			ds.color = tok::ink_label.with_alpha(0.7f);
		}
		const float tw = inner - 22;
		const float th = it.detail.empty() ? lh(15) : lh(15) + 2 + lh(12);
		p.owner = id;
		p.text(x, y + (row_h - th) * 0.5f, fit(it.name, ls, tw), ls);
		if (!it.detail.empty()) p.text(x, y + (row_h - th) * 0.5f + lh(15) + 2, fit(it.detail, ds, tw), ds);
		p.owner = 0;
		if (sel) p.circle(x + inner - 5, y + row_h * 0.5f, 8, tok::accent);
		if (live && !it.blocked) p.hit(id, {x - 10, y, inner + 20, row_h});
		y += row_h;
	}
	y += 14;
	if (layout) {
		slider_header(p, x, y, inner, str::kLayoutTitle, so.layout_text, ts::section, ts::section_value);
		y += lh(15) + 10;
		const char *labels[3] = {str::kLayoutAuto, str::kLayoutHalf, str::kLayoutFull};
		int ids[3] = {kCtlLayoutAuto, kCtlLayoutHalf, kCtlLayoutFull};
		segmented(p, {x, y, inner, 52}, labels, ids, 3, std::min(2, std::max(0, so.layout)), 12, 9, tok::segment_bg_panel);
		y += 52 + 10;
		p.text(x, y, fit(str::kLayoutCaption, ts::caption, inner), ts::caption);
		y += lh(11) + 14;
		float pr = press_anim(kCtlSwapEyes).value(t);
		if (pr > 0) p.rrect({x - 8, y, inner + 16, row_h}, 8, rgb(0xFFFFFF, 0.05f * pr));
		p.owner = kCtlSwapEyes;
		p.text(x, y + (row_h - lh(15)) * 0.5f, fit(str::kSwapEyes, ts::row_label, inner - 62), ts::row_label);
		p.owner = 0;
		toggle(p, kCtlSwapEyes, x + inner - 50, y + row_h * 0.5f - 15, so.swap_eyes);
		if (live) p.hit(kCtlSwapEyes, {x, y, inner, row_h});
		y += row_h + 14;
	}
	if (mic_row) {
		float pr = press_anim(kCtlMicrophone).value(t);
		p.rrect({x - 10, y, inner + 20, row_h}, 10, rgb(0xFFFFFF, 0.06f + 0.08f * pr));
		p.owner = kCtlMicrophone;
		const float th = lh(15) + 2 + lh(12);
		p.text(x, y + (row_h - th) * 0.5f, fit(str::kMicTitle, ts::row_label, inner - 30), ts::row_label);
		p.text(x, y + (row_h - th) * 0.5f + lh(15) + 2, fit(so.mic_text, ts::row_sub, inner - 30), ts::row_sub);
		p.owner = 0;
		p.icon(Icon::Forward, x + inner - 20, y + row_h * 0.5f - 10, 20, tok::ink);
		if (live) p.hit(kCtlMicrophone, {x - 10, y, inner + 20, row_h});
		y += row_h + 14;
	}
	if (mics) {
		p.text(x, y, fit(str::kMicNote, ts::caption, inner), ts::caption);
	} else {
		Rect b{x, y, inner, 44};
		float pr = press_anim(kCtlSourceRescan).value(t);
		p.rrect(b, 12, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		float tw = text.measure(str::kRescan, ts::small_button);
		p.owner = kCtlSourceRescan;
		p.text(b.x + (b.w - tw) * 0.5f, b.y + (44 - lh(13)) * 0.5f, str::kRescan, ts::small_button);
		p.owner = 0;
		if (live) p.hit(kCtlSourceRescan, b);
	}
	p.alpha = pa;
	p.oy = poy;
}

void Ui::Impl::paint_viewfinder(Painter &p, const State &st, double t)
{
	L = rail_layout(st);
	Rect pic = L.pic;
	picture = {pic.x * s, pic.y * s, pic.w * s, pic.h * s};
	bool live = st.camera_status == CameraStatus::Live;

	// Whole-picture framing: the picture is shown whole inside the frame;
	// everything else is opaque (the rail too, its scrim then over black), so
	// the controls sit beside the picture and the frame's edges are at the
	// screen plane in both eyes.
	Rect frame = pic;
	if (st.framed && st.frame_w > 0 && st.frame_h > 0) {
		float W_ = W(), H_ = H();
		frame = {st.frame_x * W_, st.frame_y * H_, st.frame_w * W_, st.frame_h * H_};
		float fx1 = frame.x + frame.w, fy1 = frame.y + frame.h;
		if (frame.y > 0) p.rrect({0, 0, W_, frame.y}, 0, tok::mat);
		if (fy1 < H_) p.rrect({0, fy1, W_, H_ - fy1}, 0, tok::mat);
		if (frame.x > 0) p.rrect({0, frame.y, frame.x, frame.h}, 0, tok::mat);
		if (fx1 < W_) p.rrect({fx1, frame.y, W_ - fx1, frame.h}, 0, tok::mat);
	}

	// The shutter blink: one black quad over the whole surface, under every
	// control (the rail's scrim and the chips stay as they are).
	if (st.shutter_veil > 0) {
		float v = std::min(1.0f, st.shutter_veil);
		p.rrect({0, 0, W(), H()}, 0, rgb(0x000000, v));
		// And a white frame inside the picture's edge. A black veil over a
		// dark picture is next to nothing (a dim room at night: the picture's
		// mean is 12 % of white, and 82 % black over it changed the screen by
		// 8 %); a white line is seen against any picture. It is at full
		// strength as soon as the veil is half closed and fades with it.
		float fa = std::min(1.0f, v * 2.0f);
		p.rrect({frame.x + 10, frame.y + 10, frame.w - 20, frame.h - 20}, 14, tok::clear, rgb(0xFFFFFF, fa), 3);
	}

	if (st.pro.grid && live) {
		// Rule of thirds over the picture: 1 px, 28 % white.
		for (int i = 1; i <= 2; i++) {
			p.line_v(frame.x + frame.w * (float)i / 3.0f - 0.5f, frame.y, frame.y + frame.h, 1, tok::grid);
			p.line_h(frame.x, frame.x + frame.w, frame.y + frame.h * (float)i / 3.0f - 0.5f, 1, tok::grid);
		}
	}
	meter_rect = {};
	if (st.meter.visible && live) meter(p, st);
	reticle(p, st, t, pic);

	// Chips stop short of whatever shares their row: the open pro panel
	// (landscape), the pro button when it lives in the picture, the edge.
	float limit = pic.x + pic.w - 16;
	if (!L.pro_in_rail) limit = std::min(limit, L.pro.x - 8);
	if (!L.portrait && pro_open.to > 0)
		limit = std::min(limit, pic.x + pic.w - lay::kPanelGap - std::min(lay::kPanelW, pic.w - 32) - 12);
	chips(p, st, lay::kEdge, pic.y + lay::kChipTop, limit);

	std::string hint = !st.notice.empty()    ? st.notice
	                   : !st.viewer_tracked ? str::kHintViewerLost
	                   : st.can_focus       ? str::kHintFocus
	                                        : str::kHintDepth;
	if (hint_on.to > 0) last_hint = hint;
	float hint_w = pic.w - 32 - (L.thumb_in_rail ? 0 : 2 * (L.thumb + 24));
	pill(p, pic.x + pic.w * 0.5f, pic.y + pic.h - 26, last_hint, hint_on.value(t), hint_w);

	record_pill(p, st);
	warning_card(p, st);
	camera_card(p, st, pic);
	if (float ba = busy_on.value(t); ba > 0) {
		// Three dots, one after the other, in the middle of the picture: flat,
		// small, no words (UI.md "States not drawn").
		for (int i = 0; i < 3; i++) {
			float ph = (float)std::fmod(t * 1.25 - 0.16 * i, 1.0);
			if (ph < 0) ph += 1.0f;
			float pulse = ph < 0.5f ? std::sin(ph * 2.0f * 3.14159265f) : 0.0f;
			p.circle(pic.x + pic.w * 0.5f + (float)(i - 1) * 18.0f, pic.y + pic.h * 0.5f, 7.0f,
			         rgb(0xFFFFFF, ba * (0.30f + 0.60f * pulse)));
		}
	}
	rail(p, st, t);
	pro_panel(p, st, t);
	source_panel(p, st, t);
}

void Ui::Impl::paint_review(Painter &p, const State &st, double t)
{
	const ReviewState &rv = st.review;
	float W_ = W(), H_ = H();
	p.controls_off = rv.confirm_delete;  // the delete card is modal: only its buttons are controls

	// Top bar: 72, scrim, padding 0 20, space-between [back][centre][2D, delete].
	p.rrect({0, 0, W_, lay::kTopBar}, 0, tok::scrim);
	p.absorb({0, 0, W_, lay::kTopBar});
	float cy = lay::kTopBar * 0.5f;
	float back_w = 6 + 22 + 8 + text.measure(str::kCamera, ts::back) + 12;
	bool two_d = rv.show_2d || !st.viewer_tracked;
	TextStyle s3 = ts::chip3d;
	if (two_d) s3.color = tok::ink_dim;
	const char *dim = two_d ? str::k2D : str::k3D;
	float chip_w = text.measure(dim, s3) + 18;
	float b2d_w = std::max(44.0f, text.measure(str::k2D, ts::small_button) + 24);
	float right_w = b2d_w + 6 + 44;
	// The centre group gives way first: info, then the date, end in "…".
	float centre_room = W_ - 40 - back_w - right_w - 2 * 12;
	std::string when = rv.when, info = rv.info;
	float when_w = text.measure(when, ts::when), info_w = text.measure(info, ts::info);
	if (chip_w + 10 + when_w + 10 + info_w > centre_room) {
		info = fit(info, ts::info, centre_room - chip_w - 10 - when_w - 10);
		if (text.measure(info, ts::info) < 48) info.clear();
		info_w = info.empty() ? 0 : text.measure(info, ts::info);
		if (chip_w + 10 + when_w + (info.empty() ? 0 : 10 + info_w) > centre_room) {
			when = fit(when, ts::when, centre_room - chip_w - 10);
			when_w = when.empty() ? 0 : text.measure(when, ts::when);
		}
	}
	float centre_w = chip_w + (when.empty() ? 0 : 10 + when_w) + (info.empty() ? 0 : 10 + info_w);
	float free = W_ - 40 - back_w - centre_w - right_w;
	{
		Rect b{20, cy - 22, back_w, 44};
		float pr = press_anim(kCtlBack).value(t);
		if (pr > 0) p.rrect(b, 12, rgb(0xFFFFFF, 0.12f * pr));
		p.icon(Icon::Back, b.x + 6, cy - 11, 22, tok::ink);
		p.owner = kCtlBack;
		p.text(b.x + 36, cy - lh(15) * 0.5f, str::kCamera, ts::back);
		p.owner = 0;
		p.hit(kCtlBack, b);
	}
	if (centre_room >= chip_w) {
		float x = 20 + back_w + std::max(12.0f, free * 0.5f);
		float ch = lh(12) + 10;
		p.rrect({x, cy - ch * 0.5f, chip_w, ch}, 6, two_d ? tok::scrim_light : tok::ink);
		p.text(x + 9, cy - ch * 0.5f + 5, dim, s3);
		x += chip_w + 10;
		if (!when.empty()) {
			p.text(x, cy - lh(15) * 0.5f, when, ts::when);
			x += when_w + 10;
		}
		if (!info.empty()) p.text(x, cy - lh(13) * 0.5f, info, ts::info);
	}
	{
		float x = W_ - 20 - right_w;
		Rect b{x, cy - 22, b2d_w, 44};
		float pr = press_anim(kCtlToggle2D).value(t);
		p.rrect(b, 12, rv.show_2d ? tok::ink : rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		TextStyle bs = ts::small_button;
		if (rv.show_2d) bs.color = tok::ground;
		float tw = text.measure(str::k2D, bs);
		p.owner = kCtlToggle2D;
		p.text(b.x + (b.w - tw) * 0.5f, cy - lh(13) * 0.5f, str::k2D, bs);
		p.owner = 0;
		p.hit(kCtlToggle2D, b);
		Rect d{x + b2d_w + 6, cy - 22, 44, 44};
		pr = press_anim(kCtlDelete).value(t);
		p.rrect(d, 12, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
		p.icon(Icon::Trash, d.x + 12, d.y + 12, 20, tok::ink);
		p.hit(kCtlDelete, d);
	}

	// Bottom bar: bg .78, padding 18 24, gap 36: [slider][slider][actions] in
	// one row; on narrow surfaces the actions take a second row.
	float col_h = lh(14) + 8 + 28;
	float bd = border(1.5f);
	const bool player = rv.can_open_in_player;  // hidden when nothing would open it
	float player_w = player ? bd * 2 + 18 + 20 + 8 + text.measure(str::kOpenInPlayer, ts::action) + 18 : 0;
	// The mock-up's size; while a post runs, wide enough for its progress label.
	float gallery_w = 20 + 20 + 8 +
	                  std::max(text.measure(str::kPostToGallery, ts::primary),
	                           rv.post_busy ? text.measure(rv.post_label, ts::primary) : 0.0f) +
	                  20;
	float actions_w = (player ? player_w + 10 : 0) + gallery_w;
	bool first_col = rv.is_video || rv.has_depth_map;
	int ncol = first_col ? 2 : 1;
	// A slider column needs its label and value side by side (never cut):
	// one row [sliders][actions] when that fits, else the actions get a row,
	// else every slider gets its own row too.
	float need = 0;
	{
		float vmax = std::max(text.measure(str::kAsShot + std::string(str::kDot) + "10.0 m", ts::review_value),
		                      text.measure("00:00:00 / 00:00:00", ts::review_value));
		for (const char *l : {str::kBlur, str::kDepthPlane, str::kClip})
			need = std::max(need, text.measure(l, ts::review_section) + 16 + vmax);
		need = std::max(need, 160.0f);
		if (rv.is_video) need += 60;  // the play / pause button before the scrubber
	}
	float one_row_col = (W_ - 48 - actions_w - 36.0f * (float)ncol) / (float)ncol;
	float two_row_col = (W_ - 48 - 36.0f * (float)(ncol - 1)) / (float)ncol;
	int arrangement = one_row_col >= need ? 0 : two_row_col >= need ? 1 : 2;
	int slider_rows = arrangement == 2 ? ncol : 1;
	float rows_h = (float)slider_rows * col_h + (float)(slider_rows - 1) * 16;
	float bar_h = arrangement == 0 ? 36 + std::max(52.0f, col_h) : 18 + rows_h + 16 + 52 + 18;
	bool two_rows = arrangement != 0;
	float by = H_ - bar_h;
	p.rrect({0, by, W_, bar_h}, 0, tok::scrim_rec);
	p.absorb({0, by, W_, bar_h});
	float col_w = arrangement == 0 ? one_row_col : arrangement == 1 ? two_row_col : W_ - 48;
	float ytop = two_rows ? by + 18 : by + bar_h * 0.5f - col_h * 0.5f;
	float acy = two_rows ? by + 18 + rows_h + 16 + 26 : by + bar_h * 0.5f;
	// next column: to the right, or (stacked) the next row
	auto advance = [&](float *x_, float *y_) {
		if (arrangement == 2) {
			*y_ += col_h + 16;
		} else {
			*x_ += col_w + 36;
		}
	};
	float x = 24;
	if (first_col) {
		if (rv.is_video) {
			// [play / pause][CLIP scrubber]: a 48 round control button centred on the track.
			const float bcy = ytop + lh(14) + 8 + 14, sx = x + 60, sw = col_w - 60;
			float pr = press_anim(kCtlPlayPause).value(t);
			p.circle(x + 24, bcy, lay::kRound, rgb(0xFFFFFF, 0.12f + 0.12f * pr));
			p.icon(rv.playing ? Icon::Pause : Icon::Play, x + 14, bcy - 10, 20, tok::ink);
			p.hit(kCtlPlayPause, {x, bcy - 24, 48, 48});
			double pos = rv.position * rv.duration_s;
			if (drag_ctl == kCtlScrubSlider) pos = drag_value * rv.duration_s;
			std::string v = format_clock(pos) + " / " + format_clock(rv.duration_s);
			slider_header(p, sx, ytop, sw, str::kClip, v, ts::review_section, ts::review_value);
			slider_ui(p, kCtlScrubSlider, {sx, ytop + lh(14) + 8, sw, 28}, rv.position, true, -1, tok::clear);
		} else {
			float b = drag_ctl == kCtlBlurSlider ? drag_value : rv.blur;
			const char *lvl = b <= 0.005f ? str::kBlurOff : b <= 0.5f ? str::kBlurSoft : b <= 0.8f ? str::kBlurMedium : str::kBlurStrong;
			TextStyle vs = ts::review_value;
			vs.color = tok::accent;
			slider_header(p, x, ytop, col_w, str::kBlur, lvl, ts::review_section, vs);
			slider_ui(p, kCtlBlurSlider, {x, ytop + lh(14) + 8, col_w, 28}, rv.blur, true, -1, tok::clear);
		}
		advance(&x, &ytop);
	}
	{
		float v = drag_ctl == kCtlReviewPlaneSlider ? drag_value : rv.depth_plane;
		bool as_shot = std::abs(v - rv.depth_plane_as_shot) < 0.002f;
		std::string val = !rv.depth_plane_has_distance ? std::string(as_shot ? str::kAsShot : str::kAdjusted)
		                  : as_shot ? std::string(str::kAsShot) + str::kDot + format_distance(rv.depth_plane_m)
		                            : format_distance(rv.depth_plane_m);
		slider_header(p, x, ytop, col_w, str::kDepthPlane, val, ts::review_section, ts::review_value);
		slider_ui(p, kCtlReviewPlaneSlider, {x, ytop + lh(14) + 8, col_w, 28}, rv.depth_plane, false,
		          rv.depth_plane_as_shot, tok::accent);
		x += col_w + 36;
	}
	{
		float ax = x, pw = player_w, gw = gallery_w;
		if (two_rows) {
			// Equal buttons across the bar, labels centred (cut if need be).
			pw = gw = player ? (W_ - 48 - 10) * 0.5f : W_ - 48;
			ax = 24;
		}
		float pr = 0;
		if (player) {
			Rect b{ax, acy - 26, pw, 52};
			pr = press_anim(kCtlOpenInPlayer).value(t);
			p.rrect(b, 14, rgb(0xFFFFFF, 0.10f * pr), rgb(0xFFFFFF, 0.55f), 1.5f);
			std::string pl = fit(str::kOpenInPlayer, ts::action, pw - bd * 2 - 36 - 28);
			float pcw = 28 + text.measure(pl, ts::action);
			float px0 = b.x + (two_rows ? (pw - pcw) * 0.5f : bd + 18);
			p.icon(Icon::Player, px0, acy - 10, 20, tok::ink);
			p.owner = kCtlOpenInPlayer;
			p.text(px0 + 28, acy - lh(15) * 0.5f, pl, ts::action);
			p.owner = 0;
			p.hit(kCtlOpenInPlayer, b);
		}
		// Post to Gallery: drawn dimmed while it is not available ("coming
		// soon"); a tap still reaches the host, which says so.
		const float pa_g = p.alpha;
		if (!rv.post_available) p.alpha *= 0.45f;
		Rect g{player ? ax + pw + 10 : ax, acy - 26, gw, 52};
		pr = press_anim(kCtlPostToGallery).value(t);
		p.rrect(g, 14, tok::ink);
		if (pr > 0) p.rrect(g, 14, rgb(0x0B0C0F, 0.12f * pr));
		// While a post runs the same button reads its progress and cancels it.
		const std::string glabel = rv.post_label.empty() ? std::string(str::kPostToGallery) : rv.post_label;
		std::string gl = fit(glabel, ts::primary, gw - 40 - 28);
		float gcw = 28 + text.measure(gl, ts::primary);
		float gx0 = g.x + (two_rows ? (gw - gcw) * 0.5f : 20);
		p.icon(rv.post_busy ? Icon::Close : Icon::Upload, gx0, acy - 10, 20, tok::ground);
		p.owner = kCtlPostToGallery;
		p.text(gx0 + 28, acy - lh(15) * 0.5f, gl, ts::primary);
		p.owner = 0;
		p.hit(kCtlPostToGallery, g);
		p.alpha = pa_g;
	}

	picture = {0, lay::kTopBar * s, W_ * s, (by - lay::kTopBar) * s};
	// "Saved sharp..." pill: left 24, 24 under the top bar.
	float ha = review_hint_on.value(t);
	if (ha > 0 && lay::kTopBar + 24 + lh(13) + 16 + 12 <= by) {  // only where it clears the bottom bar
		std::string h = fit(rv.is_video ? str::kReviewHintVideo : rv.has_depth_map ? str::kReviewHintStill : str::kReviewHintNoBlur,
		                    ts::hint, W_ - 48 - 28);
		float pa = p.alpha;
		p.alpha *= ha;
		float tw = text.measure(h, ts::hint), ph = lh(13) + 16;
		p.rrect({24, lay::kTopBar + 24, tw + 28, ph}, ph * 0.5f, tok::scrim_light);
		p.text(24 + 14, lay::kTopBar + 24 + 8, h, ts::hint);
		p.alpha = pa;
	}
	review_overlays(p, rv, t, {0, lay::kTopBar, W_, by - lay::kTopBar});
}

// The Review screen's picture overlays: the edge arrows (a newer / an older
// capture), "Loading…", the cannot-open card, a notice pill above the bottom
// bar, and the delete confirmation (modal: a dim layer takes every other tap).
void Ui::Impl::review_overlays(Painter &p, const ReviewState &rv, double t, Rect pic)
{
	const float cy = pic.y + pic.h * 0.5f;
	if (!rv.confirm_delete) {
		struct Arrow {
			bool on;
			int id;
			float x;
			Icon icon;
		} arrows[2] = {{rv.has_prev, kCtlReviewPrev, pic.x + 16, Icon::Back},
		               {rv.has_next, kCtlReviewNext, pic.x + pic.w - 16 - lay::kRound, Icon::Forward}};
		for (const Arrow &a : arrows) {
			if (!a.on || pic.h < lay::kRound + 16) continue;
			float pr = press_anim(a.id).value(t);
			p.circle(a.x + 24, cy, lay::kRound, mix(tok::scrim, rgb(0x2A2B30, 0.9f), pr));
			p.icon(a.icon, a.x + 13, cy - 11, 22, tok::ink);
			p.hit(a.id, {a.x, cy - 24, lay::kRound, lay::kRound});
		}
	}
	if (!rv.error.empty()) {
		// Panel-style card, one sentence, no action (Back and the arrows still work).
		std::string m = fit(rv.error, ts::row_label, pic.w - 32 - 48);
		float tw = text.measure(m, ts::row_label), cw = tw + 48, ch = 24 + lh(15) + 24;
		Rect r{pic.x + (pic.w - cw) * 0.5f, cy - ch * 0.5f, cw, ch};
		p.rrect(r, 20, tok::panel, tok::panel_border, 1);
		p.text(r.x + 24, r.y + 24, m, ts::row_label);
	} else if (rv.loading) {
		pill(p, pic.x + pic.w * 0.5f, cy + (lh(13) + 16) * 0.5f, str::kLoading, 1.0f, pic.w - 32);
	}
	if (!rv.notice.empty()) pill(p, pic.x + pic.w * 0.5f, pic.y + pic.h - 16, rv.notice, 1.0f, pic.w - 32);
	if (!rv.confirm_delete) return;

	// Delete? card: panel style, title 15/600 + one line 13/400, then
	// [Cancel] (outlined) [Delete] (white, the action), 44 tall, r12.
	p.rrect({0, 0, W(), H()}, 0, rgb(0x0A0B0E, 0.5f));
	p.absorb({0, 0, W(), H()});
	p.controls_off = false;
	const std::string title = rv.is_video ? str::kDeleteClip : str::kDeletePhoto;
	const float room = std::min(pic.w, W()) - 32 - 48;
	const std::string body = fit(str::kDeleteWhere, ts::card_body, room);
	const float bw_c = text.measure(str::kCancel, ts::action) + 40, bw_d = text.measure(str::kDelete, ts::card_action) + 40;
	const float bw = std::max(bw_c, bw_d);
	const float inner = std::max({text.measure(title, ts::card_title), text.measure(body, ts::card_body), 2 * bw + 10});
	const float cw = inner + 48, ch = 24 + lh(15) + 4 + lh(13) + 20 + 44 + 24;
	Rect r{(W() - cw) * 0.5f, cy - ch * 0.5f, cw, ch};
	p.rrect(r, 20, tok::panel, tok::panel_border, 1);
	p.absorb(r);
	p.text(r.x + 24, r.y + 24, title, ts::card_title);
	p.text(r.x + 24, r.y + 24 + lh(15) + 4, body, ts::card_body);
	const float by2 = r.y + ch - 24 - 44;
	Rect bc{r.x + cw - 24 - 2 * bw - 10, by2, bw, 44}, bd2{r.x + cw - 24 - bw, by2, bw, 44};
	float pr = press_anim(kCtlDeleteCancel).value(t);
	p.rrect(bc, 12, rgb(0xFFFFFF, 0.10f * pr), rgb(0xFFFFFF, 0.55f), 1.5f);
	p.owner = kCtlDeleteCancel;
	p.text(bc.x + (bw - text.measure(str::kCancel, ts::action)) * 0.5f, by2 + (44 - lh(15)) * 0.5f, str::kCancel, ts::action);
	p.owner = 0;
	p.hit(kCtlDeleteCancel, bc);
	pr = press_anim(kCtlDeleteConfirm).value(t);
	p.rrect(bd2, 12, tok::ink);
	if (pr > 0) p.rrect(bd2, 12, rgb(0x0B0C0F, 0.12f * pr));
	p.owner = kCtlDeleteConfirm;
	p.text(bd2.x + (bw - text.measure(str::kDelete, ts::card_action)) * 0.5f, by2 + (44 - lh(15)) * 0.5f, str::kDelete,
	       ts::card_action);
	p.owner = 0;
	p.hit(kCtlDeleteConfirm, bd2);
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
	reset_input();  // the layout a gesture started on is gone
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
	m_->hits.clear();
	m_->pro_scroll = 0;
}

void Ui::touch(const TouchEvent &e) { m_->queue.push_back(e); }

void Ui::reset_input()
{
	m_->queue.clear();
	m_->cancel_gesture();
	m_->last_tap_t = -1e9;
}

const DrawList &Ui::update(const State &st, double t)
{
	Impl &m = *m_;
	m.now = t;
	for (const TouchEvent &e : m.queue) m.process_touch(e, st);
	m.queue.clear();
	// A gesture whose pointer has not been heard from for 30 s lost its Up.
	if (m.g_active && t - m.g_seen > 30.0) m.cancel_gesture();
	m.animate(st, t);
	for (int attempt = 0; attempt < 2; attempt++) {
		m.dl.width = m.w;
		m.dl.height = m.h;
		m.dl.prims.clear();
		Painter p(m.dl, m.atlas, m.text, m.icons, m.s);
		m.paint(p, st, t);
		m.hits = std::move(p.hits);
		m.runs = std::move(p.runs);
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
		if (it->id == id && (it->kind == HitKind::Button || it->kind == HitKind::Slider)) {
			*out = it->r;
			return true;
		}
	}
	return false;
}

std::vector<Ui::LayoutItem> Ui::layout_controls() const
{
	std::vector<LayoutItem> v;
	for (const Hit &h : m_->hits)
		if (h.id > 0 && (h.kind == HitKind::Button || h.kind == HitKind::Slider))
			v.push_back({h.id, h.raw, h.r, h.clipped});
	return v;
}

std::vector<Ui::TextItem> Ui::layout_texts() const
{
	std::vector<TextItem> v;
	for (const TextRunRec &r : m_->runs) v.push_back({r.owner, r.rect, r.text});
	return v;
}

}  // namespace camui
