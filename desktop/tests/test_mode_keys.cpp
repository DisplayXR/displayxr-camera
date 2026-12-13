// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The DisplayXR-wide 2D/3D keys (mode_keys.h).

#include "mode_keys.h"

#include <cstdio>

using namespace dxrcam;

static int failures = 0;
#define CHECK(c)                                                                                                       \
	do {                                                                                                           \
		if (!(c)) {                                                                                            \
			std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                               \
			failures++;                                                                                    \
		}                                                                                                      \
	} while (0)

int
main()
{
	CHECK(classify_mode_key(3, true, true, false, false) == ModeKey::Toggle);
	CHECK(classify_mode_key(2, true, true, false, false) == ModeKey::Go2D);
	CHECK(classify_mode_key(1, true, true, false, false) == ModeKey::Go3D);
	CHECK(classify_mode_key(4, true, true, false, false) == ModeKey::Pass); // reserved
	CHECK(classify_mode_key(0, true, true, false, false) == ModeKey::Pass); // any other key
	for (int d = 1; d <= 3; d++) {
		CHECK(classify_mode_key(d, false, false, false, false) == ModeKey::Pass); // bare digit
		CHECK(classify_mode_key(d, true, false, false, false) == ModeKey::Pass);
		CHECK(classify_mode_key(d, false, true, false, false) == ModeKey::Pass);
		CHECK(classify_mode_key(d, true, true, true, false) == ModeKey::Pass);
		CHECK(classify_mode_key(d, false, true, false, true) == ModeKey::Pass); // Cmd+Shift: a screenshot
		CHECK(classify_mode_key(d, true, true, false, true) == ModeKey::Pass);
	}
	return failures == 0 ? 0 : 1;
}
