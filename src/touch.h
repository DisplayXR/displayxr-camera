// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Touch -> intents, the host side of the seam with the UI module.
 *
 * Touch reaches native as raw pointer events (MainActivity.dispatchTouchEvent,
 * queued, drained on the render thread). They go to the UI FIRST: with the UI
 * module (camui, PR #4) present that is `ui.touch(e)` and the UI returns
 * intents, a tap that hits no control coming back as TapPicture /
 * DoubleTapPicture normalised to its picture rect. Until it is merged,
 * PictureTapDetector stands in for it with the same rules for picture taps
 * (camui README "Rules the host can rely on"): a tap fires on release; a second
 * tap within 300 ms and 48 dp fires DoubleTapPicture instead; a press longer
 * than 500 ms or moving more than 8 dp is not a tap; one pointer drives it.
 *
 * The event and intent types mirror camui's (camui::TouchEvent / Intent) field
 * for field, so the integration is a type swap, not a rewrite.
 */

#pragma once

#include <cstdint>
#include <vector>

namespace dxrcam {

enum class TouchType : uint32_t
{
	Down,
	Move,
	Up,
	Cancel
};

//! = camui::TouchEvent.
struct TouchEvent
{
	TouchType type = TouchType::Down;
	int pointer_id = 0;
	float x = 0, y = 0; //!< surface pixels
	double t = 0;       //!< seconds, the render loop's monotonic clock
};

//! The subset of camui::IntentKind the viewfinder acts on today.
enum class IntentKind : uint32_t
{
	TapPicture,       //!< x, y: normalised to the picture rect
	DoubleTapPicture, //!< x, y
	Flip,             //!< switch front / rear
};

//! = camui::Intent.
struct Intent
{
	IntentKind kind = IntentKind::TapPicture;
	float value = 0;
	float x = 0, y = 0;
};

//! Stand-in for camui's picture-tap rules (no controls: everything is picture).
class PictureTapDetector
{
public:
	//! Surface size (px) and density (px per dp); the picture rect is the whole surface.
	void
	set_viewport(float width_px, float height_px, float density);

	void
	touch(const TouchEvent &e);

	std::vector<Intent>
	take_intents();

private:
	float w_ = 1, h_ = 1, dp_ = 1;
	bool down_ = false;
	int pointer_ = -1;
	float x0_ = 0, y0_ = 0;
	double t0_ = 0;
	bool moved_ = false;
	bool have_last_tap_ = false;
	double last_tap_t_ = 0;
	float last_tap_x_ = 0, last_tap_y_ = 0;
	std::vector<Intent> out_;
};

} // namespace dxrcam
