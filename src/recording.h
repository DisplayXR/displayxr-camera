// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The timing of a recording, without Android: which captured frames
 *         and audio go into the file and at what media time (pauses cut out),
 *         the timer the UI shows, and the per-frame metadata samples matched
 *         to the encoder's output (FORMAT.md §3.3: one sample per video frame,
 *         same timestamps). Pure; host-tested.
 *
 * Clocks. Every input time is CLOCK_MONOTONIC ns (camera capture times, the
 * audio's input timestamps, the UI's clock). Media time is the same clock
 * minus the paused time before the sample, so a clip never shows its pauses;
 * the muxer turns the first sample's time into 0.
 */

#pragma once

#include "dxrmedia/video.h"

#include <cstdint>
#include <deque>
#include <vector>

namespace dxrcam {

class RecordingTimeline
{
public:
	void
	start(int64_t now_ns);
	//! Pause / resume at the user's tap (no-ops in the wrong state).
	void
	pause(int64_t now_ns);
	void
	resume(int64_t now_ns);
	bool
	started() const
	{
		return started_;
	}
	bool
	paused() const
	{
		return paused_;
	}
	//! What the UI timer shows: recorded time, pauses excluded.
	double
	elapsed_s(int64_t now_ns) const;
	/*!
	 * Media time of something captured at @p capture_ns, or false when it is
	 * not recorded: captured before the start, or during a pause.
	 */
	bool
	media_ns(int64_t capture_ns, int64_t *media) const;
	//! Total paused time so far (closed pauses).
	int64_t
	paused_total_ns() const;

private:
	struct Pause
	{
		int64_t from, to; //!< to = INT64_MAX while open
	};
	bool started_ = false, paused_ = false;
	int64_t start_ns_ = 0;
	std::vector<Pause> pauses_;
};

/*!
 * The video frames handed to the encoder, waiting for its output. The encoder
 * may drop an input frame (rate control, a stall); its output timestamps are
 * the input ones, so each output frame finds its metadata by time:
 *  - entries older than the output by more than @p tolerance_us were dropped
 *    by the encoder and are discarded;
 *  - the oldest entry within the tolerance is the frame's metadata;
 *  - none: a sample with no validity bit set (still one sample per frame).
 */
class FrameMetaQueue
{
public:
	explicit FrameMetaQueue(int64_t tolerance_us = 12000) : tol_(tolerance_us) {}

	//! A frame went to the encoder with media time @p pts_us. False (and nothing
	//! queued) when it is not after the previous one: the caller skips that frame.
	bool
	push(int64_t pts_us, const dxrmedia::FrameMeta &m);

	//! The encoder produced the frame at @p pts_us.
	dxrmedia::FrameMeta
	take(int64_t pts_us, bool *matched);

	size_t
	size() const
	{
		return q_.size();
	}
	uint64_t
	unmatched() const
	{
		return unmatched_;
	}
	uint64_t
	dropped() const
	{
		return dropped_;
	}

private:
	struct Entry
	{
		int64_t pts_us;
		dxrmedia::FrameMeta m;
	};
	int64_t tol_;
	std::deque<Entry> q_;
	bool have_last_ = false;
	int64_t last_pts_ = 0;
	uint64_t unmatched_ = 0, dropped_ = 0;
};

/*!
 * Audio timestamps from ONE anchor (review #6): the first (frame position,
 * time) pair fixes the clock, and every later chunk is stamped by its sample
 * count from it, so timestamps never go backwards (a muxer refuses that). A
 * later timestamp report, a failed one, or the wall clock never moves it.
 */
class AudioClock
{
public:
	//! The first call wins; later ones are ignored. False when already anchored.
	bool
	anchor(int64_t frame_pos, int64_t time_ns, int32_t rate);
	bool
	anchored() const
	{
		return anchored_;
	}
	int64_t
	time_of(int64_t frame_index) const;

private:
	bool anchored_ = false;
	int64_t pos_ = 0, t_ = 0;
	int32_t rate_ = 0;
};

/*!
 * How many frames may wait in the encoder before the next one is dropped
 * (review #14). Counts only frames that were really presented; an encoder
 * that drops an input (no output for it) or a lost present cannot block the
 * clip: with no output for @p stale_ns while full, the count resynchronises.
 */
class EncoderBudget
{
public:
	explicit EncoderBudget(uint32_t max_in_flight = 3, int64_t stale_ns = 500000000LL)
	    : max_(max_in_flight), stale_(stale_ns)
	{}
	bool
	can_submit(int64_t now_ns);
	void
	on_presented(bool ok, int64_t now_ns);
	void
	on_output(int64_t now_ns);
	uint32_t
	in_flight() const
	{
		return n_;
	}
	uint64_t
	resyncs() const
	{
		return resyncs_;
	}

private:
	uint32_t max_;
	int64_t stale_;
	uint32_t n_ = 0;
	int64_t progress_ns_ = 0; //!< the last output, or the submit that made the count non-zero
	uint64_t resyncs_ = 0;
};

//! AMediaCodec_dequeueOutputBuffer's result (review #5): a negative value other
//! than the three "info" codes is an ERROR, not "try again".
enum class DequeueKind
{
	Buffer,
	TryAgain,       //!< AMEDIACODEC_INFO_TRY_AGAIN_LATER (-1)
	FormatChanged,  //!< AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED (-2)
	BuffersChanged, //!< AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED (-3)
	Error,
};
DequeueKind
classify_dequeue(long result);

/*!
 * A clip follows ONE camera stream (review #4). A frame of another stream (a
 * restart, a flip) or no frames while the camera is not streaming for
 * @p gap_ns ends the clip at its last good frame.
 */
class ClipGuard
{
public:
	void
	start(uint64_t generation, int64_t now_ns, int64_t gap_ns = 1500000000LL)
	{
		gen_ = generation;
		last_ok_ns_ = now_ns;
		gap_ = gap_ns;
		stop_ = false;
	}
	enum class Action
	{
		Record,
		Skip, //!< not a frame of this clip, but no reason to stop
		Stop,
	};
	Action
	on_frame(bool valid, uint64_t generation, int64_t now_ns);
	//! Every render frame: @p streaming = the camera delivers frames.
	bool
	on_tick(bool streaming, int64_t now_ns);
	bool
	stopped() const
	{
		return stop_;
	}

private:
	uint64_t gen_ = 0;
	int64_t last_ok_ns_ = 0, gap_ = 0;
	bool stop_ = false;
};

/*!
 * The recorder's states (review 2 #1), driven under the recorder's lock. A
 * stop that arrives while the setup runs is never lost: the setup either
 * aborts before any thread starts, or, once the encoders run, goes straight to
 * Finishing (the caller then runs the finish exactly once).
 */
class RecorderStateMachine
{
public:
	enum class State
	{
		Idle,
		Starting,
		Recording,
		Paused,
		Finishing,
	};
	State
	state() const
	{
		return s_;
	}
	//! Idle -> Starting.
	bool
	start();
	enum class Stop
	{
		Ignored,     //!< nothing to stop, or already stopping
		CancelStart, //!< noted: the setup ends the clip
		Finish,      //!< Recording / Paused -> Finishing: the caller runs the finish
	};
	Stop
	stop();
	bool
	cancelled() const
	{
		return cancel_;
	}
	//! The setup, before starting any thread: Starting + cancelled -> Idle (true).
	bool
	abort_if_cancelled();
	enum class Ready
	{
		Run,    //!< -> Recording
		Finish, //!< a stop came during the setup: -> Finishing; the caller runs the finish
		Abort,  //!< the setup failed: -> Idle
	};
	Ready
	setup_done(bool ok);
	bool
	pause();
	bool
	resume();
	//! Finishing -> Idle.
	void
	finished();

private:
	State s_ = State::Idle;
	bool cancel_ = false;
};

//! What follows AMediaMuxer_start (review 2 #3): a start that fails with the
//! timed-metadata track gets ONE retry on a new muxer without it.
enum class MuxerNext
{
	Started,
	RetryWithoutMetadata,
	Failed, //!< give up (once: never re-tried every drain tick)
};
MuxerNext
muxer_after_start(bool start_ok, bool had_metadata_track, bool is_retry);

/*!
 * Sound captured before the clip's timeline starts (device run 2026-11-25): the
 * timeline starts when the first frame reaches the render thread, one camera
 * latency (~150 ms) after that frame was captured, and the microphone runs
 * from the setup. Chunks read meanwhile are held (at most @p hold_ns, the
 * newest) and, once the timeline starts, those captured at or after its start
 * go in first: the clip's sound starts with its picture, not ~150 ms later.
 */
struct AudioChunk
{
	int64_t capture_ns = 0;     //!< the first sample's capture time
	std::vector<int16_t> mono;
};

class AudioPreroll
{
public:
	explicit AudioPreroll(int64_t hold_ns = 1000000000LL) : hold_(hold_ns) {}
	void
	push(AudioChunk c);
	/*!
	 * The chunks to encode now, in capture order, each with its media time; the
	 * ones the timeline excludes (before its start, in a pause) are dropped.
	 * Before the timeline starts: nothing (the newest @p hold_ns are kept).
	 */
	std::vector<std::pair<int64_t, AudioChunk>>
	take(const RecordingTimeline &t);
	size_t
	held() const
	{
		return q_.size();
	}

private:
	int64_t hold_;
	std::deque<AudioChunk> q_;
};

//! A scene cut seen on a render frame waits for the next RECORDED frame (review #12).
struct SceneCutLatch
{
	bool pending = false;
	void
	on_render(bool cut)
	{
		pending = pending || cut;
	}
	bool
	take()
	{
		const bool c = pending;
		pending = false;
		return c;
	}
};

//! Interleaved 16-bit PCM: mono -> stereo by duplication (FORMAT.md §3.1).
void
mono_to_stereo(const int16_t *in, size_t frames, int16_t *out);

//! The capture time of frame @p frame_index of an input stream, given one
//! (frame position, time) pair the stream reported, at @p rate Hz.
int64_t
audio_frame_time_ns(int64_t ref_frame, int64_t ref_time_ns, int64_t frame_index, int32_t rate);

} // namespace dxrcam
