// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// ConnectionGate: a blocking call waits for the frame in flight, keeps new
// frames out, and cannot be starved by a busy frame loop.
#include "check.h"
#include "connection_gate.h"

#include <atomic>
#include <thread>

using namespace dxrcam;

int
main()
{
	ConnectionGate g;
	std::printf("frames enter freely while nobody blocks\n");
	CHECK(g.try_enter_frame());
	g.leave_frame();
	CHECK(!g.blocked());

	std::printf("a blocking call waits for the frame in flight, then keeps frames out\n");
	CHECK(g.try_enter_frame()); // a frame is in flight
	std::atomic<bool> in_call{false};
	std::thread worker([&] {
		g.begin_blocking_call();
		in_call = true;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		g.end_blocking_call();
		in_call = false;
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	CHECK(!in_call);          // the frame is still in flight
	CHECK(g.blocked());       // pending: new frames are refused already
	CHECK(!g.try_enter_frame());
	g.leave_frame();          // the frame ends
	for (int i = 0; i < 100 && !in_call; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	CHECK(in_call);
	CHECK(!g.try_enter_frame());
	worker.join();
	CHECK(!g.blocked());
	CHECK(g.try_enter_frame());
	g.leave_frame();

	std::printf("a frame loop hammering the gate cannot starve the blocking call\n");
	std::atomic<bool> stop{false}, got{false};
	std::thread loop([&] {
		while (!stop) {
			if (g.try_enter_frame()) {
				std::this_thread::sleep_for(std::chrono::microseconds(200));
				g.leave_frame();
			}
		}
	});
	std::thread w2([&] {
		g.begin_blocking_call();
		got = true;
		g.end_blocking_call();
	});
	w2.join();
	stop = true;
	loop.join();
	CHECK(got);
	return CHECK_DONE();
}
