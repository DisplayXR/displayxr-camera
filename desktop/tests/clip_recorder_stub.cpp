// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// -DDXRCAM_STUB_RECORDER=ON: the video controls without a recorder (no file).
#include "stub_recorder.h"

#include "log.h"

namespace dxrcam {

std::unique_ptr<ClipRecorder>
make_clip_recorder()
{
	LOGW("video: the STUB recorder: no file is written");
	auto log = std::make_shared<StubLog>();
	log->finish_ns = 700000000LL;
	return std::make_unique<StubRecorder>(log);
}

} // namespace dxrcam
