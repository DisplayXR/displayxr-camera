// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// Which microphone is used, and when its samples were captured (microphone.h).
#include "../../tests/check.h"
#include "microphone.h"

#include <algorithm>
#include <cstdlib>

using namespace dxrcam;

int
main()
{
	const std::vector<std::string> names = {"Microphone Array (Realtek Audio)", "Microphone (SpatialLabs Eyes)", "Headset"};
	MicChoice c;
	CHECK(choose_microphone(names, c, "SpatialLabs Eyes") == 1);
	CHECK(choose_microphone(names, c, "spatiallabs-eyes") == 1);
	CHECK(choose_microphone(names, c, "Another camera") == kMicSystem);
	CHECK(choose_microphone(names, c, "") == kMicSystem);
	CHECK(choose_microphone({}, c, "SpatialLabs Eyes") == kMicSystem);
	c.kind = MicChoice::Kind::Named;
	c.name = "Headset";
	CHECK(choose_microphone(names, c, "SpatialLabs Eyes") == 2);
	c.name = "Not plugged in";
	CHECK(choose_microphone(names, c, "SpatialLabs Eyes") == 1);

	// A block of 10 ms that is handed over when full began 10 ms earlier, however
	// late the thread got to it, and the blocks join without a gap.
	{
		MicClock k;
		const int64_t ms = 1000000, t0 = 5000 * ms;
		std::srand(1);
		int64_t last = 0;
		double worst = 0;
		for (int i = 0; i < 3000; i++) {
			const int64_t begins = t0 + i * 10 * ms;
			const int64_t late = i == 0 ? 7 * ms : (std::rand() % 4000) * 1000; // up to 4 ms, the first 7
			const int64_t t = k.stamp(begins + 10 * ms + late, 480);
			if (i > 50) {
				worst = std::max(worst, std::fabs((double)(t - begins)) / 1e6);
				CHECK(std::llabs(t - last - 10 * ms) < ms / 2);
			}
			last = t;
		}
		std::printf("clock: at most %.2f ms off\n", worst);
		CHECK(worst < 1.0);
	}
	// A device clock that is 200 ppm slow is followed; a pause starts over.
	{
		MicClock k;
		int64_t now = 1000000000LL, t = 0;
		for (int i = 0; i < 60000; i++) {
			now += 10002000;
			t = k.stamp(now, 480);
		}
		CHECK_NEAR((double)(now - t) / 1e6, 10.0, 1.0);
		now += 700000000LL;
		CHECK(k.stamp(now, 480) == now - 10000000LL);
	}
	return CHECK_DONE();
}
