// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Still decisions, see still_logic.h.
 */

#include "still_logic.h"

namespace dxrcam {

bool
GpuJobGate::post()
{
	if (s_ != State::Idle) {
		return false;
	}
	s_ = State::Ready;
	return true;
}

bool
GpuJobGate::begin_record()
{
	if (s_ != State::Ready) {
		return false;
	}
	s_ = State::InFlight;
	return true;
}

void
GpuJobGate::submitted(bool ok)
{
	if (s_ == State::InFlight) {
		s_ = ok ? State::Submitted : State::Ready;
	}
}

bool
GpuJobGate::gpu_done()
{
	if (s_ != State::Submitted) {
		return false;
	}
	s_ = State::Done;
	return true;
}

bool
GpuJobGate::cancel()
{
	if (s_ == State::Ready || s_ == State::Idle) {
		s_ = State::Cancelled;
		return true;
	}
	return false;
}

void
StillRequests::requested(uint64_t id, uint64_t stream, uint64_t generation)
{
	id_ = id;
	stream_ = stream;
	gen_ = generation;
}

StillRequests::OnReady
StillRequests::on_ready(uint64_t id, uint64_t stream)
{
	if (id_ != 0 && id == id_ && stream == stream_) {
		return OnReady::Acquire;
	}
	if (id == cancelled_id_ && stream == cancelled_stream_) {
		cancelled_id_ = cancelled_stream_ = 0; // already released at the cancel: never twice
	}
	return OnReady::Ignore;
}

bool
StillRequests::on_failed(uint64_t id, uint64_t stream)
{
	if (id == cancelled_id_ && stream == cancelled_stream_) {
		cancelled_id_ = cancelled_stream_ = 0;
		return false;
	}
	if (id_ != 0 && id == id_ && stream == stream_) {
		id_ = stream_ = 0;
		return true;
	}
	return false;
}

bool
StillRequests::cancel(uint64_t *id, uint64_t *stream)
{
	if (id_ == 0) {
		return false;
	}
	*id = id_;
	*stream = stream_;
	cancelled_id_ = id_;
	cancelled_stream_ = stream_;
	id_ = stream_ = 0;
	return true;
}

void
StillRequests::done()
{
	id_ = stream_ = 0;
}

StillWait
still_wait_verdict(int64_t elapsed_ns, bool tearing_down)
{
	if (tearing_down) {
		return StillWait::TearingDown;
	}
	return elapsed_ns >= kStillMaxWaitNs ? StillWait::RuntimeSilent : StillWait::Wait;
}

const char *
still_wait_why(StillWait w)
{
	switch (w) {
	case StillWait::TearingDown: return "the app is closing";
	case StillWait::RuntimeSilent: return "the runtime gave no still and no failure within 20 s";
	case StillWait::Wait: break;
	}
	return "";
}

std::string
still_saving_notice(int full_pending, int64_t waiting_ns)
{
	if (full_pending > 1) {
		return "Saving " + std::to_string(full_pending) + " full-resolution photos\xE2\x80\xA6";
	}
	if (full_pending == 1 && waiting_ns >= kStillNoticeAfterNs) {
		return "Saving full resolution\xE2\x80\xA6";
	}
	return std::string();
}

StillChoice
choose_still_source(bool still_ok, bool same_stream, bool still_usable, bool frame_ok, const std::string &why_no_still)
{
	StillChoice c;
	if (still_ok && same_stream && still_usable) {
		c.source = StillSource::FullResolution;
		return c;
	}
	c.why = !still_ok       ? (why_no_still.empty() ? std::string("no still") : why_no_still)
	        : !same_stream  ? std::string("the still came from another stream than the frame on screen")
	                        : std::string("the still cannot be rectified");
	c.source = frame_ok ? StillSource::StreamFrame : StillSource::None;
	return c;
}

} // namespace dxrcam
