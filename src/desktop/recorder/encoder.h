// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The encoders, through FFmpeg's libavcodec: which ones this platform
 *         has and in what order, trying one, and encoding. No FFmpeg type
 *         leaves encoder.cpp.
 */

#pragma once

#include "nal.h"
#include "recorder.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dxrcam {
namespace desktop {

//! One way to encode: an FFmpeg encoder, with or without the GPU.
struct EncoderChoice
{
	const char *name;
	Codec codec;
	bool hardware;
};

//! This platform's, best first.
const std::vector<EncoderChoice> &
encoder_choices();
//! "h264_mf (software)"
std::string
encoder_label(const EncoderChoice &c);

struct VideoParams
{
	uint32_t width = 0, height = 0; //!< the whole frame
	double fps = 30;
	int64_t bitrate = 0; //!< 0 = chosen
	std::string options; //!< RecorderConfig::encoder_options
};

struct EncodedFrame
{
	std::vector<uint8_t> data; //!< with start codes
	int64_t pts = 0;
	bool key = false;
};

enum class Next
{
	Got,
	Later, //!< it needs more input
	End,
	Failed,
};

class VideoEncoder
{
public:
	VideoEncoder();
	~VideoEncoder();
	void
	close();
	bool
	open(const EncoderChoice &choice, const VideoParams &params, std::string *why);
	//! Encodes one frame of @p color, converted to BT.709. @p pts in 1/90000 s.
	//! Frames that are finished are added to @p done.
	bool
	encode(const uint8_t *y, size_t y_pitch, const uint8_t *uv, size_t uv_pitch, ColorSpace color, int64_t pts,
	       std::vector<EncodedFrame> *done, std::string *why);
	//! What the last encode() spent on the colour, and on the encoder.
	int64_t convert_ns = 0, encode_ns = 0;
	//! Everything still inside.
	bool
	flush(std::vector<EncodedFrame> *done, std::string *why);
	//! Parameter sets the encoder gives apart from its frames; may be empty.
	std::vector<uint8_t>
	header() const;

private:
	struct Impl;
	std::unique_ptr<Impl> p_;
	uint64_t frames_ = 0;
	Next
	receive(EncodedFrame *out, std::string *why);
};

//! Opens it and encodes a few frames, which is the only way to know.
bool
try_encoder(const EncoderChoice &choice, const VideoParams &params, std::string *why);

//! AAC-LC, 48 kHz, stereo.
class AudioEncoder
{
public:
	AudioEncoder();
	~AudioEncoder();
	void
	close();
	bool
	open(int64_t bitrate, std::string *why);
	//! Samples per channel of one block.
	uint32_t
	block() const;
	//! Samples the decoder throws away in front.
	uint32_t
	priming() const;
	std::vector<uint8_t>
	config() const;
	//! One block of interleaved stereo.
	bool
	encode(const float *stereo, std::vector<std::vector<uint8_t>> *done);
	bool
	flush(std::vector<std::vector<uint8_t>> *done);

private:
	struct Impl;
	std::unique_ptr<Impl> p_;
};

} // namespace desktop
} // namespace dxrcam
