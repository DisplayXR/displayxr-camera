// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// GPU-buffer frame delivery (XR_DXR_stereo_camera spec v9, §5.10), the app's
// rules: transport choice + flap limit, held-frame accounting, release only
// after the GPU is done (fds owned exactly once), the eye geometry, the colour
// choice and the focus window. Each block names the rule it pins.
#include "check.h"

#include "depth_math.h"
#include "gpu_frames.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

using namespace dxrcam;

namespace {

TransportEnv
all_ok()
{
	TransportEnv e;
	e.runtime_v9 = e.camera_offers = e.raw_output = e.app_can_import = e.app_enabled = true;
	e.cpu_frames_needed = false;
	return e;
}

void
test_transport_ask()
{
	TransportPolicy p;
	// Ask exactly when every condition holds.
	CHECK(p.at_create(all_ok(), 0).gpu);
	TransportEnv e = all_ok();
	e.runtime_v9 = false;
	CHECK(!p.at_create(e, 0).gpu);
	e = all_ok();
	e.camera_offers = false; // discovery is per camera, never by version
	CHECK(!p.at_create(e, 0).gpu);
	e = all_ok();
	e.raw_output = false;
	CHECK(!p.at_create(e, 0).gpu);
	e = all_ok();
	e.app_can_import = false;
	CHECK(!p.at_create(e, 0).gpu);
	e = all_ok();
	e.app_enabled = false;
	CHECK(!p.at_create(e, 0).gpu);
	e = all_ok();
	e.cpu_frames_needed = true; // recording: shared memory (stage 1)
	CHECK(!p.at_create(e, 0).gpu);
}

void
test_transport_start_fallback()
{
	// A start that fell back: shared memory, the back-off, and NO proactive re-ask.
	TransportPolicy p;
	const TransportEnv e = all_ok();
	p.started(true, false, 4 /* BUDGET */, 10.0);
	CHECK(!p.at_create(e, 14.9).gpu);
	CHECK(p.at_create(e, 15.0).gpu); // a natural create (camera switch, resume) asks again
	const char *why = nullptr;
	CHECK(!p.should_switch(e, false, 100.0, &why)); // never re-created just to ask
	// Granted on the next create: the latch clears.
	p.started(true, true, 0, 200.0);
	CHECK(!p.should_switch(e, true, 201.0, &why));
}

void
test_transport_lost_backoff()
{
	// TRANSPORT_LOST: shared memory, back-off 5 s doubling to 60 s, reset after 30 s healthy.
	TransportPolicy p;
	const TransportEnv e = all_ok();
	p.started(true, true, 0, 0.0);
	p.lost(1.0);
	CHECK(!p.at_create(e, 5.9).gpu);
	CHECK(p.at_create(e, 6.0).gpu);
	p.started(true, true, 0, 6.0);
	p.lost(7.0); // again soon: 10 s
	CHECK(!p.at_create(e, 16.9).gpu);
	CHECK(p.at_create(e, 17.0).gpu);
	for (int i = 0; i < 6; i++) {
		p.started(true, true, 0, 1000.0 * (i + 1));
		p.lost(1000.0 * (i + 1) + 1);
	}
	CHECK_NEAR(p.backoff_left(6001.0), 60.0, 1e-9); // capped
	// 30 s of healthy GPU delivery: the next loss starts over at 5 s.
	p.started(true, true, 0, 9000.0);
	p.lost(9031.0);
	CHECK_NEAR(p.backoff_left(9031.0), 5.0, 1e-9);
	// After the back-off a running shared-memory stream may move back (once).
	const char *why = nullptr;
	p.started(false, false, 0, 9031.5); // the reopen on shared memory
	CHECK(!p.should_switch(e, false, 9035.9, &why));
	CHECK(p.should_switch(e, false, 9036.5, &why));
}

void
test_transport_leave_gpu_now()
{
	// Leaving the GPU is never delayed: the moment CPU frames are needed.
	TransportPolicy p;
	TransportEnv e = all_ok();
	p.started(true, true, 0, 50.0);
	const char *why = nullptr;
	CHECK(!p.should_switch(e, true, 50.1, &why));
	e.cpu_frames_needed = true;
	CHECK(p.should_switch(e, true, 50.1, &why));
	e = all_ok();
	e.camera_offers = false;
	CHECK(p.should_switch(e, true, 50.1, &why));
}

void
test_transport_flap_limit()
{
	// The user toggles Photo / Video every second for a minute: the stream
	// moves TO the GPU at most once per kMinSwitchS.
	TransportPolicy p;
	TransportEnv e = all_ok();
	bool gpu = false;
	p.started(false, false, 0, 0.0);
	int to_gpu = 0, to_shm = 0;
	for (int s = 1; s <= 600; s++) {
		const double t = s * 0.1;
		e.cpu_frames_needed = ((int)t % 2) == 1;
		const char *why = nullptr;
		if (p.should_switch(e, gpu, t, &why)) {
			const TransportPolicy::Decision d = p.at_create(e, t);
			gpu ? to_shm++ : to_gpu++;
			p.started(d.gpu, d.gpu, 0, t);
			gpu = d.gpu;
		}
	}
	CHECK(to_gpu >= 1);
	CHECK(to_gpu <= (int)(60.0 / TransportPolicy::kMinSwitchS) + 1);
	CHECK(to_shm <= to_gpu); // every move away follows a move to it
}

void
test_transport_unusable()
{
	TransportPolicy p;
	TransportEnv e = all_ok();
	p.started(true, true, 0, 0.0);
	p.unusable(1.0, true); // import failed: never again this run
	CHECK(!p.at_create(e, 1000.0).gpu);
	CHECK(p.disabled());
	const char *why = nullptr;
	CHECK(p.should_switch(e, true, 1.0, &why));
	CHECK(!p.should_switch(e, false, 1000.0, &why));
	TransportPolicy q;
	q.started(true, true, 0, 0.0);
	q.unusable(1.0, false); // this stream's frames cannot be shown: leave it, back off, ask again later
	CHECK(q.should_switch(e, true, 1.0, &why)); // the running GPU stream goes at once
	q.started(false, false, 0, 1.5);           // re-created on shared memory
	CHECK(!q.should_switch(e, false, 3.0, &why));
	CHECK(!q.at_create(e, 5.9).gpu);
	CHECK(q.at_create(e, 6.1).gpu);
}

void
test_held_frames()
{
	HeldFrames h;
	h.reset(2);
	CHECK(h.may_acquire());
	h.acquired(10);
	CHECK(h.may_acquire());
	h.acquired(11);
	CHECK(!h.may_acquire()); // never more than maxHeldFrames
	CHECK(h.held() == 2);
	CHECK(!h.released(99)); // never held
	CHECK(h.released(10));
	CHECK(!h.released(10)); // twice
	CHECK(h.may_acquire());
	// LIMIT_REACHED with a free slot by our count: blocked until a release (no spinning).
	h.limit_reached();
	CHECK(!h.may_acquire());
	CHECK(h.limit_refusals() == 1);
	CHECK(h.released(11));
	CHECK(h.may_acquire());
	// ... or until the next published frame: the runtime counts a frame released
	// behind a release fence as held until the fence signals (the device deadlock:
	// one frame on screen + one behind a fence, refused, nothing ever released).
	h.acquired(12);
	h.limit_reached();
	CHECK(!h.may_acquire());
	h.frame_published();
	CHECK(h.may_acquire());
	CHECK(!h.stuck());
	// At maxHeldFrames by our own count a published frame changes nothing.
	h.acquired(13);
	CHECK(!h.may_acquire());
	h.frame_published();
	CHECK(!h.may_acquire());
	CHECK(h.released(13));
	// Refused with nothing held: stuck only after kStuckRefusals refusals in a row,
	// each after a published frame; an acquire in between starts the count again.
	CHECK(h.released(12));
	for (uint32_t i = 0; i + 1 < HeldFrames::kStuckRefusals; i++) {
		h.limit_reached();
		CHECK(!h.stuck());
		h.frame_published();
	}
	h.acquired(14);
	CHECK(h.released(14));
	h.limit_reached();
	CHECK(!h.stuck());
	for (uint32_t i = 1; i < HeldFrames::kStuckRefusals; i++) {
		h.frame_published();
		h.limit_reached();
	}
	CHECK(h.stuck());
	// NOT_READY (no new frame, or the runtime's pending-release allowance used):
	// counted, never a block, never a change to what we hold.
	CHECK(h.released(12) == false);
	h.reset(2);
	h.acquired(20);
	const uint64_t refused = h.limit_refusals();
	h.not_ready();
	CHECK(h.may_acquire());
	CHECK(h.held() == 1);
	CHECK(h.not_ready_count() == 1);
	CHECK(h.limit_refusals() == refused);
	// The shown frame + the one just acquired: at the limit by our own count, and
	// a release (its fence may still be out) frees the slot at once (spec §5.10.3).
	h.acquired(21);
	CHECK(!h.may_acquire());
	CHECK(h.released(20));
	CHECK(h.may_acquire());
	// Never a timer retry: the worker's wait does not shorten while refused.
	const int idle = h.worker_poll_ms();
	h.limit_reached();
	CHECK(!h.may_acquire());
	CHECK(h.worker_poll_ms() == idle);
	CHECK(idle >= 50);
	// "Stuck" needs about half a second of published frames, not hundreds of
	// timer retries: the bound counts wakes.
	CHECK(HeldFrames::kStuckRefusals <= 60);
	h.acquired(12);
	h.reset(1); // a new stream: the runtime reclaimed the old one's frames
	CHECK(h.held() == 0 && h.may_acquire());
	h.acquired(1);
	CHECK(!h.may_acquire());
}

// Fake sync_files: dup hands out new numbers, close must see each exactly once.
struct Fds
{
	int next = 100;
	std::set<int> open;
	int double_closes = 0;
	int bad_dups = 0;
	bool fail_dup = false;
	int
	make()
	{
		open.insert(next);
		return next++;
	}
	int
	dup(int fd)
	{
		if (fail_dup) {
			return -1;
		}
		if (!open.count(fd)) {
			bad_dups++;
			return -1;
		}
		return make();
	}
	void
	close(int fd)
	{
		if (!open.erase(fd)) {
			double_closes++;
		}
	}
};

void
test_release_scheduler()
{
	Fds fds;
	int wakes = 0;
	{
		ReleaseScheduler s([&](int fd) { return fds.dup(fd); }, [&](int fd) { fds.close(fd); }, [&] { wakes++; });
		// Never read by the GPU: back at once, no fence.
		s.retire(1, 7, 0);
		auto a = s.take();
		CHECK(a.size() == 1 && a[0].frame_index == 7 && a[0].fd == -1 && a[0].stream_generation == 1);
		CHECK(wakes == 1);

		// Read by submission 1, whose fence is known: back now with a dup of it.
		const int f1 = fds.make();
		s.submitted(1, f1);
		s.retire(1, 8, 1);
		a = s.take();
		CHECK(a.size() == 1 && a[0].fd >= 0 && a[0].fd != f1);
		if (!a.empty()) {
			fds.close(a[0].fd); // the runtime owns it now (here: closes it)
		}

		// Read by submission 2, not submitted yet as far as the scheduler knows: waits.
		s.retire(1, 9, 2);
		CHECK(s.take().empty() && s.waiting() == 1);
		// A fence of an EARLIER submission never releases it.
		const int f1b = fds.make();
		s.submitted(1, f1b);
		CHECK(s.take().empty() && s.waiting() == 1);
		const int f2 = fds.make();
		s.submitted(2, f2);
		a = s.take();
		CHECK(a.size() == 1 && a[0].frame_index == 9 && a[0].fd >= 0);
		if (!a.empty() && a[0].fd >= 0) {
			fds.close(a[0].fd);
		}
		CHECK(!fds.open.count(f1) && !fds.open.count(f1b)); // superseded fences closed

		// No fence exported: the completion of its submission releases it, with -1.
		s.submitted(3, -1);
		s.retire(1, 10, 3);
		CHECK(s.take().empty());
		s.completed(2);
		CHECK(s.take().empty());
		s.completed(3);
		a = s.take();
		CHECK(a.size() == 1 && a[0].frame_index == 10 && a[0].fd == -1);
		CHECK(!fds.open.count(f2)); // the kept fence signalled and nobody waits: closed

		// A dup that fails: the frame waits for the completion instead.
		const int f4 = fds.make();
		s.submitted(4, f4);
		fds.fail_dup = true;
		s.retire(1, 11, 4);
		CHECK(s.take().empty());
		fds.fail_dup = false;
		s.completed(4);
		a = s.take();
		CHECK(a.size() == 1 && a[0].frame_index == 11 && a[0].fd == -1);

		// The kept fence stays while its submission has not completed: a frame
		// retired then still gets a dup of it (no wait for the completion).
		const int f4b = fds.make();
		s.submitted(5, f4b);
		s.completed(4);
		s.retire(1, 14, 5);
		a = s.take();
		CHECK(a.size() == 1 && a[0].frame_index == 14 && a[0].fd >= 0);
		if (!a.empty() && a[0].fd >= 0) {
			fds.close(a[0].fd);
		}

		// Teardown with queued actions and a kept fence: every fd closed once.
		const int f5 = fds.make();
		s.submitted(6, f5);
		s.retire(2, 12, 6);
		s.retire(2, 13, 7); // waiting
		s.clear();
		CHECK(s.take().empty() && s.waiting() == 0);
	}
	CHECK(fds.open.empty());
	CHECK(fds.double_closes == 0);
	CHECK(fds.bad_dups == 0);
}

// Reference: the published eye per spec §5.10.2, by pixel indices.
uint32_t
reference_pixel(const std::vector<uint32_t> &buf,
                uint32_t W,
                int rx,
                int ry,
                int rw,
                int rh,
                uint32_t rot,
                uint32_t xp,
                uint32_t yp)
{
	uint32_t x = 0, y = 0;
	switch (rot) {
	case 0: x = xp, y = yp; break;
	case 90: x = yp, y = (uint32_t)rh - 1 - xp; break;
	case 180: x = (uint32_t)rw - 1 - xp, y = (uint32_t)rh - 1 - yp; break;
	case 270: x = (uint32_t)rw - 1 - yp, y = xp; break;
	}
	return buf[(size_t)(ry + (int)y) * W + (size_t)(rx + (int)x)];
}

void
test_geometry()
{
	const uint32_t W = 40, H = 30;
	std::vector<uint32_t> buf((size_t)W * H);
	for (uint32_t i = 0; i < buf.size(); i++) {
		buf[i] = i;
	}
	struct Crop
	{
		int x, y, w, h;
	} crops[] = {{0, 0, 40, 30}, {4, 3, 24, 18}, {10, 0, 30, 30}, {0, 5, 16, 25}};
	for (const Crop &c : crops) {
		for (uint32_t rot : {0u, 90u, 180u, 270u}) {
			const EyeBufferMap m = eye_buffer_map(c.x, c.y, c.w, c.h, rot, W, H);
			CHECK(m.valid);
			const bool turned = rot == 90 || rot == 270;
			CHECK(m.eye_w == (uint32_t)(turned ? c.h : c.w));
			CHECK(m.eye_h == (uint32_t)(turned ? c.w : c.h));
			int bad = 0, outside = 0;
			for (uint32_t yp = 0; yp < m.eye_h; yp++) {
				for (uint32_t xp = 0; xp < m.eye_w; xp++) {
					// The published pixel centre -> buffer UV must land on the
					// centre of exactly the reference pixel.
					float u, v;
					eye_buffer_apply(m, (xp + 0.5f) / m.eye_w, (yp + 0.5f) / m.eye_h, &u, &v);
					const float bx = u * W, by = v * H;
					const int ix = (int)std::floor(bx), iy = (int)std::floor(by);
					if (std::fabs(bx - ix - 0.5f) > 1e-3f || std::fabs(by - iy - 0.5f) > 1e-3f || ix < 0 ||
					    iy < 0 || ix >= (int)W || iy >= (int)H ||
					    buf[(size_t)iy * W + ix] != reference_pixel(buf, W, c.x, c.y, c.w, c.h, rot, xp, yp)) {
						bad++;
					}
					// The clamp box keeps every interior centre (it only trims the crop's rim).
					if (xp > 0 && yp > 0 && xp + 1 < m.eye_w && yp + 1 < m.eye_h &&
					    (u < m.lo[0] - 1e-6f || u > m.hi[0] + 1e-6f || v < m.lo[1] - 1e-6f || v > m.hi[1] + 1e-6f)) {
						outside++;
					}
				}
			}
			CHECK(bad == 0);
			CHECK(outside == 0);
			// The box never reaches outside the crop.
			CHECK(m.lo[0] * W >= c.x && m.hi[0] * W <= c.x + c.w && m.lo[1] * H >= c.y && m.hi[1] * H <= c.y + c.h);
		}
	}
	// Invalid: outside the buffer, empty, an odd angle.
	CHECK(!eye_buffer_map(30, 0, 20, 10, 0, W, H).valid);
	CHECK(!eye_buffer_map(0, 0, 0, 10, 0, W, H).valid);
	CHECK(!eye_buffer_map(0, 0, 10, 10, 45, W, H).valid);
	CHECK(!eye_buffer_map(-1, 0, 10, 10, 0, W, H).valid);

	// Frame checks: extent, both eyes alike, the mode's aspect (s x larger is fine).
	EyeBufferMap e[2];
	e[0] = eye_buffer_map(0, 0, 1600, 1200, 0, 1600, 1200);
	e[1] = eye_buffer_map(0, 0, 1600, 1200, 0, 1600, 1200);
	std::string why;
	CHECK(gpu_frame_geometry_ok(e, 3200, 1200, 800, 600, &why)); // s = 2
	CHECK(gpu_frame_geometry_ok(e, 3200, 1200, 1600, 1200, &why));
	CHECK(!gpu_frame_geometry_ok(e, 3200, 1199, 1600, 1200, &why)); // extent
	CHECK(!gpu_frame_geometry_ok(e, 3200, 1200, 1600, 900, &why));  // another aspect
	CHECK(!gpu_frame_geometry_ok(e, 3200, 1200, 2000, 1500, &why)); // smaller than the mode
	e[1] = eye_buffer_map(0, 0, 1200, 1600, 90, 1200, 1600); // turned: publishes 1600 x 1200 too
	CHECK(gpu_frame_geometry_ok(e, 3200, 1200, 1600, 1200, &why));
	e[1] = eye_buffer_map(0, 0, 1600, 1100, 0, 1600, 1200);
	CHECK(!gpu_frame_geometry_ok(e, 3200, 1200, 1600, 1200, &why)); // eyes differ
}

void
test_colour()
{
	// The runtime's statement wins over the driver's suggestion; UNKNOWN takes it.
	YcbcrChoice c = choose_ycbcr(1 /* BT601 */, 1 /* FULL */, kVkModel709, kVkRangeNarrow);
	CHECK(c.model == kVkModel601 && c.range == kVkRangeFull && c.stated);
	c = choose_ycbcr(0, 0, kVkModel2020, kVkRangeFull); // nothing stated: no hardcoded default
	CHECK(c.model == kVkModel2020 && c.range == kVkRangeFull && !c.stated);
	c = choose_ycbcr(2 /* BT709 */, 0, kVkModel601, kVkRangeFull);
	CHECK(c.model == kVkModel709 && c.range == kVkRangeFull);
	c = choose_ycbcr(0, 2 /* NARROW */, kVkModel601, kVkRangeFull);
	CHECK(c.model == kVkModel601 && c.range == kVkRangeNarrow);
	c = choose_ycbcr(3, 0, kVkModel601, kVkRangeNarrow);
	CHECK(c.model == kVkModel2020);
	float k[3];
	luma_weights(kVkModel709, k);
	CHECK_NEAR(k[0] + k[1] + k[2], 1.0, 1e-6);
	CHECK_NEAR(k[0], 0.2126, 1e-6);
	luma_weights(kVkModel601, k);
	CHECK_NEAR(k[2], 0.114, 1e-6);
}

void
test_focus_window()
{
	// The window the GPU renders reproduces the CPU path's sharpness exactly:
	// the legacy in-place arithmetic (main.cpp before v9) against focus_window.
	const uint32_t ew = 320, eh = 240, W = 2 * ew;
	std::vector<uint8_t> img((size_t)W * eh);
	uint32_t s = 12345;
	for (auto &p : img) {
		s = s * 1103515245u + 12345u;
		p = (uint8_t)(s >> 16);
	}
	const float pts[][2] = {{160, 120}, {0, 0}, {5, 3}, {319, 239}, {300, 10}, {-20, 50}, {20, 260}, {150.7f, 99.2f}};
	for (const auto &pt : pts) {
		for (uint32_t k = 0; k < 2; k++) {
			const int half = (int)(ew / 16);
			const int x0 = (int)pt[0] - half + (int)(k * ew), y0 = (int)pt[1] - half;
			const int xa = std::max(x0, (int)(k * ew));
			const int xb = std::min(x0 + 2 * half, (int)((k + 1) * ew) - 1);
			float m_old = 0, m_new = 0;
			const float e_old = gradient_energy(img.data(), W, W, eh, xa, y0, xb - xa, 2 * half, &m_old);
			const FocusWindow fw = focus_window(pt[0], pt[1], ew, eh);
			float e_new = 0;
			if (fw.valid) {
				e_new = gradient_energy(img.data(), W, W, eh, fw.x0 + (int)(k * ew), fw.y0, fw.w, fw.h, &m_new);
				// ... and the same pixels read out as a (w + 1) x (h + 1) window,
				// which is what the GPU pass renders.
				std::vector<uint8_t> win((size_t)(fw.w + 1) * (fw.h + 1));
				for (int y = 0; y <= fw.h; y++) {
					for (int x = 0; x <= fw.w; x++) {
						win[(size_t)y * (fw.w + 1) + x] = img[(size_t)(fw.y0 + y) * W + fw.x0 + (int)(k * ew) + x];
					}
				}
				float m_win = 0;
				const float e_win = gradient_energy(win.data(), (uint32_t)fw.w + 1, (uint32_t)fw.w + 1,
				                                    (uint32_t)fw.h + 1, 0, 0, fw.w, fw.h, &m_win);
				CHECK_NEAR(e_win, e_new, 1e-3);
				CHECK_NEAR(m_win, m_new, 1e-3);
			}
			CHECK_NEAR(e_new, e_old, 1e-3);
			CHECK_NEAR(m_new, m_old, 1e-3);
		}
	}
}

} // namespace

void
test_keep_before_close()
{
	KeepBeforeClose k;
	CHECK(k.may_close(0, 1.0));       // nothing shown (no GPU stream): close at once
	CHECK(k.asked() == 0);
	CHECK(!k.may_close(7, 10.0));     // the first ask: wait for the copy
	CHECK(k.asked() == 7);
	CHECK(k.wait_left(10.0) > 0.1);
	CHECK(!k.may_close(7, 10.05));    // still waiting (woken by something else)
	k.kept(6, true);                  // another stream's answer: ignored
	CHECK(!k.may_close(7, 10.06));
	k.kept(7, true);
	CHECK(k.asked() == 0);            // asked once: the render thread copies once
	CHECK(k.may_close(7, 10.07));
	CHECK(k.have_copy(7));
	CHECK(!k.have_copy(8));
	CHECK(k.timeouts() == 0);
	// The render thread does not answer (not drawing): close after kMaxWaitS.
	CHECK(!k.may_close(8, 20.0));
	CHECK(!k.have_copy(7));           // a new ask forgets the old copy
	CHECK(!k.may_close(8, 20.0 + KeepBeforeClose::kMaxWaitS * 0.9));
	CHECK(k.may_close(8, 20.0 + KeepBeforeClose::kMaxWaitS + 1e-3));
	CHECK(!k.have_copy(8));
	CHECK(k.timeouts() == 1);
	CHECK(KeepBeforeClose::kMaxWaitS <= 0.25); // a few frames, never a visible stall of the switch
	k.kept(8, true);                  // too late: the stream is gone
	CHECK(!k.have_copy(8));
	// A copy that cannot be made: close at once, no held picture.
	CHECK(!k.may_close(9, 30.0));
	k.kept(9, false);
	CHECK(k.may_close(9, 30.0));
	CHECK(!k.have_copy(9));
}

void
test_pending_record()
{
	using S = PendingRecord::Step;
	PendingRecord p;
	CHECK(p.step(true, false, true, 0.0) == S::None);
	// Pressed while the stream is moving off GPU buffers: kept, started by the first CPU frame.
	p.press(1.0);
	CHECK(p.pending());
	CHECK(p.step(false, false, true, 1.1) == S::Wait); // no frame (the stream is closed)
	CHECK(p.step(true, true, true, 1.2) == S::Wait);   // still a GPU frame
	CHECK(p.step(true, false, true, 1.5) == S::Start);
	CHECK(!p.pending());
	CHECK(p.step(true, false, true, 1.6) == S::None);  // once
	// Leaving Video mode drops it.
	p.press(2.0);
	CHECK(p.step(true, true, false, 2.1) == S::Cancel);
	CHECK(!p.pending());
	// The stream does not come back: fail after kMaxWaitS, not before.
	p.press(3.0);
	CHECK(p.step(false, false, true, 3.0 + PendingRecord::kMaxWaitS * 0.9) == S::Wait);
	CHECK(p.step(false, false, true, 3.0 + PendingRecord::kMaxWaitS + 1e-3) == S::GiveUp);
	CHECK(!p.pending());
	CHECK(PendingRecord::kMaxWaitS >= 2.0); // longer than a stream reopen
	p.press(9.0);
	p.cancel();
	CHECK(p.step(true, false, true, 9.1) == S::None);
}

int
main()
{
	test_transport_ask();
	test_transport_start_fallback();
	test_transport_lost_backoff();
	test_transport_leave_gpu_now();
	test_transport_flap_limit();
	test_transport_unusable();
	test_held_frames();
	test_keep_before_close();
	test_pending_record();
	test_release_scheduler();
	test_geometry();
	test_colour();
	test_focus_window();
	return CHECK_DONE();
}
