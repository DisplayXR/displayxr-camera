// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The 2D/3D keys, the same in every DisplayXR app:
 *           Ctrl+Shift+3  switch between 2D and 3D
 *           Ctrl+Shift+2  go to 2D
 *           Ctrl+Shift+1  go to 3D
 *         The digits are the PHYSICAL top-row keys (pass the scancode's digit):
 *         with Shift held the keycode is another character on every layout.
 *         Exactly Ctrl+Shift: no Alt, and Control on macOS too, never Cmd
 *         (Cmd+Shift+3 is the screenshot). Ctrl+Shift+4 is reserved for
 *         converting 2D to 3D. No bare key changes the mode, V included.
 */

#pragma once

namespace dxrcam {

enum class ModeKey
{
	Pass, //!< not a 2D/3D key
	Toggle,
	Go2D,
	Go3D,
};

//! @p digit: 1..9 for that physical top-row key, else 0.
inline ModeKey
classify_mode_key(int digit, bool ctrl, bool shift, bool alt, bool gui)
{
	if (!ctrl || !shift || alt || gui) {
		return ModeKey::Pass;
	}
	switch (digit) {
	case 1: return ModeKey::Go3D;
	case 2: return ModeKey::Go2D;
	case 3: return ModeKey::Toggle;
	default: return ModeKey::Pass;
	}
}

} // namespace dxrcam
