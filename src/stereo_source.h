// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The seam between where a stereo pair comes from and everything that
 *         uses it (preview, convergence, later capture).
 *
 * What crosses it: "a rectified, unconverged stereo pair as two sampled images
 * + its rectified calibration + timestamps". Two sources implement it:
 *
 *  - Nv12PairSource (nv12_pair_source.h): the runtime's RECTIFIED NV12 stream
 *    (a v7 runtime, or the fallback), uploaded as is;
 *  - GpuPairSource (gpu_pair_source.h, spec v9): RAW frames delivered as
 *    hardware buffers, imported and sampled where they are (no CPU copy);
 *  - RawPairSource (raw_pair_source.h, spec v8): RAW frames + the RAW
 *    calibration, rectified by the app in one GPU pass (stereo_rectify.h,
 *    shaders/rectify.frag) into an RGBA intermediate pair at stream size.
 *
 * AutoPairSource picks per frame. The two calls:
 *
 *  - prepare(): record whatever makes the newest pair sampleable (an upload,
 *    plus the rectify pass on the RAW path) and describe it as two sampled
 *    images;
 *  - latest_luma(): the newest pair's rectified luma for the convergence
 *    measurement (the CPU plane of a rectified frame; on the RAW path a small
 *    pair remapped on the CPU from the RAW Y plane through the same
 *    rectification: a GPU read-back measured far too slow on the tablet).
 *
 * Geometry of the pair: rows aligned, parallel (a point at infinity has the
 * same x in both eyes), left lens = eye 0 as the camera reports it, NOT yet
 * turned upright or mirrored (view_math.h does that at sampling time).
 */

#pragma once

#include "camera_types.h"
#include "stereo_rectify.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>

namespace dxrcam {

enum class PixelKind : uint32_t
{
	Nv12 = 0, //!< plane0 = Y (R8), plane1 = interleaved CbCr (R8G8), BT.601 full range
	Rgba = 1, //!< plane0 = RGBA8, plane1 unused
	//! plane0 / plane1 = the RAW pair's Y / CbCr, NOT rectified: the consumer
	//! rectifies as it samples (RectifiedStereoPair::rect, shaders/rectify_map.glsl).
	//! One resample from the lens pixels to the screen, no intermediate.
	Nv12Raw = 2,
	//! plane0 = Y (R8), plane1 = CbCr (R8G8) of a decoded CLIP (the Review
	//! screen): BT.709 limited range, as the encoder wrote it (FORMAT.md §3.1).
	Nv12Video = 3,
	//! plane0 = an imported hardware buffer sampled through a Y'CbCr conversion
	//! (RectifiedStereoPair::ycbcr_sampler, immutable): reads as RGB, like Rgba.
	External = 4,
	//! A RAW camera frame delivered as hardware buffers (spec v9 §5.10): eye e
	//! is its OWN imported buffer, sampled through the Y'CbCr sampler like
	//! External. The consumer rectifies as it samples (rect, like Nv12Raw), then
	//! maps the published-eye point into the buffer (SampledEye::buf_a, the
	//! eyeRect + eyeRotation of the frame) and clamps to SampledEye::lo / hi.
	ExternalRaw = 5,
};

//! One eye of the pair as something a fragment shader can sample.
struct SampledEye
{
	VkImageView plane0 = VK_NULL_HANDLE;
	VkImageView plane1 = VK_NULL_HANDLE;
	//! The eye's rectangle inside its images, normalised (a side-by-side source
	//! shares one image between both eyes: x offset 0 / 0.5, width 0.5).
	float uv_offset[2] = {0, 0};
	float uv_scale[2] = {1, 1};
	//! ExternalRaw: published-eye UV -> buffer UV (u = a0 x + a1 y + a2, v = a3 x + a4 y + a5)
	//! and the box the filter stays inside (gpu_frames.h EyeBufferMap).
	float buf_a[6] = {1, 0, 0, 0, 1, 0};
	float lo[2] = {0, 0}, hi[2] = {1, 1};
};

struct RectifiedStereoPair
{
	PixelKind kind = PixelKind::Nv12;
	SampledEye eye[2];
	uint32_t eye_w = 0, eye_h = 0;
	RectifiedCalibration calib;
	StereoTimestamps time;
	RectifyUniforms rect = {}; //!< Nv12Raw: the map from rectified pixels to the raw ones
	//! The stream these pixels came from. The preview takes facing, turn,
	//! size and convergence from HERE, never from the camera's current state.
	StreamIdentity id;
	//! External: the sampler plane0 must be read with (the renderer's second layout).
	VkSampler ycbcr_sampler = VK_NULL_HANDLE;
	//! ... and its generation: a new conversion is a new number even when the
	//! driver hands back a handle value it used before.
	uint64_t ycbcr_gen = 0;
	//! Not a live picture: the last frame of a stream that was closed to open
	//! another one (CameraStream::held()), kept on screen meanwhile. Shown
	//! dimmed and flat; never measured, photographed or recorded.
	bool held = false;
};

//! Luma of both eyes of one pair, kept alive by @ref keepalive.
struct LumaPair
{
	std::shared_ptr<const void> keepalive;
	const uint8_t *left = nullptr;  //!< row 0, column 0 of the left eye
	const uint8_t *right = nullptr; //!< row 0, column 0 of the right eye
	uint32_t pitch = 0;             //!< bytes between rows (both eyes)
	uint32_t eye_w = 0, eye_h = 0;
	uint64_t frame_index = 0;
	uint64_t stream_generation = 0; //!< changes with every new stream (another camera, a reopen)
};

class StereoPairSource
{
public:
	virtual ~StereoPairSource() = default;

	/*!
	 * Record into @p cmd whatever makes the newest pair sampleable and describe
	 * it. @p slot is the frame-in-flight index (staging is per slot). Returns
	 * false while there is no pair yet. When nothing changed since the previous
	 * call it records nothing and returns the same pair.
	 */
	virtual bool
	prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out) = 0;

	//! The newest pair's luma (CPU), or an empty LumaPair.
	virtual LumaPair
	latest_luma() = 0;

	//! The last luma latest_luma() produced, without computing anything (any
	//! thread, e.g. a debug dump on the render thread).
	virtual LumaPair
	cached_luma()
	{
		return latest_luma();
	}
};

} // namespace dxrcam
