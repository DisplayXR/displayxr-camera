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
		// The tablet (portrait-natural, rear 90 + front 270): landscape only.
		const std::vector<ListedCamera> tablet = {{Facing::Rear, 1920, 1440, 90}, {Facing::Front, 1280, 720, 270}};
		CHECK(needed_screen_classes(tablet, true, kClassPortrait) == kClassLandscape);
		// The same tablet on a runtime that does not say: 1280x720 eyes -> landscape.
		const std::vector<ListedCamera> tablet7 = {{Facing::Rear, 1280, 720, -1}, {Facing::Front, 1280, 720, -1}};
		CHECK(needed_screen_classes(tablet7, true, kClassPortrait) == kClassLandscape);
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
	return CHECK_DONE();
}
