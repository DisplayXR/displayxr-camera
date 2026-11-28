// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The decisions of a still, without Android or Vulkan (host-tested):
 *         the GPU job's states between the worker and the render thread, the
 *         runtime still requests (each released exactly once, on the stream it
 *         was made on), and which pixels a still is made from.
 */

#pragma once

#include <cstdint>
#include <string>

namespace dxrcam {

/*!
 * The still's GPU work (review #1). The worker posts it; the render thread
 * records it into a frame; the frame is submitted, or not (then it is
 * recorded again into a later frame); the GPU signals it done. The worker can
 * take it back only while nothing was submitted (Ready): then it rectifies on
 * the CPU instead. A recorded and submitted job is waited for (the GPU runs it
 * whether frames continue or not). A job is never read back unless it is Done.
 */
class GpuJobGate
{
public:
	enum class State
	{
		Idle,
		Ready,     //!< posted, not in any submission
		InFlight,  //!< recorded into a command buffer (submitted, or about to be)
		Submitted, //!< the GPU has it
		Done,      //!< finished: the read-back holds the pixels
		Cancelled, //!< taken back before any submission
	};
	//! Worker: a new job. False unless Idle.
	bool
	post();
	//! Render thread: record it now? (Ready -> InFlight)
	bool
	begin_record();
	//! Render thread: the frame was (not) submitted. Not submitted -> Ready (recorded again later).
	void
	submitted(bool ok);
	//! The GPU finished it (Submitted -> Done; an InFlight job cannot be done).
	bool
	gpu_done();
	//! Worker: take it back. True when nothing was or will be submitted (it was Ready).
	bool
	cancel();
	void
	reset()
	{
		s_ = State::Idle;
	}
	State
	state() const
	{
		return s_;
	}
	//! The pixels may be read back.
	bool
	readable() const
	{
		return s_ == State::Done;
	}

private:
	State s_ = State::Idle;
};

/*!
 * Runtime still requests (review #13): the one outstanding request and the
 * stream handle it was made on; a cancelled one is released at the cancel,
 * once, and its later ready / failed event is ignored.
 */
class StillRequests
{
public:
	//! @p generation: the stream generation of the frames that stream delivers,
	//! stamped HERE, at the request (review 2 #4), not at the shutter.
	void
	requested(uint64_t id, uint64_t stream, uint64_t generation = 0);
	enum class OnReady
	{
		Acquire, //!< ours: acquire on stream(), then release once
		Ignore,  //!< not ours, or already released (cancelled)
	};
	OnReady
	on_ready(uint64_t id, uint64_t stream);
	//! True when the failure is about the outstanding request (report it).
	bool
	on_failed(uint64_t id, uint64_t stream);
	/*!
	 * Give up on the outstanding request. True when its runtime copy must be
	 * released now (@p id, @p stream): exactly once, whatever events follow.
	 */
	bool
	cancel(uint64_t *id, uint64_t *stream);
	//! The outstanding request was acquired (and is released by the caller): forget it.
	void
	done();
	bool
	outstanding() const
	{
		return id_ != 0;
	}
	uint64_t
	stream() const
	{
		return stream_;
	}
	uint64_t
	id() const
	{
		return id_;
	}
	uint64_t
	generation() const
	{
		return gen_;
	}

private:
	uint64_t id_ = 0, stream_ = 0, gen_ = 0;
	uint64_t cancelled_id_ = 0, cancelled_stream_ = 0;
};

/*!
 * How long the shutter waits for the runtime's full-resolution still
 * (David, 2026-11-28: full resolution always). The still is waited for for
 * as long as the runtime is genuinely taking it: a dark scene on the tablet's
 * rear pair measured 6.44 s (2.1-2.3 s in good light). The wait ends early,
 * with the stream frame on screen stored instead, only when the still truly
 * cannot come, and each of those ends arrives as a failed result, not a
 * timeout: the runtime reports the still FAILED, refuses the request, the
 * stream closes (the app left the foreground, the camera was switched or
 * lost, the permission went). Two ends are decided here: the app is tearing
 * down, and kStillMaxWaitNs, a safety net for a runtime that never answers
 * (three times the slowest still seen), not a schedule.
 */
constexpr int64_t kStillMaxWaitNs = 20000000000LL;
//! After this long, the app says "Saving full resolution…" (a fast still never flashes it).
constexpr int64_t kStillNoticeAfterNs = 500000000LL;

enum class StillWait
{
	Wait,          //!< keep waiting: the runtime is taking it
	TearingDown,   //!< the app is closing: store the stream frame now
	RuntimeSilent, //!< kStillMaxWaitNs without an answer: store the stream frame
};

//! The wait's verdict @p elapsed_ns after the request, with no result yet.
StillWait
still_wait_verdict(int64_t elapsed_ns, bool tearing_down);

//! The reason logged / stored for a wait that ended without a still.
const char *
still_wait_why(StillWait w);

/*!
 * Photos the shutter may have outstanding at once (one being saved and the
 * ones waiting behind it): a Full still takes seconds, so the shutter is not
 * blocked by one (David, 2026-11-28). The runtime takes one still at a time
 * (CameraStream::request_still), so the app queues; a queued photo's full
 * still is taken when the one before it is done. Beyond this, the press is
 * refused with kStillQueueFullNotice.
 */
constexpr int kMaxPendingStills = 3;
constexpr const char *kStillQueueFullNotice = "One moment: still saving the last photos";

//! The shutter in Photo with @p pending photos outstanding: take (queue) it?
inline bool
still_queue_accepts(int pending)
{
	return pending < kMaxPendingStills;
}

/*!
 * The viewfinder notice while Full photos are being saved: "" (none),
 * "Saving full resolution…" (one, waited for longer than
 * kStillNoticeAfterNs), "Saving 2 full-resolution photos…" (more than one
 * outstanding, at once: the user pressed again).
 * @param full_pending  Full photos outstanding (being saved + queued)
 * @param waiting_ns    how long the one being saved has waited for its still (0 = not waiting)
 */
std::string
still_saving_notice(int full_pending, int64_t waiting_ns);

//! Which pixels a still is made from (review #10).
enum class StillSource
{
	FullResolution, //!< the runtime's still
	StreamFrame,    //!< the frame on screen at the shutter
	None,
};

struct StillChoice
{
	StillSource source = StillSource::None;
	std::string why; //!< why not the full-resolution still (empty when it is)
};

/*!
 * @param still_ok       a still arrived (ok, with pixels)
 * @param same_stream    ... from the stream whose frame is on screen
 * @param still_usable   ... and it can be rectified (rectification computed)
 * @param frame_ok       a stream frame is held (and can be rectified)
 * @param why_no_still   why there is no still (request refused, timeout, ...)
 */
StillChoice
choose_still_source(bool still_ok, bool same_stream, bool still_usable, bool frame_ok, const std::string &why_no_still);

} // namespace dxrcam
