// DXR Camera — UI module (camui).
//
// A self-contained UI layer: a pure function of a plain State (owned by the
// host) plus a little animation state, producing
//   (a) draw data for one frame (DrawList), and
//   (b) user intents from touch input (Intent).
// No dependency on the camera, OpenXR, the session or any graphics API. The
// Vulkan backend lives in camui/vk_renderer.h.
//
// Coordinates: the UI is laid out in dp for a 1280x800 dp reference and drawn
// in surface pixels; `density` is pixels per dp (2.0 on a 2560x1600 tablet).
// Spec: docs/UI.md and the mock-ups in docs/ui/.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace camui {

// ─── State (host-owned, read every frame) ──────────────────────────────────

enum class Screen { Viewfinder, Review };
enum class Mode { Photo, Video };
enum class RecState { Idle, Recording, Paused };
enum class FocusMode { Linked, Lock, Manual };
enum class DepthPlaneMode { FollowSubject, Hold };
// Capture sizes (Pro panel; both keep the full field of view, both eyes full width).
enum class PhotoSize { Full, Fast };    // Full: the camera's full still (a few seconds); Fast: the stream frame, at once
enum class VideoSize { Full, Smooth };  // Full: the largest stream mode; Smooth: the next smaller one (low light)
enum class Warning { None, TooNear, TooDeep };
// WaitingForPermission (appended): the camera waits for the user's permission
// (the app's CAMERA permission, or the runtime's consent dialog); the card's
// action asks again (CameraCardAction).
enum class CameraStatus { Live, Paused, Unavailable, WaitingForPermission };

// Image slots the host fills (camui::VkRenderer::set_image). Slot 0 is the
// UI's own glyph atlas and never a host image.
enum ImageSlot : uint32_t { kSlotAtlas = 0, kSlotThumbnail = 1, kSlotUser = 2 };

struct ReticleState {
	bool visible = false;
	float x = 0.5f, y = 0.5f;   // centre, normalised to the picture rect
	float distance_m = 0.0f;     // <= 0: no distance shown
	std::string distance_text;   // the distance as the host words it (the meter's formatter); overrides distance_m
	bool locked = false;         // subject lock (shown while recording)
	uint32_t serial = 0;         // bump on every tap/set: restarts appear + idle timer
};

// Depth meter positions are fractions of the bar: 0 = FAR end (top),
// 1 = NEAR end (bottom). `screen` is the centre of the screen-plane tick.
struct DepthMeterState {
	bool visible = true;
	float comfort_far = 0.214f, comfort_near = 0.810f;  // the outlined comfortable box
	float scene_far = 0.310f, scene_near = 0.714f;      // the scene's near-to-far range
	float screen = 0.556f;                              // screen plane
	std::string near_label, far_label;                  // distances at the scene's ends ("" = none)
	std::string screen_label;                           // the screen plane's distance, beside SCREEN ("" = none)
};

struct WarningState {
	Warning kind = Warning::None;
	float suggest_m = 0.6f;        // "Step back to about 0.6 m"
	bool offer_front_camera = true;  // TooNear on the rear pair: show "Use front camera"
};

struct ProState {
	bool open = false;
	FocusMode focus_mode = FocusMode::Linked;
	float focus_m = 1.4f;          // current focus distance; INFINITY allowed
	// The lens reports no distances (an UNCALIBRATED focus): the slider is a
	// relative near..far control, with no distance shown and its ends labelled
	// "Near" / "Far"; the reticle shows no distance either (distance_m 0).
	bool focus_relative = false;
	DepthPlaneMode depth_plane = DepthPlaneMode::FollowSubject;
	float depth_plane_m = 1.4f;    // shown as "Held · 1.4 m" when Hold
	float ev = 0.0f, ev_min = -3.0f, ev_max = 3.0f;
	bool grid = false, keep_originals = false, depth_guide = true;
	// Capture sizes (appended), per eye. A section is shown only when both of
	// its sizes are non-zero (the host zeroes them when the camera offers one).
	PhotoSize photo_size = PhotoSize::Fast;
	uint32_t photo_full_w = 0, photo_full_h = 0, photo_fast_w = 0, photo_fast_h = 0;
	VideoSize video_size = VideoSize::Full;
	uint32_t video_full_w = 0, video_full_h = 0, video_smooth_w = 0, video_smooth_h = 0;
	// Appended: a host whose camera takes no exposure compensation, or that has
	// no originals to keep, leaves those rows out (the defaults draw the mock-up).
	bool show_exposure = true, show_keep_originals = true;
};

// The camera picker (appended; the desktop app, where the app opens the
// cameras itself). With `available` the camera-name chip is a button that
// opens a panel under it: the cameras, how the two eyes lie in the frame, and
// "Look for cameras again". Off by default: the phone app has no picker.
struct SourceState {
	struct Item {
		std::string name;
		std::string detail;        // second line ("3840 x 2160, 60 fps", "Not a camera to film with")
		bool blocked = false;      // listed, never selectable
	};
	bool available = false;
	bool open = false;
	std::vector<Item> items;
	int selected = -1;
	bool show_layout = true;       // false: no layout / eye-swap rows (nothing open)
	int layout = 0;                // 0 automatic, 1 half side by side, 2 full side by side
	std::string layout_text;       // what is in force ("Half side by side"), beside the section title
	bool swap_eyes = false;
	// The microphone (a host that records sound): a row under the cameras that
	// opens the list of microphones in the panel's place.
	bool show_mic = false;
	bool mic_open = false;
	std::string mic_text;          // the one in force, under the row's title
	std::vector<Item> mics;
	int mic_selected = -1;
};

struct ReviewState {
	bool is_video = false;
	bool has_depth_map = true;     // stills: background blur slider shown only with a depth map
	bool show_2d = false;
	std::string when = "Today, 10:42";
	std::string info = "Rear camera \xC2\xB7 4096 \xC3\x97 3072 per eye";
	float blur = 0.38f;            // 0..1
	float depth_plane = 0.54f;     // 0..1 along the slider
	float depth_plane_as_shot = 0.54f;
	float depth_plane_m = 1.4f;
	float position = 0.0f;         // video scrubber 0..1
	double duration_s = 0.0;
	bool hint_visible = true;
	// The app's first Review stage (appended; the defaults draw the mock-up):
	bool depth_plane_has_distance = true;  // false (no calibration): the value reads "As shot" / "Adjusted"
	bool playing = false;                  // clips: the play / pause button beside the scrubber
	bool can_open_in_player = true;        // false hides "Open in Player"
	bool post_available = true;            // false: "Post to Gallery" dimmed; a tap still emits PostToGallery
	bool post_busy = false;                // a post of this capture runs: the button shows post_label and a close
	                                       // icon; a tap (PostToGallery) cancels it
	std::string post_label;                // "" = "Post to Gallery"; e.g. "Uploading… 42 %" while busy
	bool has_prev = false, has_next = false;  // a newer / an older capture: edge arrows, and swipes
	bool confirm_delete = false;           // the delete confirmation card (modal)
	std::string notice;                    // a one-line pill above the bottom bar ("" = none)
	bool loading = false;                  // "Loading…" in the picture
	std::string error;                     // the capture cannot be shown: a card with this sentence ("" = none)
};

struct State {
	Screen screen = Screen::Viewfinder;

	// Chips (top left)
	bool viewer_tracked = true;          // false: "2D" chip + "Showing 2D..." hint
	std::string camera_name = "Rear camera";
	std::string capture_text = "4096 \xC3\x97 3072 per eye";  // third chip; empty hides it
	bool can_focus = true;               // false on fixed-focus (front) cameras
	// false: the device has cameras of one facing only; no flip button (the
	// mode switch and the shutter re-centre in the rail).
	bool can_flip = true;
	CameraStatus camera_status = CameraStatus::Live;
	// The card shown while the camera is not Live: the host may replace its
	// sentence and its button label (empty = the status's own), or hide the
	// button when there is nothing the user can do (no CameraCardAction then).
	std::string camera_message;
	std::string camera_action;
	bool camera_action_hidden = false;
	// The camera is starting or switching and the user has nothing to do or
	// read: no card. After a quarter of a second three small dots pulse in
	// the middle of the picture (a fast switch shows nothing at all).
	bool camera_busy = false;

	// Capture
	Mode mode = Mode::Photo;
	RecState rec = RecState::Idle;
	double rec_elapsed_s = 0.0;
	double clip_target_s = 0.0;          // 0: no target (no progress line)
	bool thumbnail_available = true;
	float thumbnail_aspect = 1.0f;       // width / height of the image in kSlotThumbnail
	// Bump when a new capture's image arrives in kSlotThumbnail: the thumbnail
	// pops once (the "saved" confirmation). The first value seen does not pop.
	uint32_t thumbnail_serial = 0;
	// The shutter blink (appended): a black veil of this opacity (0 none .. 1)
	// over the picture and under every control, flat like the rest of the UI;
	// the shutter's disc stays pressed in while it is up. The host animates it
	// (it knows when the camera's stream is past the still).
	float shutter_veil = 0.0f;

	// The picture shape button (appended; rail, after the pro button): its
	// label is the shape the next photo has, "4:3" (the camera's whole picture)
	// or "16:10" (the picture fills the screen and the photo is cut to it); a
	// tap emits SetPictureShape with the other one. Empty = no button. Hidden
	// in Video mode and while recording (a clip always fills the screen).
	std::string shape_label;
	bool shape_fill = false;             // the shape in force: false whole picture, true fill
	// Whole-picture framing (appended): the host shows the camera's whole
	// picture inside this rect (fractions of the surface, y down) and nothing
	// of it is cut. The UI then paints everything outside the rect opaque
	// (the rail included: controls sit beside the picture, not over it), and
	// the grid divides the frame. false: the picture fills the surface.
	bool framed = false;
	float frame_x = 0, frame_y = 0, frame_w = 1, frame_h = 1;

	ReticleState reticle;
	DepthMeterState meter;
	WarningState warning;
	bool hint_visible = false;           // the first-sessions hint pill
	// A one-line notice in the hint pill (e.g. "Recording stopped: the camera
	// restarted"), shown while non-empty, over any other hint. The host clears it.
	std::string notice;
	ProState pro;
	ReviewState review;
	// Appended: false hides the PHOTO / VIDEO switch (a host that cannot
	// record); the shutter re-centres in the rail.
	bool can_pause = true;               // false: no pause and no photo button beside the stop button
	bool can_record = true;
	SourceState source;
};

// ─── Intents (UI -> host) ──────────────────────────────────────────────────

enum class IntentKind {
	Shutter,            // photo: take; video: start / stop recording
	PhotoWhileRecording,
	PauseResume,
	SetMode,            // value: 0 photo, 1 video
	Flip,               // switch front / rear
	SetProOpen,         // value: 0 close, 1 open
	SetFocusMode,       // value: (int)FocusMode
	SetFocusDistance,   // value: metres (INFINITY at the end); phase
	SetDepthPlaneMode,  // value: (int)DepthPlaneMode
	SetExposure,        // value: EV; phase
	SetGrid, SetKeepOriginals, SetDepthGuide,  // value: 0 / 1
	TapPicture,         // x, y: normalised to the picture rect
	DoubleTapPicture,   // x, y
	OpenReview,
	Back,
	Toggle2D,           // value: new show_2d (0 / 1)
	Delete,
	OpenInPlayer,
	PostToGallery,
	SetBlur,            // value 0..1; phase
	SetReviewDepthPlane,  // value 0..1; phase
	Scrub,              // value 0..1; phase
	WarningAction,      // the warning card's button ("Use front camera")
	CameraCardAction,   // the paused / unavailable card's button
	ReviewPrev,         // Review: the newer capture (left arrow; value 1 = a swipe)
	ReviewNext,         // Review: the older capture (right arrow; value 1 = a swipe)
	PlayPause,          // Review, clips: play / pause
	ConfirmDelete,      // the confirmation card's Delete
	CancelDelete,       // the confirmation card's Cancel
	SetPhotoSize,       // value: (int)PhotoSize
	SetVideoSize,       // value: (int)VideoSize
	SetPictureShape,    // value: 0 whole picture, 1 fill the screen
	SetSourceOpen,      // value: 0 close, 1 open (the camera picker)
	SelectSource,       // value: index into SourceState::items
	SetSourceLayout,    // value: 0 automatic, 1 half, 2 full side by side
	SetSwapEyes,        // value: 0 / 1
	RescanSources,      // look for cameras again
	SetMicOpen,         // value: 1 the microphone list, 0 back to the cameras
	SelectMic,          // value: index into SourceState::mics
};

// Slider gestures: Begin, Change..., then End (commit) or Cancel (the touch
// was cancelled by the system: restore `value`, the value before the drag).
enum class Phase { None, Begin, Change, End, Cancel };

struct Intent {
	IntentKind kind;
	float value = 0.0f;
	float x = 0.0f, y = 0.0f;
	Phase phase = Phase::None;
};

// ─── Touch input (host -> UI) ──────────────────────────────────────────────

enum class TouchType { Down, Move, Up, Cancel };

struct TouchEvent {
	TouchType type;
	int pointer_id = 0;
	float x = 0, y = 0;   // surface pixels, same space as the DrawList
	double t = 0;         // seconds, same clock as update()
};

// ─── Draw data (UI -> renderer) ────────────────────────────────────────────

enum class PrimKind : uint32_t {
	RRect = 0,   // rounded rect: fill + inside stroke, per-corner radii
	Mask = 1,    // atlas coverage (glyphs, icons, shadows) x fill colour
	Image = 2,   // host image in `image` slot, clipped to the rounded `shape`
};

// One instanced quad. Colours are straight (non-premultiplied) sRGB-encoded
// RGBA in 0..1; the renderer blends premultiplied in the target's encoding.
struct Prim {
	float quad[4];    // x0 y0 x1 y1, pixels: the area drawn (clips the shape)
	float shape[4];   // x0 y0 x1 y1, pixels: the rounded rect (RRect, Image clip)
	float radii[4];   // tl tr br bl, pixels
	float fill[4];
	float stroke[4];
	float params[4];  // [0] stroke width px, [1] kind, [2] global alpha, [3] unused
	float uv[4];      // u0 v0 u1 v1 (Mask: atlas; Image: image)
	uint32_t image = kSlotAtlas;
};

struct AtlasView {
	const uint8_t *pixels = nullptr;  // R8, `size` x `size`
	int size = 0;
	// Rows [dirty_y0, dirty_y1) changed since the last take_atlas_dirty().
	int dirty_y0 = 0, dirty_y1 = 0;
	uint64_t generation = 0;  // bumps when the atlas is reset (all rows dirty)
	int used_rows = 0;        // rows [0, used_rows) hold glyphs; the rest is never sampled
};

struct DrawList {
	int width = 0, height = 0;  // surface pixels
	std::vector<Prim> prims;    // painter's order
};

// A host image in `slot` covering x0,y0..x1,y1 pixels (object-fit: cover for
// `aspect` = image width / height; 0 = stretch). For hosts and the preview
// tool that want to put something under or over the UI in the same pass.
Prim make_image_prim(uint32_t slot, float x0, float y0, float x1, float y1, float aspect = 0.0f);

// ─── The UI ────────────────────────────────────────────────────────────────

struct Rect {
	float x = 0, y = 0, w = 0, h = 0;
	bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

class Ui {
public:
	Ui();
	~Ui();
	Ui(const Ui &) = delete;
	Ui &operator=(const Ui &) = delete;

	// Surface size in pixels and density in pixels per dp. Call on every
	// change (rotation, resize); cheap when unchanged.
	void set_viewport(int width_px, int height_px, float density);

	// Queue a touch event; processed by the next update() against the layout
	// the user saw (the previous frame's). Not thread-safe: call from the
	// thread that calls update(), or serialise.
	void touch(const TouchEvent &e);

	// Drop any gesture in progress (and queued touches) as if cancelled: a
	// slider being dragged emits Phase::Cancel with its value from before the
	// drag. Call on pause, focus loss and surface changes; set_viewport()
	// calls it when the size or density changes.
	void reset_input();

	// One frame: process queued touches, advance animations to `time_s`
	// (seconds, monotonic, any epoch), lay out and paint. Returns the frame's
	// draw data, valid until the next update().
	const DrawList &update(const State &state, double time_s);

	// Intents produced since the last call, in order.
	std::vector<Intent> take_intents();

	// Jump every animation to its end state at the next update() (first
	// frame, screenshots, tests).
	void settle();

	// The glyph/icon atlas the DrawList's Mask prims sample (slot 0).
	AtlasView atlas() const;
	void clear_atlas_dirty();

	// The picture rect (pixels) of the last update(): picture taps are
	// normalised to it. The viewfinder's is the surface minus the rail.
	Rect picture_rect() const;

	// Hit-test the last frame's layout: the control id under (x, y) pixels,
	// or -1 for the picture, -2 for chrome that is not a control.
	int hit_test(float x, float y) const;
	// The rect (pixels) of control `id` in the last frame, or false.
	bool control_rect(int id, Rect *out) const;

	// The last frame's layout, for tests and tools: every touch target and
	// every text run, in pixels.
	struct LayoutItem {
		int id;
		Rect drawn;       // the control as drawn
		Rect target;      // its touch target (>= 44 dp, clipped by a scroll view)
		bool clipped;     // partly scrolled out of view
	};
	struct TextItem {
		int owner;  // the control the text labels; 0 chrome; -1 picture overlay (meter, reticle)
		Rect rect;  // line box
		std::string text;
	};
	std::vector<LayoutItem> layout_controls() const;
	std::vector<TextItem> layout_texts() const;

	struct Impl;

private:
	Impl *m_;
};

// The picker lists at most this many cameras.
constexpr int kMaxSourceItems = 16;

// Control ids (hit_test / control_rect), stable for tests and hosts.
enum ControlId : int {
	kCtlPro = 1, kCtlModePhoto, kCtlModeVideo, kCtlShutter, kCtlFlip, kCtlThumbnail,
	kCtlPhotoWhileRec, kCtlPause,
	kCtlProClose, kCtlFocusLinked, kCtlFocusLock, kCtlFocusManual, kCtlFocusSlider,
	kCtlPlaneFollow, kCtlPlaneHold, kCtlExposureSlider, kCtlGrid, kCtlKeepOriginals,
	kCtlDepthGuide,
	kCtlWarningAction, kCtlCameraCardAction,
	kCtlBack, kCtlToggle2D, kCtlDelete, kCtlOpenInPlayer, kCtlPostToGallery,
	kCtlBlurSlider, kCtlReviewPlaneSlider, kCtlScrubSlider,
	kCtlReviewPrev, kCtlReviewNext, kCtlPlayPause, kCtlDeleteConfirm, kCtlDeleteCancel,
	kCtlPhotoFull, kCtlPhotoFast, kCtlVideoFull, kCtlVideoSmooth,
	kCtlShape,
	kCtlSource, kCtlSourceClose, kCtlSourceRescan,
	kCtlLayoutAuto, kCtlLayoutHalf, kCtlLayoutFull, kCtlSwapEyes,
	kCtlMicrophone,
	kCtlSourceItem0,  // ... kCtlSourceItem0 + kMaxSourceItems - 1: SourceState::items[i] (or mics[i], while the microphone list is open)
	kCtlCount = kCtlSourceItem0 + 16
};

// ─── Value mappings shared with the host ───────────────────────────────────

// Focus slider: 11 cm .. infinity on a log scale (0.46 at 1.4 m, the mock-up).
float focus_to_slider(float metres);
float slider_to_focus(float t);  // INFINITY at the far end
// "1.4 m", "0.3 m", "11 cm", "12 m", "∞" (UTF-8).
std::string format_distance(float metres);
// "−0.3 EV", "+1.0 EV", "0.0 EV" (true minus sign).
std::string format_ev(float ev);
// "00:12", "1:02:03".
std::string format_clock(double seconds);
// The clip target in the timer pill: "10 s", "10.5 s" (one decimal only when not whole).
std::string format_clip_target(double seconds);

}  // namespace camui
