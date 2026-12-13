// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See encoder.h. LGPL FFmpeg, shared libraries
 *         (scripts/build-recorder-ffmpeg.sh).
 */

#include "encoder.h"

#include "color_convert.h"
#include "recorder_test_hooks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
}

namespace dxrcam {
namespace desktop {

namespace {

std::string
words(int e)
{
	char b[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(e, b, sizeof(b));
	return b;
}

// Options one encoder has and another has not are tried; what it does not know is no error.
void
set(AVCodecContext *c, const char *name, const char *value)
{
	av_opt_set(c, name, value, AV_OPT_SEARCH_CHILDREN);
}

bool
is(const EncoderChoice &c, const char *part)
{
	return std::string(c.name).find(part) != std::string::npos;
}

} // namespace

const std::vector<EncoderChoice> &
encoder_choices()
{
	// HEVC is the format's codec (docs/FORMAT.md 3.1); H.264 where there is none.
	static const std::vector<EncoderChoice> all = {
#if defined(__APPLE__)
	    {"hevc_videotoolbox", Codec::Hevc, true},
	    {"h264_videotoolbox", Codec::H264, true},
	    {"h264_videotoolbox", Codec::H264, false},
#elif defined(_WIN32)
	    // A maker's own interface knows more than Media Foundation's way to the same chip.
	    {"hevc_nvenc", Codec::Hevc, true},
	    {"hevc_qsv", Codec::Hevc, true},
	    {"hevc_amf", Codec::Hevc, true},
	    {"hevc_mf", Codec::Hevc, true},
	    {"h264_nvenc", Codec::H264, true},
	    {"h264_qsv", Codec::H264, true},
	    {"h264_amf", Codec::H264, true},
	    {"h264_mf", Codec::H264, true},
	    {"h264_mf", Codec::H264, false}, // Windows' own: on every PC
#endif
	};
	return all;
}

std::string
encoder_label(const EncoderChoice &c)
{
	return std::string(c.name) + (c.hardware ? "" : " (software)");
}

// ---------------------------------------------------------------------------

struct VideoEncoder::Impl
{
	AVCodecContext *c = nullptr;
	AVFrame *frame = nullptr;
	AVPacket *packet = nullptr;
	int64_t step = 0;
	~Impl()
	{
		av_packet_free(&packet);
		av_frame_free(&frame);
		avcodec_free_context(&c);
	}
};

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;

void
VideoEncoder::close()
{
	p_.reset();
}

bool
VideoEncoder::open(const EncoderChoice &choice, const VideoParams &v, std::string *why)
{
	p_.reset();
	const AVCodec *codec = avcodec_find_encoder_by_name(choice.name);
	if (codec == nullptr) {
		*why = "not in this build";
		return false;
	}
	av_log_set_level(AV_LOG_FATAL); // encoders that are not there are no error here
	std::unique_ptr<Impl> p(new Impl);
	p->c = avcodec_alloc_context3(codec);
	p->frame = av_frame_alloc();
	p->packet = av_packet_alloc();
	if (p->c == nullptr || p->frame == nullptr || p->packet == nullptr) {
		*why = "out of memory";
		return false;
	}
	AVCodecContext *c = p->c;
	const double fps = std::min(240.0, std::max(1.0, v.fps));
	c->width = (int)v.width;
	c->height = (int)v.height;
	c->pix_fmt = AV_PIX_FMT_NV12;
	c->time_base = {1, 90000};
	c->framerate = av_d2q(fps, 100000);
	c->sample_aspect_ratio = {1, 1};
	c->color_range = AVCOL_RANGE_MPEG;
	c->color_primaries = AVCOL_PRI_BT709;
	c->color_trc = AVCOL_TRC_BT709;
	c->colorspace = AVCOL_SPC_BT709;
	c->gop_size = (int)std::lround(fps); // a key frame a second, as the phone app
	c->max_b_frames = 0;                 // the pictures come out in order
	c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	int64_t rate = v.bitrate;
	if (rate <= 0) {
		// The phone app's 0.3 bits a pixel; H.264 needs more for the same picture.
		rate = (int64_t)((double)v.width * v.height * fps * (choice.codec == Codec::Hevc ? 0.3 : 0.42));
		rate = std::min<int64_t>(120000000, std::max<int64_t>(8000000, rate));
	}
	c->bit_rate = rate;
	c->rc_max_rate = rate * 3 / 2;
	c->rc_buffer_size = (int)std::min<int64_t>(INT32_MAX, rate * 2);
	p->step = (int64_t)std::lround(90000 / fps);

	if (is(choice, "videotoolbox")) {
		c->rc_max_rate = 0; // its hard limit costs quality in every quiet second
		c->rc_buffer_size = 0;
		set(c, "realtime", "1");
		set(c, choice.hardware ? "allow_sw" : "require_sw", choice.hardware ? "0" : "1");
	} else if (is(choice, "nvenc")) {
		// The preview is drawn by the same GPU. The encoder is a unit of its own, but
		// adaptive quantisation, look-ahead and a second pass run on the part that
		// draws (NVIDIA's programming guide), and would wait there for the picture. At
		// this bit rate they bring next to nothing.
		set(c, "preset", "p4");
		set(c, "tune", "hq");
		set(c, "rc", "vbr");
		set(c, "forced-idr", "1");
		set(c, "multipass", "disabled");
		set(c, "rc-lookahead", "0");
		set(c, "spatial-aq", "0");
		set(c, "temporal-aq", "0");
		// Frames in the encoder before one is waited for: 4, its default, is one late
		// frame away from a stall. One is kept on the GPU for each.
		set(c, "surfaces", "12");
	} else if (is(choice, "qsv")) {
		set(c, "preset", "medium");
		set(c, "async_depth", "8"); // as NVENC's surfaces
		set(c, "forced_idr", "1");
	} else if (is(choice, "amf")) {
		set(c, "usage", "transcoding");
		set(c, "quality", "balanced");
		set(c, "rc", "vbr_peak");
		set(c, "forced_idr", "1");
	} else if (is(choice, "_mf")) {
		set(c, "hw_encoding", choice.hardware ? "1" : "0");
		set(c, "scenario", "camera_record");
		set(c, "rate_control", "u_vbr");
	}
	if (!v.options.empty()) {
		AVDictionary *d = nullptr;
		int bad = av_dict_parse_string(&d, v.options.c_str(), "=", ":", 0);
		const AVDictionaryEntry *o = nullptr;
		while (bad >= 0 && (o = av_dict_iterate(d, o)) != nullptr) {
			bad = av_opt_set(c, o->key, o->value, AV_OPT_SEARCH_CHILDREN);
		}
		*why = bad < 0 ? "the option " + (o != nullptr ? std::string(o->key) + "=" + o->value : v.options) + ": " + words(bad) : "";
		av_dict_free(&d);
		if (bad < 0) {
			return false;
		}
	}
	const int e = avcodec_open2(c, codec, nullptr);
	if (e < 0) {
		*why = words(e);
		return false;
	}
	p_ = std::move(p);
	frames_ = 0;
	return true;
}

Next
VideoEncoder::receive(EncodedFrame *out, std::string *why)
{
	const int e = avcodec_receive_packet(p_->c, p_->packet);
	if (e == AVERROR(EAGAIN)) {
		return Next::Later;
	}
	if (e == AVERROR_EOF) {
		return Next::End;
	}
	if (e < 0) {
		*why = words(e);
		return Next::Failed;
	}
	out->data.assign(p_->packet->data, p_->packet->data + p_->packet->size);
	out->pts = p_->packet->pts;
	out->key = (p_->packet->flags & AV_PKT_FLAG_KEY) != 0;
	av_packet_unref(p_->packet);
	return Next::Got;
}

bool
VideoEncoder::encode(const uint8_t *y, size_t y_pitch, const uint8_t *uv, size_t uv_pitch, ColorSpace color,
                     int64_t pts, std::vector<EncodedFrame> *done, std::string *why)
{
	const auto now = [] {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
		    .count();
	};
	const int64_t t0 = now();
	AVFrame *f = p_->frame;
	av_frame_unref(f);
	f->format = AV_PIX_FMT_NV12;
	f->width = p_->c->width;
	f->height = p_->c->height;
	// libavcodec's own pool: an encoder may hold on to a frame.
	int e = avcodec_default_get_buffer2(p_->c, f, 0);
	if (e < 0) {
		*why = words(e);
		return false;
	}
	to_bt709_limited(color, y, y_pitch, uv, uv_pitch, f->data[0], (size_t)f->linesize[0], f->data[1],
	                 (size_t)f->linesize[1], (uint32_t)f->width, (uint32_t)f->height);
	f->pts = pts;
	f->duration = p_->step;
	f->color_range = p_->c->color_range;
	f->color_primaries = p_->c->color_primaries;
	f->color_trc = p_->c->color_trc;
	f->colorspace = p_->c->colorspace;
	f->sample_aspect_ratio = {1, 1};
	const int64_t t1 = now();
	convert_ns = t1 - t0;
	const uint32_t delay = test_hooks().encode_delay_ms + (frames_++ == 30 ? test_hooks().encode_stall_ms.load() : 0);
	if (delay > 0) {
		std::this_thread::sleep_for(std::chrono::milliseconds(delay));
	}
	const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	for (;;) {
		e = avcodec_send_frame(p_->c, f);
		EncodedFrame out;
		Next n;
		bool moved = false;
		while ((n = receive(&out, why)) == Next::Got) {
			done->push_back(std::move(out));
			moved = true;
		}
		if (n == Next::Failed) {
			return false;
		}
		if (e == 0) {
			av_frame_unref(f);
			encode_ns = now() - t1;
			return true;
		}
		if (e != AVERROR(EAGAIN)) {
			*why = words(e);
			return false;
		}
		if (std::chrono::steady_clock::now() > give_up) {
			*why = "the encoder does not answer";
			return false;
		}
		if (moved) {
			continue; // there is room now; a short sleep can last a whole frame on Windows
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

bool
VideoEncoder::flush(std::vector<EncodedFrame> *done, std::string *why)
{
	int e = avcodec_send_frame(p_->c, nullptr);
	if (e < 0 && e != AVERROR_EOF) {
		*why = words(e);
		return false;
	}
	const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (std::chrono::steady_clock::now() < give_up) {
		EncodedFrame out;
		switch (receive(&out, why)) {
		case Next::Got: done->push_back(std::move(out)); break;
		case Next::End: return true;
		case Next::Failed: return false;
		case Next::Later: std::this_thread::sleep_for(std::chrono::milliseconds(1)); break;
		}
	}
	*why = "the encoder does not answer";
	return false;
}

std::vector<uint8_t>
VideoEncoder::header() const
{
	const AVCodecContext *c = p_->c;
	return c->extradata_size > 0 ? std::vector<uint8_t>(c->extradata, c->extradata + c->extradata_size)
	                             : std::vector<uint8_t>();
}

bool
try_encoder(const EncoderChoice &choice, const VideoParams &v, std::string *why)
{
	VideoEncoder enc;
	if (!enc.open(choice, v, why)) {
		return false;
	}
	std::vector<uint8_t> y((size_t)v.width * v.height), uv((size_t)v.width * v.height / 2, 128);
	for (size_t i = 0; i < y.size(); i++) {
		y[i] = (uint8_t)(16 + i % v.width * 200 / v.width);
	}
	std::vector<EncodedFrame> out;
	const int64_t step = (int64_t)std::lround(90000 / std::max(1.0, v.fps));
	constexpr int kFrames = 5;
	for (int i = 0; i < kFrames; i++) {
		if (!enc.encode(y.data(), v.width, uv.data(), v.width, ColorSpace::Bt709Limited, i * step, &out, why)) {
			return false;
		}
	}
	if (!enc.flush(&out, why)) {
		return false;
	}
	if (out.empty() || !out[0].key) {
		*why = "it encodes nothing";
		return false;
	}
	for (size_t i = 1; i < out.size(); i++) {
		if (out[i].pts <= out[i - 1].pts) {
			*why = "its pictures come out of order"; // the file has no place for that
			return false;
		}
	}
	std::vector<std::vector<uint8_t>> sets;
	const std::vector<uint8_t> h = enc.header();
	collect_parameter_sets(choice.codec, h.data(), h.size(), &sets);
	collect_parameter_sets(choice.codec, out[0].data.data(), out[0].data.size(), &sets);
	if (decoder_config(choice.codec, sets).empty() ||
	    to_sample(choice.codec, out[0].data.data(), out[0].data.size()).empty()) {
		*why = "its pictures cannot be read";
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------

struct AudioEncoder::Impl
{
	AVCodecContext *c = nullptr;
	AVFrame *frame = nullptr;
	AVPacket *packet = nullptr;
	int64_t pts = 0;
	~Impl()
	{
		av_packet_free(&packet);
		av_frame_free(&frame);
		avcodec_free_context(&c);
	}
	bool
	send(AVFrame *f, std::vector<std::vector<uint8_t>> *done)
	{
		int e = avcodec_send_frame(c, f);
		if (e < 0) {
			return false;
		}
		while ((e = avcodec_receive_packet(c, packet)) >= 0) {
			done->emplace_back(packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
		return e == AVERROR(EAGAIN) || e == AVERROR_EOF;
	}
};

AudioEncoder::AudioEncoder() = default;
AudioEncoder::~AudioEncoder() = default;

void
AudioEncoder::close()
{
	p_.reset();
}

bool
AudioEncoder::open(int64_t bitrate, std::string *why)
{
	std::unique_ptr<Impl> p(new Impl);
	const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
	p->c = codec != nullptr ? avcodec_alloc_context3(codec) : nullptr;
	p->frame = av_frame_alloc();
	p->packet = av_packet_alloc();
	if (p->c == nullptr || p->frame == nullptr || p->packet == nullptr) {
		*why = "no AAC encoder";
		return false;
	}
	AVCodecContext *c = p->c;
	c->sample_fmt = AV_SAMPLE_FMT_FLTP;
	c->sample_rate = 48000;
	av_channel_layout_default(&c->ch_layout, 2);
	c->time_base = {1, 48000};
	c->bit_rate = std::min<int64_t>(320000, std::max<int64_t>(32000, bitrate));
	c->profile = AV_PROFILE_AAC_LOW;
	c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	const int e = avcodec_open2(c, codec, nullptr);
	if (e < 0) {
		*why = words(e);
		return false;
	}
	p->frame->format = c->sample_fmt;
	p->frame->sample_rate = c->sample_rate;
	p->frame->nb_samples = c->frame_size;
	av_channel_layout_copy(&p->frame->ch_layout, &c->ch_layout);
	if (av_frame_get_buffer(p->frame, 0) < 0) {
		*why = "out of memory";
		return false;
	}
	p_ = std::move(p);
	return true;
}

uint32_t
AudioEncoder::block() const
{
	return (uint32_t)p_->c->frame_size;
}

uint32_t
AudioEncoder::priming() const
{
	return (uint32_t)p_->c->initial_padding;
}

std::vector<uint8_t>
AudioEncoder::config() const
{
	return std::vector<uint8_t>(p_->c->extradata, p_->c->extradata + p_->c->extradata_size);
}

bool
AudioEncoder::encode(const float *s, std::vector<std::vector<uint8_t>> *done)
{
	AVFrame *f = p_->frame;
	if (av_frame_make_writable(f) < 0) {
		return false;
	}
	for (int ch = 0; ch < 2; ch++) {
		float *const o = (float *)f->data[ch];
		for (int i = 0; i < f->nb_samples; i++) {
			o[i] = std::max(-1.0f, std::min(1.0f, s[i * 2 + ch]));
		}
	}
	f->pts = p_->pts;
	p_->pts += f->nb_samples;
	return p_->send(f, done);
}

bool
AudioEncoder::flush(std::vector<std::vector<uint8_t>> *done)
{
	return p_->send(nullptr, done);
}

} // namespace desktop
} // namespace dxrcam
