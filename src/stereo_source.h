// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The seam between where a stereo pair comes from and everything that
 *         uses it (preview, convergence, later capture).
 *
 * What crosses it: "a rectified, unconverged stereo pair as two sampled images
 * + its rectified calibration + timestamps". Today the only source is the
 * runtime's RECTIFIED NV12 shared-memory stream (camera_stream.h +
 * nv12_pair_source.h). The planned replacement — RAW frames + calibration over
 * AHardwareBuffer with an in-app GPU rectification pass — implements the same
 * two calls and nothing downstream changes:
 *
 *  - prepare(): record whatever makes the newest pair sampleable (an upload
 *    today; an import + a rectify pass later) and describe it as two sampled
 *    images;
 *  - latest_luma(): the newest pair's luma for the convergence measurement
 *    (the CPU plane today; a small GPU-downsampled readback later).
 *
 * Geometry of the pair: rows aligned, parallel (a point at infinity has the
 * same x in both eyes), left lens = eye 0 as the camera reports it, NOT yet
 * turned upright or mirrored (view_math.h does that at sampling time).
 */

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>

namespace dxrcam {

//! Rectified pinhole model of the pair (XrStereoCameraCalibrationDXR with
//! output RECTIFIED): one focal length, one cy, a pure +x baseline.
struct RectifiedCalibration
{
	bool valid = false;
	uint32_t eye_w = 0, eye_h = 0; //!< the image these numbers describe
	float fx = 0, fy = 0;
	float cx_left = 0, cx_right = 0, cy = 0;
	float baseline_mm = 0;
	uint32_t generation = 0; //!< bumps when the runtime's rectification changed
};

struct StereoTimestamps
{
	uint64_t frame_index = 0;
	int64_t left_ns = 0;  //!< CLOCK_MONOTONIC; start of exposure when exposure_time
	int64_t right_ns = 0; //!< same clock; equal to left_ns when the source has one stamp per pair
	bool exposure_time = false;
};

enum class PixelKind : uint32_t
{
	Nv12 = 0, //!< plane0 = Y (R8), plane1 = interleaved CbCr (R8G8), BT.601 full range
	Rgba = 1, //!< plane0 = RGBA8, plane1 unused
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
};

struct RectifiedStereoPair
{
	PixelKind kind = PixelKind::Nv12;
	SampledEye eye[2];
	uint32_t eye_w = 0, eye_h = 0;
	RectifiedCalibration calib;
	StereoTimestamps time;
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
};

} // namespace dxrcam
