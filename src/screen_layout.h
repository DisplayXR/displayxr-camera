// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The screen side of the topology rule (view_math.h
 *         stereo_screen_class): which screen orientation classes a device's
 *         cameras need, how large the swapchain atlas must be to hold every
 *         rendering mode's tiles in those classes, and the tile size for the
 *         class the screen is in now. Pure; host-tested.
 *
 * The atlas is created once per session and never recreated on rotation, so
 * it is sized for every class a listed camera can ask for: landscape tiles
 * (panel long x short, times the mode's view scale), portrait tiles (short x
 * long), or both. A class it was not sized for (a camera that appeared later)
 * still works: the tile is clamped to the atlas, at a lower resolution.
 */

#pragma once

#include "view_math.h"

#include <cstdint>
#include <vector>

namespace dxrcam {

//! One rendering mode's tile grid (XrDisplayRenderingModeInfoDXR).
struct ModeGrid
{
	uint32_t cols = 1, rows = 1;
	float sx = 1.0f, sy = 1.0f; //!< view scale against the panel, per axis of the CURRENT orientation
};

struct Extent
{
	uint32_t w = 0, h = 0;
};

//! A camera as the runtime lists it, for the class it needs.
struct ListedCamera
{
	Facing facing = Facing::Rear;
	uint32_t eye_w = 0, eye_h = 0;
	int32_t orientation_deg = -1; //!< XrStereoCameraOrientationDXR, -1 = unknown
};

//! Bits of the screen classes the listed cameras need: 1 = landscape, 2 = portrait.
constexpr uint32_t kClassLandscape = 1u, kClassPortrait = 2u;

//! The classes @p cams need (stereo_screen_class of each); none listed:
//! @p fallback (the class the screen is in, or the app's default).
uint32_t
needed_screen_classes(const std::vector<ListedCamera> &cams, bool natural_portrait, uint32_t fallback);

//! The atlas that holds every mode's tile grid in each class of @p classes,
//! never smaller than the panel itself in those classes. @p big x @p small is
//! the panel's long x short side in pixels (0: a 2560x1600 stand-in).
Extent
atlas_extent(const std::vector<ModeGrid> &modes, uint32_t big, uint32_t small, uint32_t classes);

//! One view's tile for mode @p m with the screen in @p cls: the panel in that
//! class times the view scale, clamped to what the atlas holds.
Extent
tile_extent(const ModeGrid &m, uint32_t big, uint32_t small, ScreenClass cls, Extent atlas);

/*!
 * camui's scale: pixels of the TILE per dp, so that a dp is the same physical
 * size in either orientation. camui's reference is 1280 dp along the panel's
 * LONG side (the approved 1280x800 dp landscape); the UI is drawn into the
 * tile and the runtime stretches the tile onto the window (@p surface_w x
 * @p surface_h, the window's pixels), so one surface pixel per dp is
 * long side / 1280, carried into the tile by tile_w / surface_w.
 *
 * In landscape (surface wider than tall) this is exactly tile_w / 1280, the
 * scale the app always used (the tablet's UI is unchanged). The previous
 * tile_w / 1280 in portrait took the SHORT side as 1280 dp and drew the UI at
 * 0.45 of its size on a 1080x2400 phone.
 */
float
ui_tile_px_per_dp(uint32_t tile_w, uint32_t tile_h, uint32_t surface_w, uint32_t surface_h);

/*!
 * The runtime weaves stereo for the screen as it is held: its 3D mode is
 * active (@p mode_views >= 2) and the two located eyes are apart along the
 * screen's x more than along its y (@p eye_dx, @p eye_dy: right minus left in
 * the view space, which follows the screen). Fewer than two located views
 * says nothing about the direction: true when the mode is 3D.
 *
 * False with a 3D mode means wrong 3D (the pair's horizontal disparity woven
 * for eyes stacked vertically): the viewfinder then shows one eye to both
 * (flat) and says so, rather than wrong depth.
 */
bool
runtime_stereo_matches_screen(uint32_t mode_views, uint32_t located, float eye_dx, float eye_dy);

/*!
 * The wrong-3D decision over time. runtime_stereo_matches_screen() is one
 * frame's view; the runtime's eye pair can disagree with itself for a frame or
 * two (one source answering in another frame while the screen turns, or a
 * fallback source), and following every frame flipped the viewfinder between
 * 3D and flat several times a second. So the shown state changes only once
 * the other answer has held for a while: kWrong3dEnterNs to go flat (a short
 * glitch never shows), kWrong3dLeaveNs to come back (3D returns promptly).
 */
constexpr uint64_t kWrong3dEnterNs = 500000000ull; //!< 0.5 s of "wrong" before showing flat
constexpr uint64_t kWrong3dLeaveNs = 250000000ull; //!< 0.25 s of "right" before showing 3D again

struct Wrong3dGate
{
	bool shown = false;       //!< the state the viewfinder shows (true = flat, "not available")
	bool pending = false;    //!< the other state has been seen since @ref since_ns
	uint64_t since_ns = 0;
};

//! One frame's answer @p wrong_now at @p now_ns; returns the state to show.
bool
wrong_3d_gate_update(Wrong3dGate &g, bool wrong_now, uint64_t now_ns);

/*!
 * The screen class to start in before a camera is open, from the cameras the
 * runtime lists: the one class they all need, or -1 when they need both (or
 * none is listed) and the open camera will decide.
 */
int
start_screen_class(uint32_t needed_classes);

} // namespace dxrcam
