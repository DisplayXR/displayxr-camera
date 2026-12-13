// camui: vector icons. The path data is copied from the approved mock-ups'
// inline SVGs (docs/ui/*.dc.html, 24-unit viewBox); each icon is rasterized
// on the CPU at the exact pixel size it is drawn at (signed distance to the
// stroked / filled geometry, one coverage sample per pixel centre), so it is
// as crisp at 2x as at 1x and overlapping strokes join cleanly.
#include "internal.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace camui {

namespace {

struct P {
	float x, y;
};

struct Element {
	enum Type { Path, RectEl, CircleEl } type;
	const char *d;          // Path
	float x, y, w, h, r;    // RectEl (r = rx) / CircleEl (x, y, r)
	float stroke;           // stroke width; 0 = no stroke
	bool fill;
};

// From the mock-ups. Stroke caps/joins are round everywhere a path is open;
// the closed paths and rects need no caps.
const std::vector<std::vector<Element>> &icon_sources()
{
	static const std::vector<std::vector<Element>> src = {
		// Sliders (pro controls) — Main/Pro rail
		{{Element::Path, "M4 7h10M18 7h2M4 17h2M10 17h10", 0, 0, 0, 0, 0, 2, false},
		 {Element::CircleEl, nullptr, 16, 7, 0, 0, 2, 2, false},
		 {Element::CircleEl, nullptr, 8, 17, 0, 0, 2, 2, false}},
		// Flip camera
		{{Element::Path, "M20 12a8 8 0 0 1-14 5.3M4 12a8 8 0 0 1 14-5.3", 0, 0, 0, 0, 0, 2, false},
		 {Element::Path, "M18 3v4h-4M6 21v-4h4", 0, 0, 0, 0, 0, 2, false}},
		// Close (pro panel)
		{{Element::Path, "M6 6l12 12M18 6 6 18", 0, 0, 0, 0, 0, 2, false}},
		// Warning (depth guide card)
		{{Element::Path, "M12 3 2.5 20h19L12 3Z", 0, 0, 0, 0, 0, 2, false},
		 {Element::Path, "M12 10v4.5M12 17.5v.5", 0, 0, 0, 0, 0, 2, false}},
		// Lock (subject locked) — stroke 2.5
		{{Element::RectEl, nullptr, 5, 11, 14, 10, 2, 2.5f, false},
		 {Element::Path, "M8 11V7a4 4 0 0 1 8 0v4", 0, 0, 0, 0, 0, 2.5f, false}},
		// Pause — filled
		{{Element::RectEl, nullptr, 6, 5, 4, 14, 1, 0, true},
		 {Element::RectEl, nullptr, 14, 5, 4, 14, 1, 0, true}},
		// Play / resume (not in the mock-ups; same construction as Player's triangle)
		{{Element::Path, "M8 5.5v13l10.5-6.5Z", 0, 0, 0, 0, 0, 2, true}},
		// Back chevron — stroke 2.2
		{{Element::Path, "M15 5l-7 7 7 7", 0, 0, 0, 0, 0, 2.2f, false}},
		// Trash
		{{Element::Path, "M4 7h16M10 4h4M7 7l1 13h8l1-13M10 11v5M14 11v5", 0, 0, 0, 0, 0, 2, false}},
		// Player (open in player)
		{{Element::RectEl, nullptr, 3, 5, 18, 14, 3, 2, false},
		 {Element::Path, "M10 9.5v5l4.5-2.5-4.5-2.5Z", 0, 0, 0, 0, 0, 2, true}},
		// Upload (post to gallery) — stroke 2.2
		{{Element::Path, "M12 15V4M8 8l4-4 4 4M5 13v5a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2v-5", 0, 0, 0, 0, 0, 2.2f, false}},
		// Missing: the fallback mark for a character no bundled font has — a
		// dotted circle (the typographic placeholder for an unrenderable
		// character, cf. U+25CC), drawn by us so it never depends on the
		// system's fonts. Not a box, not "?".
		{{Element::CircleEl, nullptr, 12.0f, 4.5f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 17.3f, 6.7f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 19.5f, 12.0f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 17.3f, 17.3f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 12.0f, 19.5f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 6.7f, 17.3f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 4.5f, 12.0f, 0, 0, 1.7f, 0, true},
		 {Element::CircleEl, nullptr, 6.7f, 6.7f, 0, 0, 1.7f, 0, true}},
		// Forward chevron (Review: the older capture) — the Back chevron mirrored
		{{Element::Path, "M9 5l7 7-7 7", 0, 0, 0, 0, 0, 2.2f, false}},
		// Down chevron (the camera chip that opens the picker): Forward turned
		{{Element::Path, "M5 9l7 7 7-7", 0, 0, 0, 0, 0, 2.6f, false}},
	};
	return src;
}

// ─── SVG path -> polylines ─────────────────────────────────────────────────

struct Poly {
	std::vector<P> pts;
	bool closed = false;
};

struct PathParser {
	const char *s;
	bool more_numbers()
	{
		while (*s && (std::isspace((unsigned char)*s) || *s == ',')) s++;
		return *s && (std::isdigit((unsigned char)*s) || *s == '-' || *s == '+' || *s == '.');
	}
	float num()
	{
		more_numbers();
		char *end;
		float v = std::strtof(s, &end);
		s = end;
		return v;
	}
	float flag()
	{
		more_numbers();
		float v = (*s == '1') ? 1.0f : 0.0f;
		s++;
		return v;
	}
};

void arc_to(std::vector<P> &out, P p0, float rx, float ry, float phi_deg, bool large, bool sweep, P p1)
{
	// SVG 1.1 F.6.5 endpoint -> centre parameterisation (phi = 0 in our icons).
	const float kPi = 3.14159265358979f;
	float phi = phi_deg * kPi / 180.0f;
	float c = std::cos(phi), sn = std::sin(phi);
	float dx = (p0.x - p1.x) * 0.5f, dy = (p0.y - p1.y) * 0.5f;
	float x1 = c * dx + sn * dy, y1 = -sn * dx + c * dy;
	rx = std::abs(rx);
	ry = std::abs(ry);
	float lam = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
	if (lam > 1) {
		rx *= std::sqrt(lam);
		ry *= std::sqrt(lam);
	}
	float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
	float den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
	float k = std::sqrt(std::max(0.0f, num / den)) * (large == sweep ? -1.0f : 1.0f);
	float cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
	float cx = c * cx1 - sn * cy1 + (p0.x + p1.x) * 0.5f;
	float cy = sn * cx1 + c * cy1 + (p0.y + p1.y) * 0.5f;
	auto ang = [](float ux, float uy, float vx, float vy) {
		float a = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
		return a;
	};
	float t1 = ang(1, 0, (x1 - cx1) / rx, (y1 - cy1) / ry);
	float dt = ang((x1 - cx1) / rx, (y1 - cy1) / ry, (-x1 - cx1) / rx, (-y1 - cy1) / ry);
	if (!sweep && dt > 0) dt -= 2 * kPi;
	if (sweep && dt < 0) dt += 2 * kPi;
	int n = std::max(4, (int)std::ceil(std::abs(dt) / (2 * kPi) * 96));
	for (int i = 1; i <= n; i++) {
		float t = t1 + dt * (float)i / (float)n;
		float ex = rx * std::cos(t), ey = ry * std::sin(t);
		out.push_back({c * ex - sn * ey + cx, sn * ex + c * ey + cy});
	}
}

std::vector<Poly> parse_path(const char *d)
{
	std::vector<Poly> polys;
	PathParser p{d};
	P cur{0, 0}, start{0, 0};
	char cmd = 0;
	auto begin = [&](P at) {
		polys.push_back({});
		polys.back().pts.push_back(at);
		start = at;
	};
	while (true) {
		while (*p.s && (std::isspace((unsigned char)*p.s) || *p.s == ',')) p.s++;
		if (!*p.s) break;
		if (std::isalpha((unsigned char)*p.s)) {
			cmd = *p.s++;
		} else if (cmd == 'M') {
			cmd = 'L';  // implicit lineto after moveto
		} else if (cmd == 'm') {
			cmd = 'l';
		}
		bool rel = std::islower((unsigned char)cmd);
		switch (std::toupper((unsigned char)cmd)) {
		case 'M': {
			float x = p.num(), y = p.num();
			cur = rel ? P{cur.x + x, cur.y + y} : P{x, y};
			begin(cur);
			break;
		}
		case 'L': {
			float x = p.num(), y = p.num();
			cur = rel ? P{cur.x + x, cur.y + y} : P{x, y};
			polys.back().pts.push_back(cur);
			break;
		}
		case 'H': {
			float x = p.num();
			cur.x = rel ? cur.x + x : x;
			polys.back().pts.push_back(cur);
			break;
		}
		case 'V': {
			float y = p.num();
			cur.y = rel ? cur.y + y : y;
			polys.back().pts.push_back(cur);
			break;
		}
		case 'A': {
			float rx = p.num(), ry = p.num(), rot = p.num();
			bool large = p.flag() != 0, sweep = p.flag() != 0;
			float x = p.num(), y = p.num();
			P to = rel ? P{cur.x + x, cur.y + y} : P{x, y};
			arc_to(polys.back().pts, cur, rx, ry, rot, large, sweep, to);
			cur = to;
			break;
		}
		case 'Z': {
			polys.back().closed = true;
			cur = start;
			// a following command without M continues from the start point
			if (*p.s && !std::isalpha((unsigned char)*p.s)) begin(cur);
			break;
		}
		default:
			p.s++;  // unsupported command: skip a char (not used by the icons)
			break;
		}
		if (std::toupper((unsigned char)cmd) != 'Z') {
			// More numbers after a command repeat it.
			if (!p.more_numbers()) continue;
		}
	}
	return polys;
}

Poly rrect_poly(float x, float y, float w, float h, float r)
{
	Poly pl;
	pl.closed = true;
	const float kPi = 3.14159265358979f;
	struct C {
		float cx, cy, a0;
	} cs[4] = {{x + w - r, y + r, -kPi / 2}, {x + w - r, y + h - r, 0}, {x + r, y + h - r, kPi / 2}, {x + r, y + r, kPi}};
	for (auto &c : cs) {
		for (int i = 0; i <= 16; i++) {
			float a = c.a0 + (kPi / 2) * (float)i / 16.0f;
			pl.pts.push_back({c.cx + r * std::cos(a), c.cy + r * std::sin(a)});
		}
	}
	return pl;
}

Poly circle_poly(float cx, float cy, float r)
{
	Poly pl;
	pl.closed = true;
	const float kPi = 3.14159265358979f;
	for (int i = 0; i < 96; i++) {
		float a = 2 * kPi * (float)i / 96.0f;
		pl.pts.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
	}
	return pl;
}

float seg_dist(P p, P a, P b)
{
	float vx = b.x - a.x, vy = b.y - a.y;
	float wx = p.x - a.x, wy = p.y - a.y;
	float l2 = vx * vx + vy * vy;
	float t = l2 > 0 ? std::min(1.0f, std::max(0.0f, (wx * vx + wy * vy) / l2)) : 0.0f;
	float dx = wx - t * vx, dy = wy - t * vy;
	return std::sqrt(dx * dx + dy * dy);
}

}  // namespace

struct Icons::Shape {
	std::vector<Poly> polys;
	float stroke = 0;
	bool fill = false;
};

Icons::Icons()
{
	for (const auto &els : icon_sources()) {
		std::vector<Shape> shapes;
		for (const Element &e : els) {
			Shape sh;
			sh.stroke = e.stroke;
			sh.fill = e.fill;
			if (e.type == Element::Path) sh.polys = parse_path(e.d);
			if (e.type == Element::RectEl) sh.polys.push_back(rrect_poly(e.x, e.y, e.w, e.h, e.r));
			if (e.type == Element::CircleEl) sh.polys.push_back(circle_poly(e.x, e.y, e.r));
			shapes.push_back(std::move(sh));
		}
		defs_.push_back(std::move(shapes));
	}
}

Icons::~Icons() = default;

bool Icons::get(Atlas &atlas, Icon id, int px, AtlasRect *out)
{
	uint64_t key = (uint64_t)id | ((uint64_t)px << 8);
	auto it = cache_.find(key);
	if (it != cache_.end()) {
		*out = it->second;
		return true;
	}
	AtlasRect r;
	if (!atlas.alloc(px + 2, px + 2, &r)) return false;
	const auto &shapes = defs_[(size_t)id];
	float unit = (float)px / 24.0f;  // pixels per icon unit
	for (int y = 0; y < px; y++) {
		uint8_t *row = atlas.row(r.y + 1 + y) + r.x + 1;
		for (int x = 0; x < px; x++) {
			P p{((float)x + 0.5f) / unit, ((float)y + 0.5f) / unit};
			float sd = 1e9f;  // icon units, < 0 inside
			for (const Shape &sh : shapes) {
				for (const Poly &pl : sh.polys) {
					float dmin = 1e9f;
					size_t n = pl.pts.size();
					size_t segs = pl.closed ? n : n - 1;
					bool inside = false;
					for (size_t i = 0; i < segs; i++) {
						P a = pl.pts[i], b = pl.pts[(i + 1) % n];
						dmin = std::min(dmin, seg_dist(p, a, b));
						if (pl.closed && ((a.y > p.y) != (b.y > p.y)) &&
						    p.x < a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y))
							inside = !inside;
					}
					if (n == 1) dmin = std::hypot(p.x - pl.pts[0].x, p.y - pl.pts[0].y);
					if (sh.stroke > 0) sd = std::min(sd, dmin - sh.stroke * 0.5f);
					if (sh.fill && pl.closed) sd = std::min(sd, inside ? -dmin : dmin);
				}
			}
			float cov = std::min(1.0f, std::max(0.0f, 0.5f - sd * unit));
			row[x] = (uint8_t)std::lround(cov * 255.0f);
		}
	}
	atlas.mark_dirty(r.y, r.y + r.h);
	cache_[key] = r;
	*out = r;
	return true;
}

}  // namespace camui
