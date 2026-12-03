// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The depth meter's wide near search and envelope, see near_probe.h.
 */

#include "near_probe.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

namespace {

// The rule's grid and block layout (U_STEREO_AUTO_*; convergence.cpp asserts they agree).
constexpr int kGx = (int)kNearGridX; // fine grid, 256
constexpr int kGy = (int)kNearGridY;
constexpr int kCx = kGx / 2;         // coarse grid, 128
constexpr int kBx = 32;
constexpr int kBy = 6;
constexpr int kRows = kGy / kBy;  // 4 rows per block, as the rule
constexpr int kBlockW = 16;       // fine cells per block, as the rule
constexpr double kTexMin = 2.0;   //!< std dev of a block's luma below which it has nothing to match (rule: 4)
constexpr double kMaxCost = 12.0; //!< mean |zero-mean difference| of a match (rule's value)
constexpr double kDistinct = 0.7; //!< best cost below this fraction of the best away from it (rule's value)

// Search range in cells.
constexpr int kFineMax = (int)(kNearSearchMax * kGx + 0.5f);    // 128
constexpr int kFineMin = (int)(kNearSearchMin * kGx) - 1;    // -8 (rounded away from 0)
constexpr int kCoarseMax = kFineMax / 2;                        // 64
constexpr int kCoarseMin = kFineMin / 2;                        // -4

//! One eye's grid with per-block-row column prefix sums (window means in O(1)).
struct Plane
{
	const float *v = nullptr;
	int w = 0;
	float pre[kBy][kGx + 1];

	void
	init(const float *values, int width)
	{
		v = values;
		w = width;
		for (int by = 0; by < kBy; by++) {
			pre[by][0] = 0;
			for (int x = 0; x < w; x++) {
				float c = 0;
				for (int y = by * kRows; y < (by + 1) * kRows; y++) {
					c += v[y * w + x];
				}
				pre[by][x + 1] = pre[by][x] + c;
			}
		}
	}
};

/*!
 * Zero-mean SAD of @p l's window [x0, x1) in block row @p by against @p r's
 * shifted by s (L[x] matches R[x - s]). 1e30 when less than half the window
 * overlaps.
 */
double
zsad(const Plane &l, const Plane &r, int by, int x0, int x1, int s)
{
	const int w = l.w;
	const int a = std::max(x0, s), b = std::min(x1, w + s); // x and x - s both inside
	if ((b - a) * 2 < (x1 - x0)) {
		return 1e30;
	}
	const float n = (float)((b - a) * kRows);
	const float off = ((l.pre[by][b] - l.pre[by][a]) - (r.pre[by][b - s] - r.pre[by][a - s])) / n;
	float sum = 0;
	for (int y = by * kRows; y < (by + 1) * kRows; y++) {
		const float *lr = l.v + y * w + a, *rr = r.v + y * w + a - s;
		for (int x = 0; x < b - a; x++) {
			sum += std::fabs(lr[x] - rr[x] - off);
		}
	}
	return sum / n;
}

struct Block
{
	float d;
	bool sat;
	int bx, by;
	bool far_ok = true; //!< counts for the far end (kFarTexMin, not at the search's far end)
};

/*!
 * The largest 8-connected set of the blocks [first, last] on the block grid:
 * writes its members' indices to @p members, returns how many. A near object
 * is one region; false matches (periodic structure, two-depth windows at an
 * outline) scatter.
 */
int
largest_region(const Block *b, int first, int last, int *members)
{
	int cell[6][32];
	for (auto &row : cell) {
		for (int &c : row) {
			c = -1;
		}
	}
	for (int j = first; j <= last; j++) {
		cell[b[j].by][b[j].bx] = j;
	}
	bool seen[6][32] = {};
	int best = 0;
	int stack[6 * 32], comp[6 * 32];
	for (int j = first; j <= last; j++) {
		if (seen[b[j].by][b[j].bx]) {
			continue;
		}
		int sp = 0, nc = 0;
		stack[sp++] = j;
		seen[b[j].by][b[j].bx] = true;
		while (sp > 0) {
			const int k = stack[--sp];
			comp[nc++] = k;
			for (int dy = -1; dy <= 1; dy++) {
				for (int dx = -1; dx <= 1; dx++) {
					const int x = b[k].bx + dx, y = b[k].by + dy;
					if (x < 0 || y < 0 || x >= 32 || y >= 6 || seen[y][x] || cell[y][x] < 0) {
						continue;
					}
					seen[y][x] = true;
					stack[sp++] = cell[y][x];
				}
			}
		}
		if (nc > best) {
			best = nc;
			std::copy(comp, comp + nc, members);
		}
	}
	return best;
}

} // namespace

NearEstimate
near_probe_estimate(const float *left, const float *right)
{
	NearEstimate out;
	if (left == nullptr || right == nullptr) {
		return out;
	}
	float cl[kCx * kGy], cr[kCx * kGy];
	for (int y = 0; y < kGy; y++) {
		for (int x = 0; x < kCx; x++) {
			cl[y * kCx + x] = 0.5f * (left[y * kGx + 2 * x] + left[y * kGx + 2 * x + 1]);
			cr[y * kCx + x] = 0.5f * (right[y * kGx + 2 * x] + right[y * kGx + 2 * x + 1]);
		}
	}
	Plane pl, pr, pcl, pcr; // ~25 KB of stack
	pl.init(left, kGx);
	pr.init(right, kGx);
	pcl.init(cl, kCx);
	pcr.init(cr, kCx);
	Block blocks[kBx * kBy], unmatched[kBx * kBy];
	int n = 0, nu = 0;
	double cost[kCoarseMax - kCoarseMin + 1];
	const int step = kGx / kBx;
	for (int by = 0; by < kBy; by++) {
		const int y0 = by * kRows;
		for (int bx = 0; bx < kBx; bx++) {
			const int c = bx * step + step / 2;
			const int x0 = std::max(0, c - kBlockW / 2), x1 = std::min(kGx, c + kBlockW / 2);
			double mean = 0, sq = 0;
			for (int y = y0; y < y0 + kRows; y++) {
				for (int x = x0; x < x1; x++) {
					const double v = left[y * kGx + x];
					mean += v;
					sq += v * v;
				}
			}
			const double cnt = (double)(x1 - x0) * kRows;
			mean /= cnt;
			const double var = sq / cnt - mean * mean;
			if (!(var >= kTexMin * kTexMin)) {
				continue;
			}
			// Coarse: whole shifts on the half-width grid.
			const int cx0 = x0 / 2, cx1 = (x1 + 1) / 2;
			int best = kCoarseMin;
			for (int s = kCoarseMin; s <= kCoarseMax; s++) {
				cost[s - kCoarseMin] = zsad(pcl, pcr, by, cx0, cx1, s);
				if (cost[s - kCoarseMin] < cost[best - kCoarseMin]) {
					best = s;
				}
			}
			const double cb = cost[best - kCoarseMin];
			double other = 1e30;
			for (int s = kCoarseMin; s <= kCoarseMax; s++) {
				if (std::abs(s - best) > 1) {
					other = std::min(other, cost[s - kCoarseMin]);
				}
			}
			// Coarse cells average two fine ones, so a match half a coarse cell off
			// costs more than the same match on the fine grid: a looser bound here,
			// the rule's bound on the fine refinement below.
			if (!(cb < 2.0 * kMaxCost)) {
				unmatched[nu++] = {0.0f, false, bx, by}; // texture, and no match anywhere in the search
				out.unmatched_mask[by] |= 1u << bx;
				continue;
			}
			if (!(cb < kDistinct * other)) {
				continue; // a repeating pattern
			}
			// Left-right consistency: the matched right window, searched back
			// into the left eye, must come home (within a coarse cell). Mixed
			// blocks at a near object's outline (two depths in one window) and
			// near-periodic structure find a false match one way, not both.
			{
				const int rx0 = cx0 - best, rx1 = cx1 - best;
				int back = 0;
				double bc = 1e30;
				for (int s = kCoarseMin; s <= kCoarseMax; s++) {
					// R[x] matches L[x + s]: zsad(right, left) at shift -s.
					const double c2 = zsad(pcr, pcl, by, std::max(0, rx0), std::min(kCx, rx1), -s);
					if (c2 < bc) {
						bc = c2;
						back = s;
					}
				}
				if (std::abs(back - best) > 1) {
					continue;
				}
			}
			// Fine: +-2 cells around the coarse best on the full grid, then a parabola.
			const int lo = std::max(kFineMin, 2 * best - 2), hi = std::min(kFineMax, 2 * best + 2);
			double fc[8];
			int fb = lo;
			for (int s = lo; s <= hi; s++) {
				fc[s - lo] = zsad(pl, pr, by, x0, x1, s);
				if (fc[s - lo] < fc[fb - lo]) {
					fb = s;
				}
			}
			if (!(fc[fb - lo] < kMaxCost)) {
				continue;
			}
			double sref = fb;
			if (fb > lo && fb < hi) {
				const double cm = fc[fb - 1 - lo], c0 = fc[fb - lo], cp = fc[fb + 1 - lo];
				const double den = cm - 2 * c0 + cp;
				if (den > 1e-9 && cm < 1e29 && cp < 1e29) {
					sref += std::min(0.5, std::max(-0.5, 0.5 * (cm - cp) / den));
				}
			}
			// The best match at the search's end: the block is at least this near.
			const bool sat = best == kCoarseMax || fb >= kFineMax;
			// The far end only takes textured blocks matched inside the search
			// (a match pinned at its far end is a flat patch's guess).
			const bool far_ok = var >= kFarTexMin * kFarTexMin && best > kCoarseMin && fb > kFineMin;
			blocks[n++] = {(float)(sref / kGx), sat, bx, by, far_ok};
		}
	}
	out.blocks = (uint32_t)n;
	{
		int scratch[kBx * kBy];
		out.unmatched_region = nu > 0 ? (uint32_t)largest_region(unmatched, 0, nu - 1, scratch) : 0;
	}
	if (n < (int)kNearMinBlocks) {
		return out;
	}
	std::sort(blocks, blocks + n, [](const Block &a, const Block &b) { return a.d > b.d; }); // nearest first
	// The nearest coherent group: walk from the nearest block down until there
	// are kNearMinBlocks blocks within the tolerance of each other that also
	// touch on the block grid (a lone or scattered false match is skipped).
	int members[kBx * kBy];
	for (int i = 0; i < n; i++) {
		const float di = blocks[i].d;
		const float tol = 0.008f + 0.06f * std::max(0.0f, di);
		int first = i, last = i;
		while (first > 0 && blocks[first - 1].d - di <= tol) {
			first--;
		}
		while (last + 1 < n && di - blocks[last + 1].d <= tol) {
			last++;
		}
		if (last - first + 1 < (int)kNearMinBlocks) {
			continue;
		}
		const int count = largest_region(blocks, first, last, members);
		if (count < (int)kNearMinBlocks) {
			continue;
		}
		std::sort(members, members + count); // indices into the nearest-first list
		out.near_d = blocks[members[count / 2]].d; // the region's median
		int sat = 0;
		for (int j = 0; j < count; j++) {
			sat += blocks[members[j]].sat ? 1 : 0;
		}
		out.saturated = sat * 2 >= count;
		for (int j = 0; j < count; j++) {
			out.near_mask[blocks[members[j]].by] |= 1u << blocks[members[j]].bx;
		}
		out.near_blocks = (uint32_t)count;
		break;
	}
	if (out.near_blocks == 0) {
		return out; // scattered: no group anywhere
	}
	// Farthest: p5 of the far-end blocks' disparities (the list is nearest first).
	float far_list[kBx * kBy];
	int nf = 0;
	for (int i = 0; i < n; i++) {
		if (blocks[i].far_ok) {
			far_list[nf++] = blocks[i].d;
		}
	}
	if (nf >= (int)kNearMinBlocks) {
		const float pos = 0.95f * (float)(nf - 1);
		const int i0 = (int)pos;
		const float t = pos - (float)i0;
		out.far_d = i0 + 1 < nf ? far_list[i0] * (1 - t) + far_list[i0 + 1] * t : far_list[nf - 1];
		out.far_valid = true;
	}
	out.valid = true;
	return out;
}

void
NearEnvelope::reset()
{
	*this = NearEnvelope();
}

namespace {

int
popcount6(const uint32_t *m)
{
	int n = 0;
	for (int i = 0; i < 6; i++) {
		for (uint32_t v = m[i]; v != 0; v &= v - 1) {
			n++;
		}
	}
	return n;
}

} // namespace

void
NearEnvelope::update(const NearSample &s, uint64_t now_ns)
{
	const double dt = last_ns_ != 0 && now_ns > last_ns_ ? (double)(now_ns - last_ns_) / 1e9 : 0.0;
	last_ns_ = now_ns;
	if (!s.valid) {
		have_prev_ = false;
		if (have_ && (double)(now_ns - last_valid_ns_) / 1e9 > kHoldS) {
			have_ = false;
			sat_shown_ = false;
			beyond_ = false;
		}
		return;
	}
	last_valid_ns_ = now_ns;
	if (!have_) {
		have_ = true;
		peak_ns_ = now_ns;
		shown_ = s.near_d;
		sat_shown_ = s.saturated;
		beyond_ = false;
		std::copy(s.near_mask, s.near_mask + 6, shown_mask_);
	} else if (s.near_d >= shown_) {
		// Attack: once a second probe agrees, at the less near of the two.
		if (have_prev_ && prev_ > shown_) {
			shown_ = std::min(prev_, s.near_d);
			sat_shown_ = prev_sat_ && s.saturated;
			std::copy(s.near_mask, s.near_mask + 6, shown_mask_);
			peak_ns_ = now_ns;
		} else if (s.near_d == shown_) {
			std::copy(s.near_mask, s.near_mask + 6, shown_mask_);
			peak_ns_ = now_ns;
		}
		beyond_ = false;
	} else {
		// Farther. Past the search, or really farther?
		uint32_t gone[6];
		for (int i = 0; i < 6; i++) {
			gone[i] = shown_mask_[i] & s.unmatched_mask[i];
		}
		const int carried = popcount6(shown_mask_);
		const int lost = popcount6(gone);
		if (shown_ >= kHoldFrom && carried >= (int)kNearMinBlocks && lost * 2 >= carried) {
			beyond_ = true;
			sat_shown_ = true; // at least this near, most likely nearer: pegged
			peak_ns_ = now_ns;
		} else if ((double)(now_ns - peak_ns_) / 1e9 < kPeakHoldS) {
			beyond_ = false; // the peak holds for a moment before it lets go
		} else {
			beyond_ = false;
			const float k = 1.0f - (float)std::exp(-std::min(dt, 1.0) / kReleaseTau);
			shown_ += (s.near_d - shown_) * k;
			sat_shown_ = sat_shown_ && s.saturated;
		}
	}
	have_prev_ = true;
	prev_ = s.near_d;
	prev_sat_ = s.saturated;
}

} // namespace dxrcam
