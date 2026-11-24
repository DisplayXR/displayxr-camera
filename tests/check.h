// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Minimal checks for the host tests.
#pragma once
#include <cmath>
#include <cstdio>
static int g_fail = 0;
#define CHECK(cond)                                                                                                    \
	do {                                                                                                           \
		if (!(cond)) {                                                                                         \
			std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)
#define CHECK_NEAR(a, b, tol)                                                                                          \
	do {                                                                                                           \
		const double _a = (a), _b = (b);                                                                       \
		if (!(std::fabs(_a - _b) <= (tol))) {                                                                  \
			std::printf("  FAIL %s:%d: %s = %.5f, expected %.5f\n", __FILE__, __LINE__, #a, _a, _b);       \
			g_fail++;                                                                                      \
		}                                                                                                      \
	} while (0)
#define CHECK_DONE() (std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail), g_fail ? 1 : 0)
