// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The picture-tap stand-in follows camui's rules: tap on release, double tap
// within 300 ms / 48 dp, long presses and drags are not taps, one pointer.
#include "check.h"
#include "touch.h"

using namespace dxrcam;

static void
tap(PictureTapDetector &d, float x, float y, double t, double hold = 0.05, int id = 0)
{
	d.touch({TouchType::Down, id, x, y, t});
	d.touch({TouchType::Up, id, x, y, t + hold});
}

int
main()
{
	PictureTapDetector d;
	d.set_viewport(2560, 1600, 2.0f);
	std::printf("a tap is a picture tap, normalised to the surface\n");
	tap(d, 1280, 400, 1.0);
	auto in = d.take_intents();
	CHECK(in.size() == 1 && in[0].kind == IntentKind::TapPicture);
	CHECK_NEAR(in[0].x, 0.5, 1e-6);
	CHECK_NEAR(in[0].y, 0.25, 1e-6);
	std::printf("a second tap within 300 ms and 48 dp is a double tap\n");
	tap(d, 1300, 410, 1.2);
	in = d.take_intents();
	CHECK(in.size() == 1 && in[0].kind == IntentKind::DoubleTapPicture);
	std::printf("too late, or too far: a new tap\n");
	tap(d, 1280, 400, 3.0);
	tap(d, 1280, 400, 3.5);
	tap(d, 1600, 400, 3.6);
	in = d.take_intents();
	CHECK(in.size() == 3 && in[1].kind == IntentKind::TapPicture && in[2].kind == IntentKind::TapPicture);
	std::printf("a long press and a drag are not taps\n");
	tap(d, 100, 100, 10.0, 0.6);
	d.touch({TouchType::Down, 0, 100, 100, 12.0});
	d.touch({TouchType::Move, 0, 130, 100, 12.05});
	d.touch({TouchType::Up, 0, 100, 100, 12.1});
	CHECK(d.take_intents().empty());
	std::printf("a second finger is ignored\n");
	d.touch({TouchType::Down, 0, 100, 100, 20.0});
	d.touch({TouchType::Down, 1, 900, 900, 20.01});
	d.touch({TouchType::Up, 1, 900, 900, 20.02});
	d.touch({TouchType::Up, 0, 100, 100, 20.05});
	in = d.take_intents();
	CHECK(in.size() == 1 && in[0].kind == IntentKind::TapPicture);
	CHECK_NEAR(in[0].x, 100.0 / 2560, 1e-6);
	return CHECK_DONE();
}
