// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Acquired frame layouts are checked against the mapping before any read.
#include "check.h"
#include "frame_layout.h"

using namespace dxrcam;

static FrameLayout
good()
{
	FrameLayout l;
	l.width = 2560;
	l.height = 720;
	l.pitch[0] = l.pitch[1] = 2560;
	l.offset[0] = 0;
	l.offset[1] = 2560ull * 720;
	l.slot_stride = 2560ull * 720 * 3 / 2;
	l.slot_count = 3;
	l.section_size = l.slot_stride * 3;
	l.slot = 2;
	return l;
}

int
main()
{
	std::string why;
	CHECK(validate_nv12_layout(good(), &why));
	FrameLayout l = good();
	l.slot = 3;
	CHECK(!validate_nv12_layout(l, &why) && why.find("slot") != std::string::npos);
	l = good();
	l.section_size -= 1;
	CHECK(!validate_nv12_layout(l, &why));
	l = good();
	l.pitch[0] = 2000;
	CHECK(!validate_nv12_layout(l, &why));
	l = good();
	l.offset[1] += 1; // CbCr runs past the slot
	CHECK(!validate_nv12_layout(l, &why) && why.find("CbCr") != std::string::npos);
	l = good();
	l.offset[0] = ~0ull - 10; // overflow
	CHECK(!validate_nv12_layout(l, &why));
	l = good();
	l.width = 2559; // NV12 needs an even width
	CHECK(!validate_nv12_layout(l, &why));
	// Odd height: the CbCr plane has ceil(h / 2) rows.
	l = good();
	l.height = 721;
	CHECK(nv12_plane_bytes(l, 1) == 2560ull * 361);
	l.offset[1] = 2560ull * 721;
	l.slot_stride = l.offset[1] + 2560ull * 360; // one CbCr row short
	l.section_size = l.slot_stride * 3;
	CHECK(!validate_nv12_layout(l, &why));
	l.slot_stride += 2560;
	l.section_size = l.slot_stride * 3;
	CHECK(validate_nv12_layout(l, &why));
	return CHECK_DONE();
}
