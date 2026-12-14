// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Desktop clip recorder (Windows, macOS, Linux): full side-by-side NV12
 *         frames and PCM sound in, a `*_sbs.mp4` of the DisplayXR stereo media
 *         format out (displayxr-media docs/FORMAT.md section 3).
 *
 * The library has no window, camera or UI code and this header does not expose
 * FFmpeg. One Recorder records one clip at a time and can be used again.
 *
 *     dxrcam::desktop::Recorder rec;
 *     RecorderConfig cfg;
 *     cfg.path = ".../DXR_20261213_101112_sbs.mp4";  // UTF-8
 *     cfg.eye_width = 1920; cfg.eye_height = 1080; cfg.fps = 60;
 *     cfg.audio = true;
 *     cfg.stereo = ...;                              // the same StereoMeta a photo gets
 *     std::string why;
 *     if (!rec.start(cfg, &why)) { show(why); }
 *     // camera thread:  rec.push_video(frame);
 *     // audio thread:   rec.push_audio(chunk);
 *     // UI thread:      rec.request_stop(); ... if (rec.finished()) result = rec.stop();
 *
 * Threads. push_video() and push_audio() may each be called from their own
 * thread. They copy what they are given and never wait for the encoder or the
 * disk: when the queue is full the frame is dropped and counted. push_video()
 * brings the frame to the file's size and colours while it copies it, on the
 * caller's thread and a few of the recorder's own (some milliseconds for a 4K
 * frame): call it from a thread that has that time, not from the camera's. start(),
 * request_stop(), stop() and stats() may be called from any thread; do not
 * destroy the Recorder while another thread is still pushing.
 *
 * Time. Both timestamps are nanoseconds on ONE clock (any epoch): the capture
 * time of the frame, and of the first sample of the chunk. The clip starts at
 * its first recorded frame. Sound captured before that is left out, sound that
 * starts later is preceded by silence, and the difference between the sound
 * device's clock and the camera's is corrected continuously, so picture and
 * sound stay in step in a long clip.
 *
 * Files while recording. The clip is written to `<name>_sbs.recording.mp4`
 * with a sidecar `<name>_sbs.recording.xmp` beside @ref RecorderConfig::path,
 * and gets its final name only when it is complete. After a crash, both are
 * found by find_interrupted() and turned into the finished clip by recover().
 */

#pragma once

#include "dxrmedia/metadata.h"
#include "dxrmedia/video.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dxrcam {
namespace desktop {

//! What the pixels handed to push_video() are. The file is always BT.709
//! limited range (FORMAT.md 3.1); anything else is converted.
enum class ColorSpace
{
	Bt601Full,    //!< JPEG / MJPEG cameras (JFIF)
	Bt601Limited, //!< typical NV12 / YUY2 of an SD-style camera
	Bt709Limited, //!< stored as it is
	Bt709Full,
};

enum class SampleFormat
{
	S16,
	F32,
};

struct RecorderConfig
{
	//! Final file, UTF-8, ending in `_sbs.mp4`. It must not exist yet; its folder must.
	std::string path;
	//! One eye. Both must be even (4:2:0); a frame is 2 * eye_width x eye_height.
	uint32_t eye_width = 0;
	uint32_t eye_height = 0;
	//! The nominal rate (encoder rate control). Frames keep their capture times.
	double fps = 30;
	//! Take at most @ref fps frames a second from a faster source (by capture time).
	bool limit_to_fps = false;
	ColorSpace color = ColorSpace::Bt601Full;
	bool audio = false;

	//! The clip's static metadata, as for a photo: facing, baseline, focal and
	//! centre fractions, calibration, camera name... The recorder itself sets the
	//! layout, the eye size, pixelSource = "stream" and, from the frames, the
	//! clip's convergence (the median); it fills rectified / alignment when absent.
	dxrmedia::StereoMeta stereo;

	//! 0 = chosen from the size and rate.
	int64_t video_bitrate = 0;
	int64_t audio_bitrate = 192000;
	//! Frames that may wait for the encoder before new ones are dropped. 0 = three
	//! quarters of a second, in at most 320 MB. Memory is taken as they come.
	uint32_t queue_frames = 0;
	//! Threads that share the work of push_video(), the caller's among them, up to
	//! 8. 0 = 2 to 4, by the computer.
	uint32_t prepare_threads = 0;
	//! Use only this encoder (FFmpeg name, e.g. "hevc_nvenc"); empty = best that opens.
	std::string encoder;
	//! For comparing: options of that encoder on top of the recorder's own,
	//! "preset=p2:spatial-aq=1". An option or value it does not know is an error.
	std::string encoder_options;
	//! Stop and finish the clip when the disk has less than this left.
	uint64_t min_free_bytes = 256ull << 20;
};

//! One full side-by-side frame, left | right. Only read during push_video().
struct VideoFrame
{
	const uint8_t *y = nullptr;
	size_t y_pitch = 0;
	const uint8_t *uv = nullptr; //!< interleaved Cb Cr, half width and height
	size_t uv_pitch = 0;
	//! 0: the planes have the clip's size. Else they have this many rows (chroma:
	//! half, rounded up) of a half side-by-side picture, whose pixels are twice as
	//! wide as high: they are made half as high with a filter. Half of it, cut to an
	//! even number, must be eye_height.
	uint32_t half_sbs_rows = 0;
	int64_t timestamp_ns = 0;
	//! The frame's metadata sample (FORMAT.md 3.3). At least `convergence` +
	//! `convergenceValid` (and `convergenceSource`) when a suggestion is known.
	dxrmedia::FrameMeta meta;
};

//! Interleaved PCM. Rate, channels and format may change between chunks (a new
//! device); the file is always AAC-LC 48 kHz stereo, a mono source duplicated.
struct AudioChunk
{
	const void *data = nullptr;
	size_t frames = 0; //!< samples per channel
	uint32_t channels = 2; //!< 1 or 2 (more: the first two are used)
	uint32_t sample_rate = 48000;
	SampleFormat format = SampleFormat::S16;
	int64_t timestamp_ns = 0; //!< capture time of the first sample
};

enum class PushResult
{
	Queued,
	Dropped,      //!< the queue is full: the encoder or the disk is behind
	NotRecording, //!< idle, still starting, stopping, or the clip ended by itself
	Skipped,      //!< not wanted: limit_to_fps, or a timestamp that is not after the last one
	Invalid,      //!< null planes, a pitch that is too small, half_sbs_rows of another size
};

enum class RecorderState
{
	Idle,
	Starting,  //!< the encoder is being opened (frames are not taken yet)
	Recording,
	Finishing, //!< stopped, or ended by itself: the file is being completed
	Finished,  //!< stop() returns at once
};

//! Milliseconds that one step took, over the clip.
struct StepTime
{
	double mean_ms = 0, max_ms = 0;
};

//! Where the time goes when a computer cannot keep up, for one frame each. prepare
//! has to stay below 1/fps on the caller's thread, the next two together on the
//! encoding thread. The *_cpu_ms are means of processor time, all threads added up.
struct RecorderTimings
{
	StepTime prepare;         //!< push_video(): size, colour and copy in one pass
	double prepare_cpu_ms = 0;
	uint32_t prepare_threads = 0;
	double encode_cpu_ms = 0;
	StepTime encode;          //!< the encoder takes a frame and gives finished ones
	StepTime hand_to_disk;    //!< a fragment given to the disk thread: waits only when that is far behind
	StepTime disk;            //!< the disk thread: one fragment written and flushed
	uint32_t queue_longest = 0, queue_limit = 0; //!< frames
};

struct RecorderStats
{
	RecorderState state = RecorderState::Idle;
	double duration_s = 0;        //!< capture time from the first to the last frame taken
	uint64_t frames_taken = 0;
	uint64_t frames_dropped = 0;  //!< queue full
	uint64_t frames_skipped = 0;  //!< PushResult::Skipped
	uint64_t frames_encoded = 0;
	uint64_t bytes_written = 0;
	std::string encoder;          //!< empty until it is open
	//! Not empty once the clip ended by itself (encoder error, disk full): call stop().
	std::string problem;
};

struct RecorderResult
{
	bool ok = false;         //!< `path` is a complete, finished clip
	std::string path;        //!< the clip; when !ok, the interrupted recording that was kept, if any
	std::string error;       //!< why there is no clip (readable)
	std::string warning;     //!< the clip is fine but ended early, has no sound, is not fast start...
	std::string encoder;     //!< FFmpeg encoder name
	std::string codec;       //!< "hevc" or "h264"
	double duration_s = 0;
	uint64_t frames = 0;     //!< in the file
	uint64_t frames_dropped = 0;
	uint64_t frames_skipped = 0;
	bool has_audio = false;
	double audio_start_s = 0;      //!< silence put in front because the sound started late
	double audio_gap_s = 0;        //!< silence put in for gaps in the sound
	double audio_drift_ppm = 0;    //!< measured: sound device clock against the video clock
	bool fast_start = false; //!< moov in front (FORMAT.md 3.2)
	uint64_t file_bytes = 0;
	RecorderTimings timings;
};

class Recorder
{
public:
	Recorder();
	//! Stops and finishes a running clip (as stop()).
	~Recorder();
	Recorder(const Recorder &) = delete;
	Recorder &
	operator=(const Recorder &) = delete;

	/*!
	 * Checks the configuration, creates the file and starts the encoding thread,
	 * which opens the encoder: the state goes Starting -> Recording. Returns
	 * false with a readable @p why when it cannot begin. An encoder that cannot
	 * be opened shows as stats().problem and in stop()'s result.
	 */
	bool
	start(const RecorderConfig &config, std::string *why = nullptr);

	PushResult
	push_video(const VideoFrame &frame);
	//! Accepted from start() on, also before the first frame. False: not recording or invalid.
	bool
	push_audio(const AudioChunk &chunk);

	//! Ends the clip without waiting; poll finished(), then call stop().
	void
	request_stop();
	//! True when stop() would return at once.
	bool
	finished() const;
	//! Ends the clip if it still runs, waits until the file is complete, and
	//! returns to Idle. Also valid while starting, and after a failure.
	RecorderResult
	stop();

	RecorderStats
	stats() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// ------------------------------------------------------------------- encoders

struct EncoderInfo
{
	std::string name;   //!< FFmpeg name plus "(software)" when that variant was used
	std::string codec;  //!< "hevc" or "h264"
	bool hardware = false;
	bool usable = false;
	std::string reason; //!< why not, when !usable
};

/*!
 * Tries every encoder this platform may use at this size (per eye) and rate, in
 * the order the recorder prefers them, by opening it and encoding a few frames.
 * Takes up to a few seconds; not needed before start(). With @p first_only it
 * ends at the first usable one; the answer is remembered, so calling it early
 * on a worker thread makes the first recording start faster.
 */
std::vector<EncoderInfo>
probe_encoders(uint32_t eye_width, uint32_t eye_height, double fps, bool first_only = false);

// ------------------------------------------------------------- crash recovery

//! The interrupted recordings (`*.recording.mp4`) in @p folder (UTF-8), without
//! the ones that are being recorded right now by this or another process. A file
//! without a single byte (the interruption came before the first second was
//! written) is removed and not listed.
std::vector<std::string>
find_interrupted(const std::string &folder);

/*!
 * Completes an interrupted recording: everything up to its last whole fragment
 * (at most about a second before the interruption) becomes `<name>_sbs.mp4`
 * (or `<name>_<n>_sbs.mp4` when that exists), with its metadata, and the
 * interrupted file is removed. On failure the file is left as it was; a file
 * with no picture in it fails with an error that says so.
 */
RecorderResult
recover(const std::string &recording_path);

} // namespace desktop
} // namespace dxrcam
