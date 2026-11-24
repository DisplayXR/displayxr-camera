// camui: atlas, text (Inter via stb_truetype), colour + animation helpers.
#include "internal.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

namespace camui {

// ─── Colour / animation ────────────────────────────────────────────────────

Color mix(const Color &a, const Color &b, float t)
{
	return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

float ease_out(float x)
{
	x = std::min(1.0f, std::max(0.0f, x));
	float k = 1.0f - x;
	return 1.0f - k * k * k;
}

float Anim::value(double t) const
{
	if (dur <= 0 || t - t0 >= dur) return to;
	if (t <= t0) return from;
	return from + (to - from) * ease_out((float)((t - t0) / dur));
}

void Anim::set(float target, double t)
{
	if (target == to) return;
	from = value(t);
	to = target;
	t0 = t;
}

// ─── UTF-8 ─────────────────────────────────────────────────────────────────

std::vector<uint32_t> utf8_decode(const std::string &s)
{
	std::vector<uint32_t> out;
	out.reserve(s.size());
	size_t i = 0;
	while (i < s.size()) {
		unsigned char c = (unsigned char)s[i];
		uint32_t cp;
		int n;
		if (c < 0x80) {
			cp = c;
			n = 1;
		} else if ((c >> 5) == 6) {
			cp = c & 0x1F;
			n = 2;
		} else if ((c >> 4) == 14) {
			cp = c & 0x0F;
			n = 3;
		} else if ((c >> 3) == 30) {
			cp = c & 0x07;
			n = 4;
		} else {
			out.push_back(0xFFFD);
			i++;
			continue;
		}
		if (i + n > s.size()) {
			out.push_back(0xFFFD);
			break;
		}
		bool bad = false;
		for (int k = 1; k < n; k++) {
			unsigned char cc = (unsigned char)s[i + k];
			if ((cc >> 6) != 2) bad = true;
			cp = (cp << 6) | (cc & 0x3F);
		}
		out.push_back(bad ? 0xFFFD : cp);
		i += bad ? 1 : n;
	}
	return out;
}

// ─── Atlas ─────────────────────────────────────────────────────────────────

Atlas::Atlas(int size) : size_(size), pixels_((size_t)size * size, 0) { reset(); }

void Atlas::reset()
{
	std::fill(pixels_.begin(), pixels_.end(), 0);
	shelf_y_ = 1;
	shelf_h_ = 0;
	cursor_x_ = 1;
	static std::atomic<uint64_t> counter{0};
	generation_ = ++counter;  // unique across Ui instances
	dirty_y0_ = 0;
	dirty_y1_ = size_;
}

bool Atlas::alloc(int w, int h, AtlasRect *out)
{
	if (w <= 0 || h <= 0) {
		*out = {0, 0, 0, 0};
		return true;
	}
	if (w + 2 > size_) return false;
	if (cursor_x_ + w + 1 > size_) {
		shelf_y_ += shelf_h_ + 1;
		shelf_h_ = 0;
		cursor_x_ = 1;
	}
	if (shelf_y_ + h + 1 > size_) return false;
	*out = {cursor_x_, shelf_y_, w, h};
	cursor_x_ += w + 1;
	shelf_h_ = std::max(shelf_h_, h);
	return true;
}

void Atlas::mark_dirty(int y0, int y1)
{
	if (dirty_y1_ <= dirty_y0_) {
		dirty_y0_ = y0;
		dirty_y1_ = y1;
	} else {
		dirty_y0_ = std::min(dirty_y0_, y0);
		dirty_y1_ = std::max(dirty_y1_, y1);
	}
}

AtlasView Atlas::view() const
{
	AtlasView v;
	v.pixels = pixels_.data();
	v.size = size_;
	v.dirty_y0 = dirty_y0_;
	v.dirty_y1 = dirty_y1_;
	v.generation = generation_;
	return v;
}

// ─── Text ──────────────────────────────────────────────────────────────────

struct Text::Font {
	stbtt_fontinfo info;
	int weight = 400, opsz = 14;
	int upm = 2048;
	int ascent = 0, descent = 0, gap = 0;  // hhea, font units
};

Text::Text()
{
	for (int i = 0; i < kEmbeddedFontCount; i++) {
		const EmbeddedFont &e = kEmbeddedFonts[i];
		auto *f = new Font();
		if (!stbtt_InitFont(&f->info, e.data, stbtt_GetFontOffsetForIndex(e.data, 0))) {
			delete f;
			continue;
		}
		f->weight = e.weight;
		f->opsz = e.opsz;
		stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->gap);
		// unitsPerEm from 'head' (offset 18)
		const unsigned char *head = f->info.data + f->info.head;
		f->upm = (head[18] << 8) | head[19];
		fonts_.push_back(f);
	}
}

Text::~Text()
{
	for (Font *f : fonts_) delete f;
}

const stbtt_fontinfo *Text::info(int f) const { return &fonts_[f]->info; }

float Text::scale_for(int f, float px) const { return px / (float)fonts_[f]->upm; }

int Text::pick(float size, int weight) const
{
	// CSS font-optical-sizing: auto -> opsz = size (px), clamped to the axis.
	float want = std::min(32.0f, std::max(14.0f, size));
	int best = 0;
	float best_score = 1e9f;
	for (size_t i = 0; i < fonts_.size(); i++) {
		const Font *f = fonts_[i];
		float score = std::abs((float)(f->weight - weight)) * 10.0f + std::abs(f->opsz - want);
		if (score < best_score) {
			best_score = score;
			best = (int)i;
		}
	}
	return best;
}

float Text::line_height(float size) const
{
	float px = size * scale_;
	if (fonts_.empty()) return std::round(px * 1.21f) / scale_;
	const Font *f = fonts_[0];
	return (std::round(px * (float)f->ascent / (float)f->upm) + std::round(px * (float)-f->descent / (float)f->upm) +
	        std::round(px * (float)f->gap / (float)f->upm)) /
	       scale_;
}

float Text::ascent(float size) const
{
	float px = size * scale_;
	if (fonts_.empty()) return std::round(px * 0.97f) / scale_;
	const Font *f = fonts_[0];
	return std::round(px * (float)f->ascent / (float)f->upm) / scale_;
}

void Text::shape(const std::string &utf8, const TextStyle &st, std::vector<Placed> *out) const
{
	out->clear();
	if (fonts_.empty()) return;
	int fi = pick(st.size, st.weight);
	const Font *f = fonts_[fi];
	float sc = st.size / (float)f->upm;
	float pen = 0;
	int prev = 0;
	for (uint32_t cp : utf8_decode(utf8)) {
		int g = 0;
		if (!st.tabular) {
			// proportional original, kept at a private-use code point
			uint32_t pua = cp < 0x1000 ? 0xE000 + cp : (cp >= 0x2000 && cp < 0x2F00) ? 0xF000 + (cp - 0x2000) : 0;
			if (pua) g = stbtt_FindGlyphIndex(&f->info, (int)pua);
		}
		if (!g) g = stbtt_FindGlyphIndex(&f->info, (int)cp);
		if (prev) pen += sc * (float)stbtt_GetGlyphKernAdvance(&f->info, prev, g);
		out->push_back({fi, g, pen});
		int adv, lsb;
		stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb);
		pen += sc * (float)adv + st.tracking * st.size;
		prev = g;
	}
	// Sentinel: the run's total advance (glyph -1).
	out->push_back({fi, -1, pen});
}

float Text::measure(const std::string &utf8, const TextStyle &st) const
{
	std::vector<Placed> p;
	shape(utf8, st, &p);
	return p.empty() ? 0.0f : p.back().x;
}

bool Text::glyph_bitmap(int f, int g, float px, float shift, std::vector<uint8_t> *out, int *x0, int *y0, int *w,
                        int *h) const
{
	const stbtt_fontinfo *fi = &fonts_[f]->info;
	float sc = scale_for(f, px);
	int a, b, c, d;
	stbtt_GetGlyphBitmapBoxSubpixel(fi, g, sc, sc, shift, 0.0f, &a, &b, &c, &d);
	*x0 = a;
	*y0 = b;
	*w = c - a;
	*h = d - b;
	if (*w <= 0 || *h <= 0) return false;
	out->assign((size_t)(*w) * (*h), 0);
	stbtt_MakeGlyphBitmapSubpixel(fi, out->data(), *w, *h, *w, sc, sc, shift, 0.0f, g);
	return true;
}

bool Text::glyph(Atlas &atlas, int f, int g, float px, int sub, Glyph *out)
{
	uint64_t key = (uint64_t)(uint32_t)f | ((uint64_t)(uint32_t)g << 8) | ((uint64_t)sub << 28) |
	               ((uint64_t)(uint32_t)std::lround(px * 64.0f) << 32);
	auto it = cache_.find(key);
	if (it != cache_.end()) {
		*out = it->second;
		return true;
	}
	const stbtt_fontinfo *fi = &fonts_[f]->info;
	float sc = scale_for(f, px);
	float shift = (float)sub * 0.25f;
	int x0, y0, x1, y1;
	stbtt_GetGlyphBitmapBoxSubpixel(fi, g, sc, sc, shift, 0.0f, &x0, &y0, &x1, &y1);
	Glyph gl;
	int w = x1 - x0, h = y1 - y0;
	if (w > 0 && h > 0) {
		AtlasRect r;
		if (!atlas.alloc(w + 2, h + 2, &r)) return false;
		stbtt_MakeGlyphBitmapSubpixel(fi, atlas.row(r.y + 1) + r.x + 1, w, h, atlas.size(), sc, sc, shift, 0.0f, g);
		atlas.mark_dirty(r.y, r.y + r.h);
		gl.r = r;
		gl.ox = x0 - 1;
		gl.oy = y0 - 1;
		gl.empty = false;
	}
	cache_[key] = gl;
	*out = gl;
	return true;
}

}  // namespace camui
