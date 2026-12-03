// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The screen side of the topology rule: the classes a device's cameras need,
// the atlas that holds them, the tile in the class the screen is in.
#include "screen_layout.h"
#include "check.h"

using namespace dxrcam;

int
main()
{
	const std::vector<ModeGrid> phone_modes = {{1, 1, 1.0f, 1.0f}, {2, 1, 0.75f, 0.75f}}; // 2D, LeiaSR (logged)

	std::printf("classes the listed cameras need\n");
	{
		// The phone: one front pair, 720x1280 eyes, orientation unknown -> portrait.
		const std::vector<ListedCamera> phone = {{Facing::Front, 720, 1280, -1}};
		CHECK(needed_screen_classes(phone, true, kClassLandscape) == kClassPortrait);
		// The tablet NP02J (portrait-natural, used landscape; its runtime reports
		// rear 90 with 1920x1440 eyes, front 270 with 1280x960): landscape only.
		const std::vector<ListedCamera> tablet = {{Facing::Rear, 1920, 1440, 90}, {Facing::Front, 1280, 960, 270}};
		CHECK(needed_screen_classes(tablet, true, kClassPortrait) == kClassLandscape);
		// The same tablet on a runtime that does not say: landscape eyes -> landscape.
		const std::vector<ListedCamera> tablet7 = {{Facing::Rear, 1280, 720, -1}, {Facing::Front, 1280, 720, -1}};
		CHECK(needed_screen_classes(tablet7, true, kClassPortrait) == kClassLandscape);
		// A landscape-natural device whose pairs are upright in landscape (reported
		// 0, or unknown with landscape eyes): landscape as well.
		const std::vector<ListedCamera> ln = {{Facing::Rear, 1920, 1440, 0}, {Facing::Front, 1280, 720, -1}};
		CHECK(needed_screen_classes(ln, false, kClassPortrait) == kClassLandscape);
		// A device whose two pairs disagree: both.
		const std::vector<ListedCamera> mixed = {{Facing::Rear, 1280, 720, 0}, {Facing::Front, 1280, 720, 90}};
		CHECK(needed_screen_classes(mixed, false, kClassLandscape) == (kClassLandscape | kClassPortrait));
		// Nothing listed: the fallback.
		CHECK(needed_screen_classes({}, true, kClassLandscape) == kClassLandscape);
	}

	std::printf("atlas: landscape only is what the app always made\n");
	{
		// The phone's numbers held landscape (logged before this change: 3600x1080).
		const Extent l = atlas_extent(phone_modes, 2400, 1080, kClassLandscape);
		CHECK(l.w == 3600 && l.h == 1080);
		// Portrait only: 2 x 0.75 x 1080 = 1620 wide (never below the panel's 1080), 2400 tall.
		const Extent p = atlas_extent(phone_modes, 2400, 1080, kClassPortrait);
		CHECK(p.w == 1620 && p.h == 2400);
		// Both: each axis the larger.
		const Extent b = atlas_extent(phone_modes, 2400, 1080, kClassLandscape | kClassPortrait);
		CHECK(b.w == 3600 && b.h == 2400);
		// No panel numbers: the 2560x1600 stand-in, landscape.
		const Extent z = atlas_extent({}, 0, 0, 0);
		CHECK(z.w == 2560 && z.h == 1600);
	}

	std::printf("tile: the panel in the class the screen is in, times the view scale\n");
	{
		const Extent a = atlas_extent(phone_modes, 2400, 1080, kClassPortrait);
		const Extent tp = tile_extent(phone_modes[1], 2400, 1080, ScreenClass::Portrait, a);
		CHECK(tp.w == 810 && tp.h == 1800); // two 810x1800 tiles side by side in 1620x2400
		const Extent t2d = tile_extent(phone_modes[0], 2400, 1080, ScreenClass::Portrait, a);
		CHECK(t2d.w == 1080 && t2d.h == 2400);
		// Landscape on a landscape atlas: as before (1800x810).
		const Extent al = atlas_extent(phone_modes, 2400, 1080, kClassLandscape);
		const Extent tl = tile_extent(phone_modes[1], 2400, 1080, ScreenClass::Landscape, al);
		CHECK(tl.w == 1800 && tl.h == 810);
		// A class the atlas was not sized for: clamped to it, never outside.
		const Extent tc = tile_extent(phone_modes[1], 2400, 1080, ScreenClass::Landscape, a);
		CHECK(tc.w == 810 && tc.h == 810);
		CHECK(tc.w * 2 <= a.w && tc.h <= a.h);
		// No panel numbers: the atlas split by the grid.
		const Extent tz = tile_extent(phone_modes[1], 0, 0, ScreenClass::Portrait, Extent{3000, 1000});
		CHECK(tz.w == 1500 && tz.h == 1000);
	}
	std::printf("UI scale: the tablet's is pinned, a dp is one physical size in both orientations\n");
	{
		// The tablet (window 2560x1600, always used landscape): exactly the
		// tile_w / 1280 it always had, whatever its mode's tile.
		for (const Extent t : {Extent{2560, 1600}, Extent{1280, 800}, Extent{1280, 1600}, Extent{1920, 1200}}) {
			CHECK(ui_tile_px_per_dp(t.w, t.h, 2560, 1600) == (float)t.w / 1280.0f);
		}
		CHECK(ui_tile_px_per_dp(1280, 800, 0, 0) == 1.0f); // no window size yet: as before
		// The phone, 3D mode at 0.75: landscape tile 1800x810 on 2400x1080, portrait
		// tile 810x1800 on 1080x2400. Window pixels per dp, both axes, both ways:
		// 2400 / 1280 = 1.875.
		const float dl = ui_tile_px_per_dp(1800, 810, 2400, 1080);
		const float dp = ui_tile_px_per_dp(810, 1800, 1080, 2400);
		CHECK_NEAR(dl, 1800.0 / 1280.0, 1e-6);
		CHECK_NEAR(dp, dl, 1e-6); // same tile px per dp (the tile scale is the same both ways)
		CHECK_NEAR(dl * 2400.0 / 1800.0, 1.875, 1e-6); // window px per dp, x
		CHECK_NEAR(dp * 1080.0 / 810.0, 1.875, 1e-6);
		CHECK_NEAR(dp * 2400.0 / 1800.0, 1.875, 1e-6); // and y
		// The old scale in portrait (810 / 1280 = 0.63) was 0.45 of this.
		CHECK(810.0f / 1280.0f < 0.5f * dp);
		// The 2D mode's full-panel tile: the same physical size again.
		CHECK_NEAR(ui_tile_px_per_dp(1080, 2400, 1080, 2400) * 1080.0 / 1080.0, 1.875, 1e-6);
		// Portrait at that scale: 576 x 1280 dp, the 132 dp rail and 84 dp shutter fit.
		CHECK_NEAR(810.0 / dp, 576.0, 0.5);
		CHECK_NEAR(1800.0 / dp, 1280.0, 0.5);
	}

	std::printf("the runtime's stereo matches the screen as held\n");
	{
		// The phone held portrait (logged): 3D mode, eyes 65 mm apart along x.
		CHECK(runtime_stereo_matches_screen(2, 2, 0.065f, 0.0f));
		CHECK(runtime_stereo_matches_screen(2, 2, -0.065f, 0.001f));
		// Eyes stacked along the screen's y: wrong 3D in this orientation.
		CHECK(!runtime_stereo_matches_screen(2, 2, 0.0f, 0.065f));
		CHECK(!runtime_stereo_matches_screen(2, 2, 0.01f, -0.06f));
		// A 2D mode is not stereo; one located view says nothing about direction.
		CHECK(!runtime_stereo_matches_screen(1, 1, 0.0f, 0.0f));
		CHECK(runtime_stereo_matches_screen(2, 1, 0.0f, 0.0f));
	}

	std::printf("the wrong-3D decision over time\n");
	{
		const uint64_t ms = 1000000ull;
		Wrong3dGate g;
		// The phone's flicker (logged): wrong for ~30 ms, right again, wrong
		// for ~120 ms... never long enough to show flat.
		CHECK(!wrong_3d_gate_update(g, true, 0));
		CHECK(!wrong_3d_gate_update(g, true, 30 * ms));
		CHECK(!wrong_3d_gate_update(g, false, 33 * ms));
		CHECK(!wrong_3d_gate_update(g, true, 680 * ms));
		CHECK(!wrong_3d_gate_update(g, true, 800 * ms));
		CHECK(!wrong_3d_gate_update(g, false, 810 * ms));
		// Really wrong (eyes stacked for good): flat after 0.5 s, not before.
		CHECK(!wrong_3d_gate_update(g, true, 1000 * ms));
		CHECK(!wrong_3d_gate_update(g, true, 1499 * ms));
		CHECK(wrong_3d_gate_update(g, true, 1500 * ms));
		// Back to 3D after 0.25 s of right answers; a single right frame does not.
		CHECK(wrong_3d_gate_update(g, false, 2000 * ms));
		CHECK(wrong_3d_gate_update(g, true, 2100 * ms));
		CHECK(wrong_3d_gate_update(g, false, 2200 * ms));
		CHECK(wrong_3d_gate_update(g, false, 2449 * ms));
		CHECK(!wrong_3d_gate_update(g, false, 2450 * ms));
	}

	std::printf("the class to start in before a camera is open\n");
	{
		const std::vector<ListedCamera> phone = {{Facing::Front, 720, 1280, -1}};
		CHECK(start_screen_class(needed_screen_classes(phone, true, 0)) == (int)ScreenClass::Portrait);
		const std::vector<ListedCamera> tablet = {{Facing::Rear, 1920, 1440, 90}, {Facing::Front, 1280, 960, 270}};
		CHECK(start_screen_class(needed_screen_classes(tablet, true, 0)) == (int)ScreenClass::Landscape);
		// Cameras that need both classes, or none listed: the open camera decides.
		CHECK(start_screen_class(kClassLandscape | kClassPortrait) == -1);
		CHECK(start_screen_class(needed_screen_classes({}, true, 0)) == -1);
	}
	return CHECK_DONE();
}
