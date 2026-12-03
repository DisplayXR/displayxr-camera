// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The depth meter's own wide near search, and the near end's
 *         attack / release envelope. App code; the vendored convergence rule
 *         (third_party/dxr_autoconv) is untouched and still places the screen
 *         plane.
 *
 * Why a second search. The rule block-matches the 256x24 grids over +-20 %
 * of the eye width (its default) and takes the p95 of nearness: content
 * nearer than d = 0.2 (7 cm on a 15 mm phone pair, 18 cm on a 45 mm tablet
 * pair) is outside its search and cannot be matched at all, and content
 * covering less than ~5 % of the picture is below its percentile. Both made
 * the meter show the BACKGROUND while a hand was right at the lens.
 *
 * This search, on the same grids:
 *  - one sided: a parallel rig only sees d >= 0 (a little below for
 *    calibration error), out to kNearSearchMax = 0.5 eye widths;
 *  - coarse to fine: whole shifts on a half-width (128-cell) grid, then +-2
 *    fine cells around the best on the full grid, parabola refined;
 *  - zero-mean SAD (the two lenses' exposures differ a little; that offset
 *    swamps a low-texture block in a plain SAD) and a lower texture floor;
 *  - the nearest COHERENT group of blocks, not a percentile: at least
 *    kNearMinBlocks blocks within a small tolerance of each other (one stray
 *    block never moves the meter);
 *  - saturation reported: a block whose best match is at the search's end
 *    is "at least this near", and the estimate says so.
 * Disparity is the file sign (x_left - x_right) in eye widths throughout.
 */

#pragma once

#include <cstdint>

namespace dxrcam {

constexpr uint32_t kNearGridX = 256; //!< = U_STEREO_AUTO_GRID_X (the grids this searches)
constexpr uint32_t kNearGridY = 24;  //!< = U_STEREO_AUTO_GRID_Y
constexpr float kNearSearchMax = 0.5f;   //!< nearest disparity searched (eye widths)
constexpr float kNearSearchMin = -0.03f; //!< a little behind infinity (calibration error)
constexpr uint32_t kNearMinBlocks = 3;   //!< a coherent group must have at least this many blocks
/*!
 * The far end's own block test. A block counts for the far end only with the
 * convergence rule's texture floor (std dev of luma >= 4, not the near search's
 * lower 2) and a best match strictly inside the search's far end: on a plain
 * ceiling the low-texture blocks "matched" at the search's far end
 * (kNearSearchMin, a little behind infinity) and the far end read -0.032 eye
 * widths, behind infinity, which no parallel rig can see.
 */
constexpr double kFarTexMin = 4.0;

struct NearEstimate
{
	bool valid = false;     //!< at least kNearMinBlocks confident blocks
	float near_d = 0;       //!< the nearest coherent group's disparity (file sign)
	float far_d = 0;        //!< the farthest content: p5 of the far-end blocks' disparities
	bool far_valid = false; //!< at least kNearMinBlocks blocks passed the far end's test (kFarTexMin)
	bool saturated = false; //!< the nearest group is at the search's end: at least near_d
	uint32_t blocks = 0;    //!< confident blocks
	uint32_t near_blocks = 0; //!< blocks in the nearest group
	//! The largest connected region of textured blocks that match NOTHING in
	//! the search: what content nearer than kNearSearchMax looks like (and
	//! also an occlusion edge or a moving object, so it only ever HOLDS a
	//! near end the meter already saw coming; NearEnvelope).
	uint32_t unmatched_region = 0;
	uint32_t near_mask[6] = {};      //!< the nearest group's blocks, one bit per block column, per block row
	uint32_t unmatched_mask[6] = {}; //!< every textured block that matched nothing
};

/*!
 * One wide search on the two upright eyes' grids (kNearGridX x kNearGridY
 * floats each, luma 0..255: the grids the rule gets). Pure, no state.
 */
NearEstimate
near_probe_estimate(const float *left_grid, const float *right_grid);

//! One probe's near end, as the envelope takes it.
struct NearSample
{
	bool valid = false;
	float near_d = 0;       //!< file sign
	bool saturated = false; //!< at the search's end
	uint32_t near_mask[6] = {};
	uint32_t unmatched_mask[6] = {};
};

/*!
 * The meter's near end over time: fast attack, slow release.
 *  - Nearer: follows once two consecutive probes agree (the less near of the
 *    two), so a hand shows within two probes (~100-200 ms at ten probes a
 *    second) and a single stray probe never flashes the bar.
 *  - Farther: the peak is held for kPeakHoldS (a hand brought close for a
 *    moment stays readable), then first-order release, kReleaseTau.
 *  - Gone past the search: when the near end was already close
 *    (>= kHoldFrom) and most of the blocks that carried it now match nothing
 *    at all (textured content nearer than the search reaches), it is held and
 *    reported saturated instead of released. The hold needs the near end to
 *    have been SEEN coming: an unmatched patch alone never raises it.
 *  - No estimate: holds the last value for kHoldS, then lets go.
 */
class NearEnvelope
{
public:
	static constexpr float kPeakHoldS = 1.0f;  //!< seconds the nearest reading is held before it releases
	static constexpr float kReleaseTau = 0.6f; //!< seconds (95 % back in ~1.8 s after the hold)
	static constexpr float kHoldS = 0.5f;
	static constexpr float kHoldFrom = 0.6f * kNearSearchMax; //!< 0.3 eye widths

	void
	reset();

	//! One probe at @p now_ns.
	void
	update(const NearSample &s, uint64_t now_ns);

	bool
	have() const
	{
		return have_;
	}
	float
	value() const
	{
		return shown_;
	}
	bool
	saturated() const
	{
		return sat_shown_;
	}
	//! The near end is held because its content went past the search.
	bool
	beyond() const
	{
		return beyond_;
	}

private:
	bool have_ = false;
	float shown_ = 0;
	bool sat_shown_ = false;
	bool beyond_ = false;
	bool have_prev_ = false;
	float prev_ = 0;
	bool prev_sat_ = false;
	uint32_t shown_mask_[6] = {}; //!< the blocks that carried the shown near end
	uint64_t last_ns_ = 0;
	uint64_t last_valid_ns_ = 0;
	uint64_t peak_ns_ = 0; //!< when the shown value was last set by an attack (or met again)
};

} // namespace dxrcam
