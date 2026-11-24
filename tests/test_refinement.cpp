// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The refinement's acceptance rule and the ramp that eases a new estimate in.
#include "check.h"
#include "refinement.h"

using namespace dxrcam;

int
main()
{
	RefinementPolicy p;
	RefinementReport r;
	std::string why;
	CHECK(!refinement_accepted(r, p, &why)); // an older runtime: nothing
	r.present = true;
	CHECK(!refinement_accepted(r, p, &why)); // not fitted
	r.valid = true;
	r.matches = 60;
	r.windows = 1;
	r.measured_f = 1025.6f;
	r.A = 0.0035f; // 3.6 px
	CHECK(!refinement_accepted(r, p, &why)); // too few matches, one window
	r.windows = 2;
	r.residual_px = 0.19f;
	CHECK(refinement_accepted(r, p, &why)); // a second window confirms (the dark-room case)
	r.residual_px = 1.9f;
	CHECK(!refinement_accepted(r, p, &why)); // ... but not this one
	r.matches = 40;
	r.residual_px = 0.0f;
	CHECK(!refinement_accepted(r, p, &why)); // below the service's own minimum
	r.windows = 1;
	r.matches = 456;
	CHECK(refinement_accepted(r, p, &why));
	r.A = 0.01f; // 10 px: beyond the estimator's own clamp
	CHECK(!refinement_accepted(r, p, &why));
	r.A = 0.0f;
	r.B = 0.05f;
	CHECK(!refinement_accepted(r, p, &why));
	r.B = 0.0f;
	CHECK(refinement_accepted(r, p, &why)); // "measured and aligned" is a valid answer
	r.A = NAN;
	CHECK(!refinement_accepted(r, p, &why));

	// The ramp: smooth, monotone, exact at the end, restartable.
	CorrectionRamp ramp;
	ramp.start(0.0f, 0.0f, 0.004f, -0.002f, 10);
	float a = 0, b = 0, pa = -1;
	int n = 0;
	bool more = true;
	while (more) {
		more = ramp.step(&a, &b);
		CHECK(a >= pa); // monotone
		CHECK(a - (pa < 0 ? 0 : pa) <= 0.004f * 0.16f); // no step larger than ~1/6 of the change
		pa = a;
		n++;
	}
	CHECK(n == 10);
	CHECK_NEAR(a, 0.004, 1e-9);
	CHECK_NEAR(b, -0.002, 1e-9);
	CHECK(!ramp.active());
	CHECK(!ramp.step(&a, &b) && a == 0.004f);
	// A new estimate mid-ramp starts from where the picture is.
	ramp.start(0.004f, -0.002f, 0.0f, 0.0f, 10);
	for (int i = 0; i < 5; i++) {
		ramp.step(&a, &b);
	}
	const float mid = a;
	ramp.start(0.0f, 0.0f, 0.002f, 0.0f, 10);
	float a1 = 0;
	ramp.step(&a1, &b);
	CHECK(std::fabs(a1 - mid) < 0.001f); // no jump back to the old start
	CHECK(describe(r).find("matches 456") != std::string::npos);
	return CHECK_DONE();
}
