// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The pure rules of GPU-buffer frame delivery (XR_DXR_stereo_camera
 *         spec v9, §5.10) on the app side: which transport to ask for, how many
 *         frames the app holds, when a held frame may go back to the runtime
 *         and with which release fence, how a buffer eye maps to the published
 *         eye, and which Y'CbCr conversion samples it. No OpenXR, Vulkan or
 *         Android calls here: camera_stream.cpp and gpu_pair_source.cpp do
 *         those; the host tests (tests/test_gpu_frames.cpp) pin these rules.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace dxrcam {

// ---------------------------------------------------------------------------
// Transport choice: shared memory (every runtime) or GPU buffers (spec v9).
// ---------------------------------------------------------------------------

//! What the transport decision depends on, read when a stream is created and
//! re-read while it runs.
struct TransportEnv
{
	bool runtime_v9 = false;       //!< extension spec >= 9 and xrReleaseStereoCameraFrameDXR resolved
	bool camera_offers = false;    //!< AHARDWAREBUFFER bit in this camera's supportedTransports
	bool raw_output = false;       //!< the stream is RAW and RAW is in the camera's supportedOutputs
	bool app_can_import = false;   //!< the app's GPU imports hardware buffers (AHB + Y'CbCr conversion)
	bool app_enabled = true;       //!< not switched off in the app (debug.dxrcam.gpu_frames=0)
	bool cpu_frames_needed = false; //!< the app needs CPU frames now (Video mode: recording, stage 1)
};

/*!
 * When to ask for GPU buffers, and when a running stream is re-created to change
 * transport. Rules (spec §5.10.1, §5.10.6, decision 5):
 *  - ask only when the runtime knows v9, the camera lists the transport for a
 *    RAW stream, the app can import, nothing needs CPU frames, and no back-off runs;
 *  - a start that falls back, a TRANSPORT_LOST, or an app-side failure (import,
 *    too few held frames) puts the stream on shared memory; the GPU is asked
 *    again no sooner than the back-off (5 s, doubling per loss up to 60 s, reset
 *    after 30 s of healthy GPU delivery);
 *  - after a start fallback no stream is re-created just to ask again: the next
 *    natural create (another camera, a resume) asks;
 *  - a running GPU stream is re-created on shared memory at once when CPU frames
 *    become needed; a running shared-memory stream moves to the GPU at most
 *    once per kMinSwitchS (never flapping faster than that);
 *  - an app-side failure that will not go away (import) stops asking for the run.
 */
class TransportPolicy
{
public:
	static constexpr double kRetryS = 5.0;     //!< first back-off after a loss / fallback
	static constexpr double kRetryMaxS = 60.0; //!< back-off cap
	static constexpr double kHealthyS = 30.0;  //!< GPU delivery this long without a loss resets the back-off
	static constexpr double kMinSwitchS = 5.0; //!< a stream moves TO the GPU at most this often

	struct Decision
	{
		bool gpu = false;
		const char *why = ""; //!< one line for the log (a static string)
	};

	//! The transport to ask for at create.
	Decision
	at_create(const TransportEnv &env, double now) const;

	//! The stream started: what it asked for and what it got.
	//! @p fallback_reason: XrStereoCameraHardwareBufferFallbackDXR.
	void
	started(bool asked_gpu, bool granted_gpu, uint32_t fallback_reason, double now);

	//! A GPU stream ended with TRANSPORT_LOST (or its release fence timed out, which ends it so).
	void
	lost(double now);

	//! The app cannot use a granted stream: it is re-created on shared memory (should_switch).
	//! @p permanent: never ask again this run (import failed).
	void
	unusable(double now, bool permanent);

	//! The running stream: re-create it now to change transport? @p why on true.
	bool
	should_switch(const TransportEnv &env, bool running_gpu, double now, const char **why) const;

	//! The back-off currently in force, s (0 = none). For the log.
	double
	backoff_left(double now) const
	{
		return now < backoff_until_ ? backoff_until_ - now : 0.0;
	}

	bool
	disabled() const
	{
		return disabled_;
	}

private:
	//! Everything but the back-off and the refusal latch: may this stream be a GPU stream?
	static const char *
	blocker(const TransportEnv &env);
	void
	back_off(double now);

	double backoff_until_ = -1e18;
	double backoff_s_ = kRetryS;
	double last_switch_ = -1e18;
	double gpu_since_ = -1;     //!< start of the current GPU stream (healthy-time reset), -1 = none
	bool refused_ = false;      //!< the last GPU request fell back at start: no proactive re-ask
	bool leave_ = false;        //!< unusable(): the running GPU stream must go (until the next start)
	bool disabled_ = false;     //!< a permanent app-side failure
};

//! The log name of an XrStereoCameraHardwareBufferFallbackDXR value.
const char *
fallback_reason_name(uint32_t reason);

// ---------------------------------------------------------------------------
// Held frames (spec §5.10.3 "How many").
// ---------------------------------------------------------------------------

/*!
 * The frames this stream holds (acquired, not yet released), against the
 * granted maxHeldFrames. The worker acquires only while may_acquire(); a
 * LIMIT_REACHED from the runtime blocks acquiring until a release or the next
 * published frame. One per stream: reset() at every start.
 *
 * Spec v9 §5.10.3 (revised 2026-12-04): a frame we released with a release
 * fence that has not signalled is NOT held by us any more; the runtime counts
 * it against the camera's budget, at most 2 per stream, and past that answers
 * an acquire with XR_STEREO_CAMERA_FRAME_NOT_READY_DXR (nothing changes: a
 * "no new frame") and signals the stream's wake when one of those fences
 * signals. So with at most the shown frame + the newly acquired one held, a
 * correct app never sees LIMIT_REACHED. If it does anyway (a runtime of the
 * first v9 draft counted fence-pending frames as held), the refused acquire is
 * retried at most once per wake (a published frame, or our own release),
 * never on a timer: the worker's wait is worker_poll_ms() whatever the block.
 */
class HeldFrames
{
public:
	void
	reset(uint32_t max_held);
	bool
	may_acquire() const
	{
		return held_.size() < max_ && !blocked_;
	}
	void
	acquired(uint64_t frame_index);
	//! False when @p frame_index is not held (released twice, or never acquired).
	bool
	released(uint64_t frame_index);
	//! The runtime answered XR_ERROR_LIMIT_REACHED.
	void
	limit_reached()
	{
		blocked_ = true;
		limit_refusals_++;
		if (held_.empty()) {
			empty_refusals_++;
		}
	}
	//! The stream's wake fired (a frame was published): a refusal while we hold
	//! fewer than maxHeldFrames may be retried now (see the class comment).
	void
	frame_published()
	{
		if (held_.size() < max_) {
			blocked_ = false;
		}
	}
	//! Refused again and again with nothing of ours held: the runtime will not
	//! give this stream frames (each refusal came after a published frame).
	bool
	stuck() const
	{
		return blocked_ && held_.empty() && empty_refusals_ >= kStuckRefusals;
	}
	static constexpr uint32_t kStuckRefusals = 30; //!< ~0.5 s of published frames, one refusal each
	//! The runtime answered XR_STEREO_CAMERA_FRAME_NOT_READY_DXR: no new frame (or its
	//! pending-release allowance is used). Counted only; acquiring is not blocked.
	void
	not_ready()
	{
		not_ready_++;
	}
	uint64_t
	not_ready_count() const
	{
		return not_ready_;
	}
	//! The worker's wait for the stream's wake, ms. The same whether or not an
	//! acquire was refused: a refusal is retried at a wake, never on a short timer.
	int
	worker_poll_ms() const
	{
		return kIdlePollMs;
	}
	static constexpr int kIdlePollMs = 100;
	uint32_t
	held() const
	{
		return (uint32_t)held_.size();
	}
	uint32_t
	max() const
	{
		return max_;
	}
	bool
	blocked() const
	{
		return blocked_;
	}
	uint64_t
	limit_refusals() const
	{
		return limit_refusals_;
	}

private:
	std::vector<uint64_t> held_;
	uint32_t max_ = 0;
	bool blocked_ = false;
	uint64_t limit_refusals_ = 0;
	uint32_t empty_refusals_ = 0; //!< consecutive refusals with nothing held (reset by an acquire)
	uint64_t not_ready_ = 0;
};

// ---------------------------------------------------------------------------
// Release after the GPU is done (spec §5.10.3 "Release", §5.10.4).
// ---------------------------------------------------------------------------

//! One xrReleaseStereoCameraFrameDXR to make (by the camera worker).
struct ReleaseAction
{
	uint64_t stream_generation = 0; //!< the stream the frame came from (released only on that stream)
	uint64_t frame_index = 0;
	int fd = -1; //!< release fence (sync_file) handed to the runtime, or -1 = the GPU finished already
};

/*!
 * Decides when a frame nobody uses any more goes back to the runtime, and with
 * which fence. Submissions are numbered 1, 2, ... in queue order; a frame
 * remembers the number of the last submission that read it (0 = never read).
 *
 *  - never read, or that submission completed: release now with -1;
 *  - else, when a release fence of a submission at least that late is known (a
 *    sync_file exported from a semaphore signalled by that submission, which
 *    covers every earlier submission on the queue): release now with a dup of it;
 *  - else wait for submitted() / completed() to say so.
 *
 * Every fd this object is given or creates is closed exactly once or handed
 * out exactly once (to a ReleaseAction, whose taker owns it). Thread-safe:
 * retire() from any thread (a frame's last reference), submitted() /
 * completed() from the render thread, take() from the camera worker.
 */
class ReleaseScheduler
{
public:
	using DupFn = std::function<int(int)>;
	using CloseFn = std::function<void(int)>;
	//! @p on_ready: called (outside the lock) when take() has something (wakes the worker).
	ReleaseScheduler(DupFn dup, CloseFn close, std::function<void()> on_ready = nullptr);
	~ReleaseScheduler();

	void
	retire(uint64_t stream_generation, uint64_t frame_index, uint64_t last_use_seq);
	//! Submission @p seq was made; @p fd: its release fence (taken), or -1 = none exported.
	void
	submitted(uint64_t seq, int fd);
	//! Every submission up to @p seq completed.
	void
	completed(uint64_t seq);
	std::vector<ReleaseAction>
	take();
	//! Frames still waiting for their GPU work.
	size_t
	waiting() const;
	//! Replace the wake callback (null: none; the owner goes away first).
	void
	set_on_ready(std::function<void()> on_ready);
	//! Drop everything (teardown: the streams are gone, the runtime reclaimed
	//! their frames): close the kept fence and every queued action's fd.
	void
	clear();

private:
	struct Item
	{
		uint64_t gen, index, seq;
	};
	void
	ready_locked(const Item &it, int fd, bool *signal);

	DupFn dup_;
	CloseFn close_;
	std::function<void()> on_ready_;
	mutable std::mutex m_;
	std::vector<Item> waiting_;
	std::vector<ReleaseAction> ready_;
	int fence_fd_ = -1;
	uint64_t fence_seq_ = 0;
	uint64_t completed_ = 0;
};

// ---------------------------------------------------------------------------
// Geometry: buffer eye -> published eye (spec §5.10.2).
// ---------------------------------------------------------------------------

/*!
 * How one eye of a hardware-buffer frame is sampled: published-eye coordinates,
 * normalised (0..1 over the published eye, after crop and turn: the same
 * coordinates as the shared-memory frame's eye), to the buffer's normalised UV.
 *   u = a[0] * x + a[1] * y + a[2],   v = a[3] * x + a[4] * y + a[5]
 * plus the box the bilinear filter must stay inside (the crop, inset).
 */
struct EyeBufferMap
{
	float a[6] = {1, 0, 0, 0, 1, 0};
	float lo[2] = {0, 0}, hi[2] = {1, 1}; //!< clamp box, buffer UV
	uint32_t eye_w = 0, eye_h = 0;        //!< the published eye (after crop + turn), pixels
	bool valid = false;
};

/*!
 * @p rx, @p ry, @p rw, @p rh: eyeRect (buffer pixels, before the turn);
 * @p rotation_cw: eyeRotation; @p buf_w, @p buf_h: the buffer's size. Invalid
 * for a rect outside the buffer, an empty rect, or a turn not in 0/90/180/270.
 * The clamp box is inset by half a texel on a side where the crop meets the
 * buffer's edge (the sampler clamps there) and by one luma texel inside the
 * buffer (half a 4:2:0 chroma texel: the filter never reads a neighbour's pixels).
 */
EyeBufferMap
eye_buffer_map(int32_t rx, int32_t ry, int32_t rw, int32_t rh, uint32_t rotation_cw, uint32_t buf_w, uint32_t buf_h);

//! Apply @p m to the published-eye point (x, y) (normalised). For the tests and the CPU reference.
void
eye_buffer_apply(const EyeBufferMap &m, float x, float y, float *u, float *v);

/*!
 * A hardware-buffer frame is shown only when both eyes publish the same size,
 * the frame's extent is 2w x h of it, and it has the stream mode's aspect
 * (a source running a larger mode delivers s x the mode, same aspect: §5.10.2).
 * @p why on false.
 */
bool
gpu_frame_geometry_ok(const EyeBufferMap eyes[2],
                      uint32_t extent_w,
                      uint32_t extent_h,
                      uint32_t mode_eye_w,
                      uint32_t mode_eye_h,
                      std::string *why);

// ---------------------------------------------------------------------------
// Colour (spec §5.10.2 "Colour").
// ---------------------------------------------------------------------------

//! A Y'CbCr conversion's model and range, as Vulkan numbers
//! (VkSamplerYcbcrModelConversion, VkSamplerYcbcrRange).
struct YcbcrChoice
{
	uint32_t model = 0;
	uint32_t range = 0;
	bool stated = false; //!< from the runtime (else the driver's suggestion)
};

// VkSamplerYcbcrModelConversion / VkSamplerYcbcrRange values (checked against
// vulkan_core.h where Vulkan is included: ahb_import.cpp).
constexpr uint32_t kVkModel709 = 2, kVkModel601 = 3, kVkModel2020 = 4;
constexpr uint32_t kVkRangeFull = 0, kVkRangeNarrow = 1;

/*!
 * The runtime's ycbcrModel / ycbcrRange (XrStereoCameraYcbcrModelDXR / RangeDXR)
 * win over the driver's suggestion for each of the two that is not UNKNOWN;
 * an UNKNOWN one takes the suggestion. Never a hardcoded default.
 */
YcbcrChoice
choose_ycbcr(uint32_t xr_model, uint32_t xr_range, uint32_t suggested_model, uint32_t suggested_range);

//! Luma weights (Kr, Kg, Kb) of a Vulkan model: the shader recovers Y' from the converted R'G'B'.
void
luma_weights(uint32_t vk_model, float out[3]);

// ---------------------------------------------------------------------------
// Focus sharpness window (shared by the CPU and the GPU luma).
// ---------------------------------------------------------------------------

/*!
 * The sharpness window around one eye's subject point (sx, sy) (RAW eye
 * pixels): (ew / 8) square, clipped to the eye so its +1 neighbours stay
 * inside it. gradient_energy() over (x0, y0, w, h) reads pixels
 * [x0, x0 + w] x [y0, y0 + h].
 */
struct FocusWindow
{
	int x0 = 0, y0 = 0, w = 0, h = 0;
	bool valid = false;
};
FocusWindow
focus_window(float sx, float sy, uint32_t ew, uint32_t eh);

// ---------------------------------------------------------------------------
// The last GPU frame kept across a stream change, and a record press that
// waits for the stream to be able to record.
// ---------------------------------------------------------------------------

/*!
 * A GPU-buffer stream's frames go back to the runtime with it (spec v9
 * §5.10.3 "Reclaim"), so the picture on screen cannot simply stay while the
 * next stream opens (another camera, another size, shared memory for Video).
 * Before closing such a stream for a reopen, the worker asks the render
 * thread for a copy of the frame on screen into the app's own texture (one
 * pass, once) and closes when the copy has completed on the GPU, or after
 * kMaxWaitS whatever happens (the render loop is not drawing: nothing to
 * keep). The worker waits on its wake, never on a short timer. Used under the
 * stream's lock.
 */
class KeepBeforeClose
{
public:
	//! Worker: about to close stream @p serial for a reopen. True = close now.
	bool
	may_close(uint64_t serial, double now);
	//! Render thread: the stream whose shown frame is wanted, 0 = none.
	uint64_t
	asked() const
	{
		return answered_ ? 0 : asked_;
	}
	//! Render thread: the copy of @p serial's frame completed on the GPU (@p ok)
	//! or cannot be made (!ok). Either way the worker may close.
	void
	kept(uint64_t serial, bool ok);
	//! The copy made for the stream just closed (the held picture), if any.
	bool
	have_copy(uint64_t serial) const
	{
		return answered_ && ok_ && asked_ == serial;
	}
	//! Seconds left before the worker closes anyway (> 0 while waiting).
	double
	wait_left(double now) const
	{
		return asked_ != 0 && !answered_ ? kMaxWaitS - (now - since_) : 0.0;
	}
	uint32_t
	timeouts() const
	{
		return timeouts_;
	}
	static constexpr double kMaxWaitS = 0.15; //!< a few frames: the copy is one pass

private:
	uint64_t asked_ = 0;
	double since_ = 0;
	bool answered_ = false, ok_ = false;
	uint32_t timeouts_ = 0;
};

/*!
 * A record press the stream cannot serve yet: in Video mode the app moves a
 * GPU-buffer stream to shared memory (recording reads CPU frames), and a press
 * that lands during that switch (no frame, or still a GPU frame) is kept and
 * carried out by the first CPU frame, never dropped. A second press while it
 * waits cancels it (the shutter toggles), so does leaving Video mode; after
 * kMaxWaitS the press fails with its reason (the stream did not come back).
 */
class PendingRecord
{
public:
	enum class Step
	{
		None,   //!< nothing waits
		Wait,   //!< keep waiting
		Start,  //!< a CPU frame is here: start the clip now
		GiveUp, //!< waited kMaxWaitS: report the failure
		Cancel, //!< left Video mode: the press no longer applies
	};
	void
	press(double now)
	{
		pending_ = true;
		since_ = now;
	}
	void
	cancel()
	{
		pending_ = false;
	}
	bool
	pending() const
	{
		return pending_;
	}
	//! Every frame: @p have_frame a frame of the current stream, @p frame_gpu it is a GPU frame.
	Step
	step(bool have_frame, bool frame_gpu, bool video_mode, double now);
	static constexpr double kMaxWaitS = 4.0; //!< a stream reopen takes < 1 s

private:
	bool pending_ = false;
	double since_ = 0;
};

} // namespace dxrcam
