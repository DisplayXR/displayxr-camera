// camui: Painter — turns dp-space drawing calls into pixel-space prims.
// Box edges are snapped to device pixels (as a browser does), so straight
// edges are crisp at any density; curves and strokes are analytic in the
// shader; text and icons are rasterized at their exact pixel size.
#include "internal.h"

#include <algorithm>
#include <cstdio>
#include <cstring>


namespace camui {

namespace {
void put_color(float *dst, Color c, float alpha)
{
	dst[0] = c.r;
	dst[1] = c.g;
	dst[2] = c.b;
	dst[3] = c.a * alpha;
}
}  // namespace

float Painter::text_gamma_light = 0.38f;
float Painter::text_gamma_dark = 0.72f;

Painter::Painter(DrawList &dl, Atlas &atlas, Text &text, Icons &icons, float scale)
    : dl_(dl), atlas_(atlas), text_(text), icons_(icons), s_(scale)
{
}

void Painter::rrect(Rect r, float radius, Color fill, Color stroke, float stroke_w)
{
	float rr[4] = {radius, radius, radius, radius};
	rrect4(r, rr, fill, stroke, stroke_w);
}

void Painter::rrect4(Rect r, const float radii[4], Color fill, Color stroke, float stroke_w, const Rect *clip)
{
	if (alpha <= 0.0f) return;
	Prim p{};
	float x0 = snap(r.x + ox), y0 = snap(r.y + oy);
	float x1 = snap(r.x + r.w + ox), y1 = snap(r.y + r.h + oy);
	if (x1 <= x0 || y1 <= y0) return;
	p.shape[0] = x0;
	p.shape[1] = y0;
	p.shape[2] = x1;
	p.shape[3] = y1;
	if (clip) {
		p.quad[0] = snap(clip->x + ox);
		p.quad[1] = snap(clip->y + oy);
		p.quad[2] = snap(clip->x + clip->w + ox);
		p.quad[3] = snap(clip->y + clip->h + oy);
	} else {
		p.quad[0] = x0 - 1;
		p.quad[1] = y0 - 1;
		p.quad[2] = x1 + 1;
		p.quad[3] = y1 + 1;
	}
	float maxr = std::min(x1 - x0, y1 - y0) * 0.5f;
	for (int i = 0; i < 4; i++) p.radii[i] = std::min(maxr, radii[i] * s_);
	put_color(p.fill, fill, alpha);
	put_color(p.stroke, stroke, alpha);
	// Stroke widths snap down to whole device pixels (min 1), as browsers do
	// for borders: 1.5 dp is 1 px at 1x and 3 px at 2x, always crisp.
	p.params[0] = stroke_w > 0 ? std::max(1.0f, std::floor(stroke_w * s_ + 0.001f)) : 0.0f;
	p.params[1] = (float)PrimKind::RRect;
	p.params[2] = 1.0f;
	p.image = kSlotAtlas;
	dl_.prims.push_back(p);
}

void Painter::circle(float cx, float cy, float d, Color fill, Color stroke, float stroke_w)
{
	rrect({cx - d * 0.5f, cy - d * 0.5f, d, d}, d * 0.5f, fill, stroke, stroke_w);
}

void Painter::line_h(float x0, float x1, float y, float thickness, Color c)
{
	rrect({x0, y, x1 - x0, thickness}, 0, c);
}

void Painter::line_v(float x, float y0, float y1, float thickness, Color c)
{
	rrect({x, y0, thickness, y1 - y0}, 0, c);
}

static void push_mask(DrawList &dl, int atlas_size, float qx, float qy, const AtlasRect &r, Color c, float alpha,
                      float gamma = 0.0f)
{
	Prim p{};
	p.quad[0] = qx;
	p.quad[1] = qy;
	p.quad[2] = qx + (float)r.w;
	p.quad[3] = qy + (float)r.h;
	std::memcpy(p.shape, p.quad, sizeof p.quad);
	float inv = 1.0f / (float)atlas_size;
	p.uv[0] = (float)r.x * inv;
	p.uv[1] = (float)r.y * inv;
	p.uv[2] = (float)(r.x + r.w) * inv;
	p.uv[3] = (float)(r.y + r.h) * inv;
	put_color(p.fill, c, alpha);
	p.params[1] = (float)PrimKind::Mask;
	p.params[2] = 1.0f;
	p.params[3] = gamma;
	p.image = kSlotAtlas;
	dl.prims.push_back(p);
}

float Painter::text(float x, float y, const std::string &s, const TextStyle &st, bool shadow)
{
	std::vector<Text::Placed> run;
	text_.shape(s, st, &run);
	if (run.empty()) return 0;
	float advance = run.back().x;
	if (alpha <= 0.0f) return advance;
	float px_size = st.size * s_;
	float pen_x = (x + ox) * s_;
	// Browser-style: the line box top and the ascent are each snapped to pixels.
	float base_y = std::round((y + oy) * s_) + std::round(text_.ascent(st.size) * s_);

	if (shadow) {
		// CSS text-shadow: 0 1px 3px rgba(0,0,0,.8) — the run's coverage,
		// Gaussian-blurred (sigma = blur / 2), offset 1 px down.
		float fx = std::floor(pen_x);
		int sub = (int)std::lround((pen_x - fx) * 4.0f) & 3;
		char kb[64];
		std::snprintf(kb, sizeof kb, "|%d|%.3f|%.3f|%d", st.weight, px_size, st.tracking, sub);
		std::string key = s + kb;
		auto it = text_.shadows.find(key);
		Text::Shadow sh;
		bool have = false;
		if (it != text_.shadows.end()) {
			sh = it->second;
			have = true;
		} else {
			float sigma = 1.5f * s_;
			int pad = (int)std::ceil(sigma * 3.0f);
			int asc = (int)std::ceil(text_.ascent(st.size) * s_);
			int h = (int)std::ceil(text_.line_height(st.size) * s_) + 2 * pad;
			int w = (int)std::ceil(advance * s_) + 2 * pad + 2;
			std::vector<float> buf((size_t)w * h, 0.0f), tmp((size_t)w * h, 0.0f);
			std::vector<uint8_t> gb;
			for (const auto &g : run) {
				if (g.glyph < 0) continue;
				float gx = g.x * s_ + (float)sub * 0.25f;
				float gfx = std::floor(gx);
				int x0, y0, gw, gh;
				if (!text_.glyph_bitmap(g.font, g.glyph, px_size, gx - gfx, &gb, &x0, &y0, &gw, &gh)) continue;
				for (int yy = 0; yy < gh; yy++)
					for (int xx = 0; xx < gw; xx++) {
						int bx = pad + (int)gfx + x0 + xx, by = pad + asc + y0 + yy;
						if (bx < 0 || by < 0 || bx >= w || by >= h) continue;
						float &d = buf[(size_t)by * w + bx];
						d = std::min(1.0f, d + gb[(size_t)yy * gw + xx] / 255.0f);
					}
			}
			int rad = pad;
			std::vector<float> k((size_t)(2 * rad + 1));
			float ks = 0;
			for (int i = -rad; i <= rad; i++) {
				k[(size_t)(i + rad)] = std::exp(-(float)(i * i) / (2 * sigma * sigma));
				ks += k[(size_t)(i + rad)];
			}
			for (float &v : k) v /= ks;
			for (int yy = 0; yy < h; yy++)
				for (int xx = 0; xx < w; xx++) {
					float acc = 0;
					for (int i = -rad; i <= rad; i++) {
						int sx = std::min(w - 1, std::max(0, xx + i));
						acc += buf[(size_t)yy * w + sx] * k[(size_t)(i + rad)];
					}
					tmp[(size_t)yy * w + xx] = acc;
				}
			AtlasRect r;
			if (atlas_.alloc(w, h, &r)) {
				for (int yy = 0; yy < h; yy++) {
					uint8_t *row = atlas_.row(r.y + yy) + r.x;
					for (int xx = 0; xx < w; xx++) {
						float acc = 0;
						for (int i = -rad; i <= rad; i++) {
							int sy = std::min(h - 1, std::max(0, yy + i));
							acc += tmp[(size_t)sy * w + xx] * k[(size_t)(i + rad)];
						}
						row[xx] = (uint8_t)std::lround(std::min(1.0f, acc) * 255.0f);
					}
				}
				atlas_.mark_dirty(r.y, r.y + r.h);
				sh.r = r;
				sh.ox = -pad;
				sh.oy = -pad - asc;
				text_.shadows[key] = sh;
				have = true;
			} else {
				atlas_full = true;
			}
		}
		if (have)
			push_mask(dl_, atlas_.size(), fx + (float)sh.ox, base_y + std::round(s_) + (float)sh.oy, sh.r,
			          rgb(0x000000, 0.8f), alpha * (st.color.a));
	}

	// Text coverage gamma by the text's luminance (light text on the dark
	// scrims reads heavier in the mock-ups' browser rendering).
	float lum = 0.2126f * st.color.r + 0.7152f * st.color.g + 0.0722f * st.color.b;
	float gamma = text_gamma_dark + (text_gamma_light - text_gamma_dark) * lum;
	// ...and a little more for larger glyphs (the browser's stem darkening
	// grows with size; calibrated on 12..34 px against the mock-ups).
	gamma *= std::pow(12.0f / std::max(12.0f, px_size), 0.22f);
	for (const auto &g : run) {
		if (g.glyph < 0) continue;
		float gx = pen_x + g.x * s_;
		float fx = std::floor(gx);
		int sub = (int)std::lround((gx - fx) * 4.0f);
		if (sub == 4) {
			sub = 0;
			fx += 1;
		}
		Glyph gl;
		if (!text_.glyph(atlas_, g.font, g.glyph, px_size, sub, &gl)) {
			atlas_full = true;
			return advance;
		}
		if (gl.empty) continue;
		push_mask(dl_, atlas_.size(), fx + (float)gl.ox, base_y + (float)gl.oy, gl.r, st.color, alpha, gamma);
	}
	return advance;
}

void Painter::icon(Icon id, float x, float y, float size, Color c)
{
	if (alpha <= 0.0f) return;
	int px = (int)std::lround(size * s_);
	AtlasRect r;
	if (!icons_.get(atlas_, id, px, &r)) {
		atlas_full = true;
		return;
	}
	push_mask(dl_, atlas_.size(), snap(x + ox) - 1, snap(y + oy) - 1, r, c, alpha);
}

void Painter::image(uint32_t slot, Rect r, float radius, float aspect)
{
	if (alpha <= 0.0f) return;
	Prim p{};
	float x0 = snap(r.x + ox), y0 = snap(r.y + oy), x1 = snap(r.x + r.w + ox), y1 = snap(r.y + r.h + oy);
	p.shape[0] = x0;
	p.shape[1] = y0;
	p.shape[2] = x1;
	p.shape[3] = y1;
	std::memcpy(p.quad, p.shape, sizeof p.quad);
	for (int i = 0; i < 4; i++) p.radii[i] = radius * s_;
	// object-fit: cover
	float ra = (x1 - x0) / std::max(1.0f, y1 - y0);
	float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
	if (aspect > ra) {
		float w = ra / aspect;
		u0 = 0.5f - w * 0.5f;
		u1 = 0.5f + w * 0.5f;
	} else if (aspect > 0 && aspect < ra) {
		float h = aspect / ra;
		v0 = 0.5f - h * 0.5f;
		v1 = 0.5f + h * 0.5f;
	}
	p.uv[0] = u0;
	p.uv[1] = v0;
	p.uv[2] = u1;
	p.uv[3] = v1;
	put_color(p.fill, tok::ink, alpha);
	p.params[1] = (float)PrimKind::Image;
	p.params[2] = 1.0f;
	p.image = slot;
	dl_.prims.push_back(p);
}

Prim make_image_prim(uint32_t slot, float x0, float y0, float x1, float y1, float aspect)
{
	Prim p{};
	p.quad[0] = p.shape[0] = x0;
	p.quad[1] = p.shape[1] = y0;
	p.quad[2] = p.shape[2] = x1;
	p.quad[3] = p.shape[3] = y1;
	float ra = (x1 - x0) / std::max(1.0f, y1 - y0);
	float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
	if (aspect > ra) {
		float w = ra / aspect;
		u0 = 0.5f - w * 0.5f;
		u1 = 0.5f + w * 0.5f;
	} else if (aspect > 0 && aspect < ra) {
		float h = aspect / ra;
		v0 = 0.5f - h * 0.5f;
		v1 = 0.5f + h * 0.5f;
	}
	p.uv[0] = u0;
	p.uv[1] = v0;
	p.uv[2] = u1;
	p.uv[3] = v1;
	p.fill[0] = p.fill[1] = p.fill[2] = p.fill[3] = 1.0f;
	p.params[1] = (float)PrimKind::Image;
	p.params[2] = 1.0f;
	p.image = slot;
	return p;
}

void Painter::hit(int id, Rect r, HitKind kind, float tx0, float tx1)
{
	Rect px{(r.x + ox) * s_, (r.y + oy) * s_, r.w * s_, r.h * s_};
	if (kind != HitKind::Absorb) {
		float min = 44.0f * s_;
		if (px.w < min) {
			px.x -= (min - px.w) * 0.5f;
			px.w = min;
		}
		if (px.h < min) {
			px.y -= (min - px.h) * 0.5f;
			px.h = min;
		}
	}
	Hit h;
	h.id = id;
	h.kind = kind;
	h.r = px;
	h.x0 = (tx0 + ox) * s_;
	h.x1 = (tx1 + ox) * s_;
	hits.push_back(h);
}

}  // namespace camui
