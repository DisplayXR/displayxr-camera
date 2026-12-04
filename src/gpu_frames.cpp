// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  GPU-buffer frame rules, see gpu_frames.h.
 */

#include "gpu_frames.h"

#include <algorithm>
#include <cmath>

namespace dxrcam {

// ---------------------------------------------------------------------------
// TransportPolicy
// ---------------------------------------------------------------------------

const char *
TransportPolicy::blocker(const TransportEnv &env)
{
	if (!env.runtime_v9) {
		return "the runtime is older than spec v9";
	}
	if (!env.camera_offers) {
		return "the camera does not list GPU-buffer delivery";
	}
	if (!env.raw_output) {
		return "GPU buffers are offered for RAW streams only and this stream is not one";
	}
	if (!env.app_can_import) {
		return "this GPU cannot import hardware buffers";
	}
	if (!env.app_enabled) {
		return "switched off in the app (debug.dxrcam.gpu_frames=0)";
	}
	if (env.cpu_frames_needed) {
		return "Video mode needs CPU frames (recording, stage 1)";
	}
	return nullptr;
}

TransportPolicy::Decision
TransportPolicy::at_create(const TransportEnv &env, double now) const
{
	Decision d;
	if (disabled_) {
		d.why = "GPU buffers failed in the app earlier this run";
		return d;
	}
	if (const char *b = blocker(env)) {
		d.why = b;
		return d;
	}
	if (now < backoff_until_) {
		d.why = "backing off after a GPU-buffer fallback or loss";
		return d;
	}
	d.gpu = true;
	d.why = "the camera offers GPU buffers for this RAW stream";
	return d;
}

void
TransportPolicy::back_off(double now)
{
	backoff_until_ = now + backoff_s_;
	backoff_s_ = std::min(kRetryMaxS, backoff_s_ * 2.0);
}

void
TransportPolicy::started(bool asked_gpu, bool granted_gpu, uint32_t fallback_reason, double now)
{
	(void)fallback_reason;
	last_switch_ = now;
	leave_ = false;
	gpu_since_ = granted_gpu ? now : -1;
	if (asked_gpu && !granted_gpu) {
		// The runtime said no at start: shared memory, no proactive re-ask; the
		// next natural create asks again, after the back-off.
		refused_ = true;
		back_off(now);
	} else if (asked_gpu) {
		refused_ = false;
	}
}

void
TransportPolicy::lost(double now)
{
	if (gpu_since_ >= 0 && now - gpu_since_ >= kHealthyS) {
		backoff_s_ = kRetryS; // it ran fine for a while: a fresh start
	}
	gpu_since_ = -1;
	back_off(now);
}

void
TransportPolicy::unusable(double now, bool permanent)
{
	gpu_since_ = -1;
	leave_ = true;
	if (permanent) {
		disabled_ = true;
	}
	back_off(now);
}

bool
TransportPolicy::should_switch(const TransportEnv &env, bool running_gpu, double now, const char **why) const
{
	const char *b = disabled_ ? "GPU buffers failed in the app earlier this run" : blocker(env);
	if (running_gpu) {
		// Leaving the GPU is never rate-limited: it is what the app needs now.
		if (b == nullptr && leave_) {
			b = "the app cannot use this stream's GPU buffers";
		}
		if (b != nullptr) {
			if (why != nullptr) {
				*why = b;
			}
			return true;
		}
		return false;
	}
	if (b != nullptr || refused_ || now < backoff_until_ || now - last_switch_ < kMinSwitchS) {
		return false;
	}
	if (why != nullptr) {
		*why = "the camera offers GPU buffers again";
	}
	return true;
}

const char *
fallback_reason_name(uint32_t reason)
{
	switch (reason) {
	case 0: return "NONE";
	case 1: return "DISABLED";
	case 2: return "SOURCE";
	case 3: return "OUTPUT";
	case 4: return "BUDGET";
	case 5: return "OTHER_CLIENT";
	case 6: return "CPU_CONSUMER";
	default: return "UNKNOWN";
	}
}

// ---------------------------------------------------------------------------
// HeldFrames
// ---------------------------------------------------------------------------

void
HeldFrames::reset(uint32_t max_held)
{
	held_.clear();
	max_ = max_held;
	blocked_ = false;
	empty_refusals_ = 0;
	not_ready_ = 0;
}

void
HeldFrames::acquired(uint64_t frame_index)
{
	held_.push_back(frame_index);
	empty_refusals_ = 0;
}

bool
HeldFrames::released(uint64_t frame_index)
{
	auto it = std::find(held_.begin(), held_.end(), frame_index);
	if (it == held_.end()) {
		return false;
	}
	held_.erase(it);
	blocked_ = false; // a slot is free: the next acquire may succeed
	return true;
}

// ---------------------------------------------------------------------------
// ReleaseScheduler
// ---------------------------------------------------------------------------

ReleaseScheduler::ReleaseScheduler(DupFn dup, CloseFn close, std::function<void()> on_ready)
    : dup_(std::move(dup)), close_(std::move(close)), on_ready_(std::move(on_ready))
{}

ReleaseScheduler::~ReleaseScheduler()
{
	clear();
}

void
ReleaseScheduler::ready_locked(const Item &it, int fd, bool *signal)
{
	ReleaseAction a;
	a.stream_generation = it.gen;
	a.frame_index = it.index;
	a.fd = fd;
	ready_.push_back(a);
	*signal = true;
}

void
ReleaseScheduler::retire(uint64_t stream_generation, uint64_t frame_index, uint64_t last_use_seq)
{
	bool signal = false;
	std::function<void()> wake;
	{
		std::lock_guard<std::mutex> lk(m_);
		wake = on_ready_;
		const Item it = {stream_generation, frame_index, last_use_seq};
		if (last_use_seq == 0 || last_use_seq <= completed_) {
			ready_locked(it, -1, &signal);
		} else if (fence_fd_ >= 0 && fence_seq_ >= last_use_seq) {
			const int fd = dup_(fence_fd_);
			if (fd >= 0) {
				ready_locked(it, fd, &signal);
			} else {
				waiting_.push_back(it); // no fd to give: wait for the completion instead
			}
		} else {
			waiting_.push_back(it);
		}
	}
	if (signal && wake) {
		wake();
	}
}

void
ReleaseScheduler::submitted(uint64_t seq, int fd)
{
	bool signal = false;
	std::function<void()> wake;
	{
		std::lock_guard<std::mutex> lk(m_);
		wake = on_ready_;
		if (fd >= 0) {
			if (fence_fd_ >= 0) {
				close_(fence_fd_);
			}
			fence_fd_ = fd;
			fence_seq_ = seq;
		}
		if (fence_fd_ >= 0) {
			for (size_t i = 0; i < waiting_.size();) {
				if (waiting_[i].seq <= fence_seq_) {
					const int d = dup_(fence_fd_);
					if (d >= 0) {
						ready_locked(waiting_[i], d, &signal);
						waiting_.erase(waiting_.begin() + (std::ptrdiff_t)i);
						continue;
					}
				}
				i++;
			}
		}
	}
	if (signal && wake) {
		wake();
	}
}

void
ReleaseScheduler::completed(uint64_t seq)
{
	bool signal = false;
	std::function<void()> wake;
	{
		std::lock_guard<std::mutex> lk(m_);
		wake = on_ready_;
		completed_ = std::max(completed_, seq);
		for (size_t i = 0; i < waiting_.size();) {
			if (waiting_[i].seq <= completed_) {
				ready_locked(waiting_[i], -1, &signal);
				waiting_.erase(waiting_.begin() + (std::ptrdiff_t)i);
				continue;
			}
			i++;
		}
		if (fence_fd_ >= 0 && fence_seq_ <= completed_ && waiting_.empty()) {
			// The kept fence has signalled and nobody waits: let it go.
			close_(fence_fd_);
			fence_fd_ = -1;
		}
	}
	if (signal && wake) {
		wake();
	}
}

std::vector<ReleaseAction>
ReleaseScheduler::take()
{
	std::lock_guard<std::mutex> lk(m_);
	std::vector<ReleaseAction> out;
	out.swap(ready_);
	return out;
}

void
ReleaseScheduler::set_on_ready(std::function<void()> on_ready)
{
	std::lock_guard<std::mutex> lk(m_);
	on_ready_ = std::move(on_ready);
}

size_t
ReleaseScheduler::waiting() const
{
	std::lock_guard<std::mutex> lk(m_);
	return waiting_.size();
}

void
ReleaseScheduler::clear()
{
	std::lock_guard<std::mutex> lk(m_);
	for (const ReleaseAction &a : ready_) {
		if (a.fd >= 0) {
			close_(a.fd);
		}
	}
	ready_.clear();
	waiting_.clear();
	if (fence_fd_ >= 0) {
		close_(fence_fd_);
		fence_fd_ = -1;
	}
	fence_seq_ = 0;
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

EyeBufferMap
eye_buffer_map(int32_t rx, int32_t ry, int32_t rw, int32_t rh, uint32_t rotation_cw, uint32_t buf_w, uint32_t buf_h)
{
	EyeBufferMap m;
	if (rw <= 0 || rh <= 0 || rx < 0 || ry < 0 || buf_w == 0 || buf_h == 0 || (int64_t)rx + rw > (int64_t)buf_w ||
	    (int64_t)ry + rh > (int64_t)buf_h) {
		return m;
	}
	// Published (x, y) in 0..1 -> crop (cu, cv) in 0..1, inverting a clockwise
	// turn of the crop (edge coordinates, so the map is exact at pixel edges):
	//   0: (x, y)   90: (y, 1 - x)   180: (1 - x, 1 - y)   270: (1 - y, x)
	float c[6]; // cu = c0 x + c1 y + c2, cv = c3 x + c4 y + c5
	switch (rotation_cw) {
	case 0: c[0] = 1, c[1] = 0, c[2] = 0, c[3] = 0, c[4] = 1, c[5] = 0; break;
	case 90: c[0] = 0, c[1] = 1, c[2] = 0, c[3] = -1, c[4] = 0, c[5] = 1; break;
	case 180: c[0] = -1, c[1] = 0, c[2] = 1, c[3] = 0, c[4] = -1, c[5] = 1; break;
	case 270: c[0] = 0, c[1] = -1, c[2] = 1, c[3] = 1, c[4] = 0, c[5] = 0; break;
	default: return m;
	}
	// Crop -> buffer UV: u = (rx + cu * rw) / W, v = (ry + cv * rh) / H.
	const float sx = (float)rw / (float)buf_w, sy = (float)rh / (float)buf_h;
	const float ox = (float)rx / (float)buf_w, oy = (float)ry / (float)buf_h;
	m.a[0] = c[0] * sx;
	m.a[1] = c[1] * sx;
	m.a[2] = c[2] * sx + ox;
	m.a[3] = c[3] * sy;
	m.a[4] = c[4] * sy;
	m.a[5] = c[5] * sy + oy;
	const bool turned = rotation_cw == 90 || rotation_cw == 270;
	m.eye_w = (uint32_t)(turned ? rh : rw);
	m.eye_h = (uint32_t)(turned ? rw : rh);
	// Clamp box: half a texel where the crop meets the buffer edge (the sampler
	// clamps there), one luma texel inside the buffer (half a chroma texel).
	const float in_l = rx == 0 ? 0.5f : 1.0f, in_t = ry == 0 ? 0.5f : 1.0f;
	const float in_r = rx + rw == (int32_t)buf_w ? 0.5f : 1.0f, in_b = ry + rh == (int32_t)buf_h ? 0.5f : 1.0f;
	m.lo[0] = ((float)rx + in_l) / (float)buf_w;
	m.lo[1] = ((float)ry + in_t) / (float)buf_h;
	m.hi[0] = ((float)(rx + rw) - in_r) / (float)buf_w;
	m.hi[1] = ((float)(ry + rh) - in_b) / (float)buf_h;
	m.valid = true;
	return m;
}

void
eye_buffer_apply(const EyeBufferMap &m, float x, float y, float *u, float *v)
{
	*u = m.a[0] * x + m.a[1] * y + m.a[2];
	*v = m.a[3] * x + m.a[4] * y + m.a[5];
}

bool
gpu_frame_geometry_ok(const EyeBufferMap eyes[2],
                      uint32_t extent_w,
                      uint32_t extent_h,
                      uint32_t mode_eye_w,
                      uint32_t mode_eye_h,
                      std::string *why)
{
	auto fail = [&](const char *s) {
		if (why != nullptr) {
			*why = s;
		}
		return false;
	};
	if (!eyes[0].valid || !eyes[1].valid) {
		return fail("an eye's rectangle is outside its buffer, empty, or turned by an angle not in 0/90/180/270");
	}
	if (eyes[0].eye_w != eyes[1].eye_w || eyes[0].eye_h != eyes[1].eye_h) {
		return fail("the two eyes publish different sizes");
	}
	if (extent_w != 2 * eyes[0].eye_w || extent_h != eyes[0].eye_h) {
		return fail("the frame's extent is not 2w x h of its eyes");
	}
	if (mode_eye_w == 0 || mode_eye_h == 0 || eyes[0].eye_w < mode_eye_w || eyes[0].eye_h < mode_eye_h) {
		return fail("the eye is smaller than the stream's mode");
	}
	// Same aspect: w / W == h / H within one pixel of rounding at the larger size.
	const double s = (double)eyes[0].eye_w / mode_eye_w;
	if (std::fabs(s * mode_eye_h - eyes[0].eye_h) > 1.0 + 1e-9) {
		return fail("the eye does not have the stream mode's aspect");
	}
	return true;
}

// ---------------------------------------------------------------------------
// Colour
// ---------------------------------------------------------------------------

YcbcrChoice
choose_ycbcr(uint32_t xr_model, uint32_t xr_range, uint32_t suggested_model, uint32_t suggested_range)
{
	YcbcrChoice c;
	c.model = suggested_model;
	c.range = suggested_range;
	switch (xr_model) {
	case 1: c.model = kVkModel601, c.stated = true; break;
	case 2: c.model = kVkModel709, c.stated = true; break;
	case 3: c.model = kVkModel2020, c.stated = true; break;
	default: break; // UNKNOWN (or a value this app does not know): the suggestion
	}
	switch (xr_range) {
	case 1: c.range = kVkRangeFull, c.stated = true; break;
	case 2: c.range = kVkRangeNarrow, c.stated = true; break;
	default: break;
	}
	return c;
}

void
luma_weights(uint32_t vk_model, float out[3])
{
	switch (vk_model) {
	case kVkModel709: out[0] = 0.2126f, out[1] = 0.7152f, out[2] = 0.0722f; break;
	case kVkModel2020: out[0] = 0.2627f, out[1] = 0.6780f, out[2] = 0.0593f; break;
	default: out[0] = 0.299f, out[1] = 0.587f, out[2] = 0.114f; break; // BT.601 (and identity: G carries Y)
	}
}

// ---------------------------------------------------------------------------
// Focus window
// ---------------------------------------------------------------------------

FocusWindow
focus_window(float sx, float sy, uint32_t ew, uint32_t eh)
{
	FocusWindow w;
	if (ew < 32 || eh < 2) {
		return w;
	}
	const int half = (int)(ew / 16);
	const int x0 = (int)sx - half, y0 = (int)sy - half;
	const int xa = std::max(x0, 0), xb = std::min(x0 + 2 * half, (int)ew - 1);
	const int ya = std::max(y0, 0), yb = std::min(y0 + 2 * half, (int)eh - 1);
	if (xb <= xa || yb <= ya) {
		return w;
	}
	w.x0 = xa;
	w.y0 = ya;
	w.w = xb - xa;
	w.h = yb - ya;
	w.valid = true;
	return w;
}

bool
KeepBeforeClose::may_close(uint64_t serial, double now)
{
	if (serial == 0) {
		return true;
	}
	if (serial != asked_) {
		asked_ = serial;
		since_ = now;
		answered_ = ok_ = false;
		return false;
	}
	if (answered_) {
		return true;
	}
	if (now - since_ >= kMaxWaitS) {
		answered_ = true; // the render thread did not answer: close without a copy
		ok_ = false;
		timeouts_++;
		return true;
	}
	return false;
}

void
KeepBeforeClose::kept(uint64_t serial, bool ok)
{
	if (serial == 0 || serial != asked_ || answered_) {
		return;
	}
	answered_ = true;
	ok_ = ok;
}

PendingRecord::Step
PendingRecord::step(bool have_frame, bool frame_gpu, bool video_mode, double now)
{
	if (!pending_) {
		return Step::None;
	}
	if (!video_mode) {
		pending_ = false;
		return Step::Cancel;
	}
	if (have_frame && !frame_gpu) {
		pending_ = false;
		return Step::Start;
	}
	if (now - since_ >= kMaxWaitS) {
		pending_ = false;
		return Step::GiveUp;
	}
	return Step::Wait;
}

} // namespace dxrcam
