// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// ConnectionGate: a blocking call waits for the frame in flight, keeps new
// frames out, and cannot be starved by a busy frame loop.
#include "check.h"
#include "connection_gate.h"

#include <atomic>
#include <string>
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

	using ms = std::chrono::milliseconds;
	const auto elapsed_ms = [](ConnectionGate::clock::time_point t0) {
		return (long long)std::chrono::duration_cast<ms>(ConnectionGate::clock::now() - t0).count();
	};

	std::printf("a short call (a calibration re-read) is waited out: no pause, no prompt wording\n");
	{
		std::atomic<bool> in{false};
		std::thread w([&] {
			g.begin_blocking_call("xrGetStereoCameraCalibrationDXR (RAW)", false);
			in = true;
			std::this_thread::sleep_for(ms(15)); // an IPC round trip
			g.end_blocking_call();
		});
		while (!in) {
			std::this_thread::yield();
		}
		const ConnectionGate::Holder h = g.holder();
		CHECK(h.active);
		CHECK(!h.may_prompt);
		CHECK(std::string(h.what) == "xrGetStereoCameraCalibrationDXR (RAW)");
		CHECK(frame_pause_message(h) ==
		      "frame loop paused: a camera call holds the runtime connection (xrGetStereoCameraCalibrationDXR (RAW))");
		const auto t0 = ConnectionGate::clock::now();
		CHECK(g.enter_frame(ms(100), ms(20))); // entered once the call returned, well inside the grace
		CHECK(elapsed_ms(t0) < 100);
		g.leave_frame();
		w.join();
		CHECK(!g.holder().active);
	}

	std::printf("a long call (the consent dialog) is a pause: false after the grace, then per poll\n");
	{
		std::atomic<bool> in{false}, release{false};
		std::thread w([&] {
			g.begin_blocking_call("xrStartStereoCameraStreamDXR", true);
			in = true;
			while (!release) {
				std::this_thread::sleep_for(ms(1));
			}
			g.end_blocking_call();
		});
		while (!in) {
			std::this_thread::yield();
		}
		const ConnectionGate::Holder h = g.holder();
		CHECK(h.may_prompt);
		CHECK(frame_pause_message(h) ==
		      "frame loop paused: the camera is waiting for the runtime's consent dialog (xrStartStereoCameraStreamDXR)");
		auto t0 = ConnectionGate::clock::now();
		CHECK(!g.enter_frame(ms(100), ms(20))); // waited out the grace
		const long long first = elapsed_ms(t0);
		CHECK(first >= 80 && first < 400);
		t0 = ConnectionGate::clock::now();
		CHECK(!g.enter_frame(ms(100), ms(20))); // already a pause: one poll, not another grace
		const long long second = elapsed_ms(t0);
		CHECK(second >= 15 && second < 80);
		release = true;
		w.join();
		CHECK(g.enter_frame(ms(100), ms(20))); // the call returned: frames go on at once
		g.leave_frame();
	}
	return CHECK_DONE();
}
