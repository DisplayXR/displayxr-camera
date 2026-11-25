// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// PR #12 review #7 / #9: GPU objects are released after the frames that could
// use them, never by waiting for the (runtime-shared) device.
#include "check.h"

#include "deferred_release.h"

#include <vector>

using namespace dxrcam;

int
main()
{
	DeferredRelease d;
	std::vector<int> done;
	const uint32_t in_flight = 3;
	d.retire([&] { done.push_back(1); }, in_flight + 1);
	d.retire([&] { done.push_back(2); }, 1);
	d.retire([&] { done.push_back(0); }, 0); // nothing in flight uses it: at once
	CHECK(done.size() == 1 && done[0] == 0 && d.pending() == 2);
	d.frame_begun();
	CHECK(done.size() == 2 && done[1] == 2);
	for (uint32_t i = 0; i < in_flight - 1; i++) {
		d.frame_begun();
		CHECK(done.size() == 2); // a frame in flight may still read it
	}
	d.frame_begun(); // the 4th frame start since: every older frame's fence passed
	CHECK(done.size() == 3 && done[2] == 1 && d.pending() == 0);
	// A release that retires more (a pipeline whose sampler goes later): kept.
	d.retire([&] { d.retire([&] { done.push_back(4); }, 1); }, 1);
	d.frame_begun();
	CHECK(d.pending() == 1);
	d.frame_begun();
	CHECK(done.back() == 4);
	// Teardown: the device is idle, everything goes.
	d.retire([&] { done.push_back(5); }, 9);
	d.flush();
	CHECK(done.back() == 5 && d.pending() == 0);
	return CHECK_DONE();
}
