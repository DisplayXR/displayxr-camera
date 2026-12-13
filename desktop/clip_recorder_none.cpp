// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  No video recording in this build, see clip_recorder.h.
 */

#include "clip_recorder.h"

namespace dxrcam {

std::unique_ptr<ClipRecorder>
make_clip_recorder()
{
	return nullptr;
}

} // namespace dxrcam
