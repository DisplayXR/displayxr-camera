// camui internals: colour tokens, animation, atlas, text, icons, painter.
#pragma once

#include "camui/camui.h"

#include <cmath>
#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct stbtt_fontinfo;

namespace camui {

// ─── Colour + tokens (docs/UI.md) ──────────────────────────────────────────

struct Color {
	float r = 0, g = 0, b = 0, a = 0;
	Color with_alpha(float m) const { return {r, g, b, a * m}; }
};
constexpr Color rgb(uint32_t hex, float a = 1.0f)
{
	return {((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, a};
}
Color mix(const Color &a, const Color &b, float t);

namespace tok {
constexpr Color ink = rgb(0xFFFFFF);
constexpr Color ink_dim = rgb(0xC3C6CD);
constexpr Color ink_soft = rgb(0xD7D9DE);     // secondary text on the darker cards
constexpr Color ink_label = rgb(0xB9BCC4);    // pro panel section labels
constexpr Color ground = rgb(0x0B0C0F);
constexpr Color scrim = rgb(0x0A0B0E, 0.72f);
constexpr Color scrim_light = rgb(0x0A0B0E, 0.62f);
constexpr Color scrim_rec = rgb(0x0A0B0E, 0.78f);   // timer pill, review bottom bar
constexpr Color scrim_card = rgb(0x0A0B0E, 0.82f);  // warning card
constexpr Color panel = rgb(0x0E0F13, 0.92f);
constexpr Color panel_border = rgb(0xFFFFFF, 0.10f);
constexpr Color control = rgb(0xFFFFFF, 0.12f);
constexpr Color segment_bg_rail = rgb(0xFFFFFF, 0.10f);
constexpr Color segment_bg_panel = rgb(0xFFFFFF, 0.08f);
constexpr Color track = rgb(0xFFFFFF, 0.18f);
constexpr Color switch_off = rgb(0xFFFFFF, 0.20f);
constexpr Color accent = rgb(0xF5C542);
constexpr Color record = rgb(0xFF453A);
constexpr Color warn = rgb(0xFF9F0A);
constexpr Color grid = rgb(0xFFFFFF, 0.28f);
constexpr Color mat = rgb(0x000000);                 // beside a framed picture (opaque)
constexpr Color divider = rgb(0xFFFFFF, 0.10f);
constexpr Color clear = {0, 0, 0, 0};
}  // namespace tok

// ─── Animation ─────────────────────────────────────────────────────────────

// A scalar that eases (cubic ease-out) from its value at the last change to
// the new target over `dur` seconds. Deterministic in the time passed in.
struct Anim {
	float from = 0, to = 0;
	double t0 = -1e9;
	float dur = 0.16f;
	float value(double t) const;
	void set(float target, double t);  // starts a transition when the target changes
	void snap(float v) { from = to = v; t0 = -1e9; }
	bool running(double t) const { return t - t0 < dur && from != to; }
};
float ease_out(float x);

// ─── Atlas (R8 coverage, shelf packed) ─────────────────────────────────────

struct AtlasRect {
	int x = 0, y = 0, w = 0, h = 0;
};

class Atlas {
public:
	explicit Atlas(int size = 2048);
	// false when full (caller resets and rebuilds the frame)
	bool alloc(int w, int h, AtlasRect *out);
	uint8_t *row(int y) { return &pixels_[(size_t)y * size_]; }
	void mark_dirty(int y0, int y1);
	void reset();
	int size() const { return size_; }
	int used_rows() const { return std::min(size_, shelf_y_ + shelf_h_ + 1); }
	AtlasView view() const;
	void clear_dirty() { dirty_y0_ = dirty_y1_ = 0; }
	uint64_t generation() const { return generation_; }

private:
	int size_;
	std::vector<uint8_t> pixels_;
	int shelf_y_ = 1, shelf_h_ = 0, cursor_x_ = 1;
	int dirty_y0_ = 0, dirty_y1_ = 0;
	uint64_t generation_ = 1;
};

// ─── Text ──────────────────────────────────────────────────────────────────

struct TextStyle {
	float size = 15;         // dp
	int weight = 500;        // 400 500 600 700
	float tracking = 0;      // em (letter-spacing)
	Color color = tok::ink;
	// Tabular figures ('tnum', the mock-ups' default). Button labels are
	// shaped without it, as a browser does inside <button>.
	bool tabular = true;
};

struct Glyph {
	AtlasRect r;
	int ox = 0, oy = 0;  // bitmap offset from the pen (pixels)
	bool empty = true;
};

class Text {
public:
	Text();
	~Text();
	bool ok() const { return !fonts_.empty(); }
	// Advance width of a run in dp (letter-spacing after every character,
	// as CSS does).
	float measure(const std::string &utf8, const TextStyle &st) const;
	// CSS "normal" line height and ascent, dp: each font metric rounded to
	// whole device pixels as the browser does (12 dp Inter at 1x: 15 tall,
	// baseline 12; at 2x: 29 px tall).
	float line_height(float size) const;
	float ascent(float size) const;
	void set_scale(float s) { scale_ = s > 0 ? s : 1.0f; }

	// glyph == kGlyphEnd marks the run's total advance; kGlyphMissing a
	// character no bundled font has (drawn as the fallback mark, see icons.cpp).
	static constexpr int kGlyphEnd = -1, kGlyphMissing = -2;
	struct Placed {
		int font;
		int glyph;
		float x;  // pen x, dp, relative to the run start
	};
	// The longest prefix of `utf8` that fits `max_w` dp, ending in "…" when
	// cut; "" when not even the ellipsis fits.
	std::string ellipsize(const std::string &utf8, const TextStyle &st, float max_w) const;
	void shape(const std::string &utf8, const TextStyle &st, std::vector<Placed> *out) const;
	int pick(float size, int weight) const;

	// Rasterize (or find) glyph `g` of font `f` at `px` pixels with x
	// sub-pixel bucket `sub` (0..3). false: the atlas is full.
	bool glyph(Atlas &atlas, int f, int g, float px, int sub, Glyph *out);
	void reset_cache()
	{
		cache_.clear();
		shadows.clear();
	}

	// Blurred text-shadow masks, keyed by run + style + pixel size.
	struct Shadow {
		AtlasRect r;
		int ox = 0, oy = 0;  // offset from the run's pen origin (px)
	};
	std::unordered_map<std::string, Shadow> shadows;

	// One glyph's coverage bitmap (for the shadow rasterizer): w x h bytes,
	// top-left at (x0, y0) from the pen. false when the glyph is blank.
	bool glyph_bitmap(int f, int g, float px, float shift, std::vector<uint8_t> *out, int *x0, int *y0, int *w,
	                  int *h) const;
	const stbtt_fontinfo *info(int f) const;
	float scale_for(int f, float px) const;

private:
	struct Font;
	std::vector<Font *> fonts_;
	std::unordered_map<uint64_t, Glyph> cache_;
	float scale_ = 1.0f;
};

// ─── Icons (vector strokes from the mock-ups' SVG, rasterized to the atlas) ─

enum class Icon {
	Sliders, Flip, Close, Warning, Lock, Pause, Play, Back, Trash, Player, Upload, Missing, Forward, Down, Count
};

class Icons {
public:
	Icons();
	~Icons();
	Icons(const Icons &) = delete;
	Icons &operator=(const Icons &) = delete;
	// Rasterize icon `id` into a `px` x `px` box (the SVG's 24 viewBox scaled).
	bool get(Atlas &atlas, Icon id, int px, AtlasRect *out);
	void reset_cache() { cache_.clear(); }

private:
	struct Shape;
	std::vector<std::vector<Shape>> defs_;
	std::unordered_map<uint64_t, AtlasRect> cache_;
};

// ─── Painter: dp -> pixel prims, plus the hit list ─────────────────────────

enum class HitKind { Button, Slider, Absorb, Scroll };

struct Hit {
	int id = 0;
	HitKind kind = HitKind::Button;
	Rect r;                // pixels, the touch target (enlarged to 44 dp, clipped)
	Rect raw;              // pixels, the control as drawn
	float x0 = 0, x1 = 0;  // slider track, pixels
	bool in_scroll = false;  // inside the pro panel's scrolling content
	bool clipped = false;    // partly scrolled out of view
};

struct TextRunRec {
	int owner;   // control id the text labels; 0 chrome; -1 picture overlay
	Rect rect;   // pixels (line box, clipped)
	std::string text;
};

class Painter {
public:
	Painter(DrawList &dl, Atlas &atlas, Text &text, Icons &icons, float scale);

	float s() const { return s_; }
	float alpha = 1.0f;          // multiplies every colour
	float ox = 0, oy = 0;        // dp offset added to every position
	bool atlas_full = false;
	bool dry = false;            // measure only: draws and registers nothing
	bool controls_off = false;   // draw, but register no control (a modal card is up); absorbs still count
	int owner = 0;               // owner tag of the text drawn next (TextRunRec)
	bool in_scroll = false;      // hits registered now are inside a scroll view
	static float text_gamma_light, text_gamma_dark;

	// Clip everything drawn (and every hit) to `r` dp until clip_off().
	void clip(Rect r);
	void clip_off() { clip_on_ = false; }

	void rrect(Rect r, float radius, Color fill, Color stroke = tok::clear, float stroke_w = 0);
	void rrect4(Rect r, const float radii[4], Color fill, Color stroke, float stroke_w, const Rect *clip = nullptr);
	void circle(float cx, float cy, float d, Color fill, Color stroke = tok::clear, float stroke_w = 0);
	// Text whose line box top-left is (x, y) dp. Returns the advance in dp.
	float text(float x, float y, const std::string &s, const TextStyle &st, bool shadow = false);
	void icon(Icon id, float x, float y, float size, Color c);
	void image(uint32_t slot, Rect r, float radius, float aspect);
	void line_h(float x0, float x1, float y, float thickness, Color c);
	void line_v(float x, float y0, float y1, float thickness, Color c);

	// Hit list (registered in paint order; the last is on top).
	void hit(int id, Rect r_dp, HitKind kind = HitKind::Button, float tx0 = 0, float tx1 = 0);
	void absorb(Rect r_dp) { hit(-2, r_dp, HitKind::Absorb); }
	std::vector<Hit> hits;
	std::vector<TextRunRec> runs;

	Text &txt() { return text_; }

private:
	bool clip_quad(float q[4], float uv[4]) const;  // false when fully clipped
	void emit(Prim p);                               // clip + dry, then push
	void mask(float qx, float qy, const AtlasRect &r, Color c, float alpha, float gamma = 0.0f);
	bool clip_on_ = false;
	Rect clip_px_;
	float px(float dp) const { return dp * s_; }
	float snap(float dp) const { return std::round(dp * s_); }
	DrawList &dl_;
	Atlas &atlas_;
	Text &text_;
	Icons &icons_;
	float s_;
};

// UTF-8 decode (invalid bytes -> U+FFFD).
std::vector<uint32_t> utf8_decode(const std::string &s);

// Embedded fonts (generated at build time from third_party/inter/ui).
struct EmbeddedFont {
	int weight, opsz;
	const unsigned char *data;
	unsigned size;
};
extern const EmbeddedFont kEmbeddedFonts[];
extern const int kEmbeddedFontCount;

}  // namespace camui
