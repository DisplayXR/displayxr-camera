// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
// The cameras the app may open (camera_select.h): above all the ones it never
// may. The lists are what SDL's Media Foundation driver reported on a 3D
// laptop with a USB stereo camera (from displayxr-demo-mediaplayer's test).
#include "../../tests/check.h"
#include "camera_select.h"

using namespace dxrcam;

namespace {

constexpr uint32_t kNV12 = 1, kMJPG = 2, kYUY2 = 3;

CameraFormat
fmt(uint32_t f, int w, int h, int fps)
{
	CameraFormat c;
	c.sdl_format = f;
	c.w = w;
	c.h = h;
	c.fps_num = fps;
	c.mjpg = f == kMJPG;
	c.nv12 = f == kNV12;
	return c;
}

CameraDevice
dev(uint32_t id, const char *name, std::vector<CameraFormat> formats)
{
	CameraDevice d;
	d.id = id;
	d.name = name;
	d.denied = is_denied_camera_name(d.name, "");
	d.formats = std::move(formats);
	return d;
}

std::vector<CameraDevice>
laptop()
{
	return {
	    dev(11, "SpatialLabs Tracking Camera",
	        {fmt(kMJPG, 1280, 480, 60), fmt(kNV12, 1280, 480, 60), fmt(kYUY2, 640, 480, 30)}),
	    dev(12, "HD WebCam", {fmt(kNV12, 1280, 720, 30), fmt(kMJPG, 1280, 720, 30), fmt(kNV12, 640, 360, 30)}),
	    dev(13, "SpatialLabs Eyes",
	        {fmt(kNV12, 3840, 2160, 60), fmt(kMJPG, 3840, 2160, 60), fmt(kNV12, 3840, 2160, 30),
	         fmt(kMJPG, 3840, 2160, 30), fmt(kNV12, 3840, 2160, 30), fmt(kMJPG, 3840, 2160, 30)}),
	};
}

} // namespace

int
main()
{
	// The age of a picture on arrival.
#if defined(_WIN32)
	constexpr int64_t kEyes = 90000000LL;
#else
	constexpr int64_t kEyes = 120000000LL;
#endif
	CHECK(picture_delay_ns("SpatialLabs Eyes", nullptr) == kEyes);
	CHECK(picture_delay_ns("HD WebCam", nullptr) == 0 && picture_delay_ns("", "") == 0);
	CHECK(picture_delay_ns("SpatialLabs Eyes", "0") == 0 && picture_delay_ns("HD WebCam", "87.5") == 87500000LL);
	CHECK(picture_delay_ns("SpatialLabs Eyes", "-1") == kEyes && picture_delay_ns("HD WebCam", "9x") == 0);

	// When a picture was taken: steady although it arrives late, whatever the system's clock starts at.
	{
		const int64_t ms = 1000000;
		FrameClock k;
		k.stamp(0, 900000 * ms); // a first frame without a real time
		int64_t last = 0;
		for (int i = 0; i < 100; i++) {
			const int64_t taken = (1000000 + i * 33) * ms;
			const int64_t late = i == 3 ? 0 : (i * 37 % 200) * ms; // the fastest is the fourth
			const int64_t t = k.stamp(taken - 777777 * ms, taken + 38 * ms + late);
			CHECK(t > last);
			CHECK(i < 3 || t == taken + 38 * ms);
			last = t;
		}
	}

	// The newest picture keeps its own time, though the ask that finds none sets the time to 0 (SDL does).
	for (int waiting = 0; waiting <= 3; waiting++) {
		int pictures[3] = {}, next = 0, given_back = 0;
		uint64_t t = 99;
		const int *f = newest_frame<int>(
		    [&](uint64_t *time) -> int * {
			    *time = next < waiting ? (uint64_t)(1000 + next) : 0;
			    return next < waiting ? &pictures[next++] : nullptr;
		    },
		    [&](int *) { given_back++; }, &t);
		CHECK(f == (waiting == 0 ? nullptr : &pictures[waiting - 1]));
		CHECK(t == (waiting == 0 ? 0u : (uint64_t)(999 + waiting)));
		CHECK(given_back == (waiting == 0 ? 0 : waiting - 1));
	}

	// The deny list.
	for (const char *n : {"SpatialLabs Tracking Camera", "SPATIALLABS TRACKING CAMERA", "spatiallabs tracking camera",
	                      "Integrated IR Camera", "HD IR-Webcam", "Camera IR", "Infrared Sensor", "Intel RealSense Depth"}) {
		CHECK(is_denied_camera_name(n, ""));
	}
	for (const char *n : {"SpatialLabs Eyes", "HD WebCam", "MacBook Air Camera", "USB Stereo Camera"}) {
		CHECK(!is_denied_camera_name(n, ""));
	}
	CHECK(is_denied_camera_name("Vendor HeadCam", "foo; headcam ;"));
	CHECK(is_denied_camera_name("Vendor HeadCam", "HEADCAM"));
	CHECK(!is_denied_camera_name("HD WebCam", ";;  ;"));

	// No selector reaches a denied camera.
	const std::vector<CameraDevice> devs = laptop();
	CHECK(devs[0].denied && !devs[1].denied && !devs[2].denied);
	CHECK(select_camera(devs, "Tracking", "") == -1);
	CHECK(select_camera(devs, "SpatialLabs Tracking Camera", "") == -1); // its exact name
	CHECK(select_camera(devs, "", "SpatialLabs Tracking Camera") == 2);  // an old settings file naming it
	CHECK(select_camera(devs, "spatiallabs", "") == 2);
	CHECK(select_camera({devs[0]}, "0", "") == -1);
	CHECK(select_camera({devs[0]}, "", "") == -1);
	CHECK(default_camera({devs[0]}, devs[0].name) == -1);

	// The others.
	CHECK(select_camera(devs, "webcam", "") == 1);
	CHECK(select_camera(devs, "AUTO", "") == 2);
	CHECK(select_camera(devs, "0", "") == 1);
	CHECK(select_camera(devs, "1", "") == 2);
	CHECK(select_camera(devs, "2", "") == -1);
	CHECK(select_camera(devs, "nonesuch", "") == -1);
	CHECK(select_camera({}, "auto", "") == -1);
	CHECK(default_camera(devs, "HD WebCam") == 1);           // the user chose it before
	CHECK(default_camera({devs[0], devs[1]}, "") == -1);     // a plain webcam is never opened by itself
	CHECK(default_camera({devs[1], dev(20, "USB Camera", {fmt(kNV12, 2560, 720, 30)})}, "") == 1); // full side by side

	// Formats.
	CameraFormat f;
	CHECK(choose_format(devs[2], 0, &f) && f.nv12 && f.w == 3840 && f.h == 2160 && format_fps(f) == 60);
	CHECK(choose_format(devs[2], 30, &f) && f.nv12 && format_fps(f) == 30);
	CHECK(choose_format(devs[1], 0, &f) && f.w == 1280 && f.nv12);
	CHECK(!choose_format(dev(30, "MJPG", {fmt(kMJPG, 3840, 2160, 30)}), 0, &f));
	CHECK(choose_format(dev(31, "YUY2", {fmt(kMJPG, 1920, 1080, 30), fmt(kYUY2, 1920, 1080, 30)}), 0, &f) && !f.mjpg);
	const CameraDevice fast = dev(32, "fast", {fmt(kNV12, 1280, 720, 120), fmt(kNV12, 1280, 720, 60)});
	CHECK(choose_format(fast, 0, &f) && format_fps(f) == 60);
	CHECK(choose_format(fast, 120, &f) && format_fps(f) == 120);
	CameraFormat ntsc = fmt(kNV12, 1920, 1080, 30000);
	ntsc.fps_den = 1001;
	CHECK(format_fps(ntsc) == 30);

	CHECK(classify_open_error("Couldn't activate: (0x80070005) Access is denied.") == OpenFailure::Denied);
	CHECK(classify_open_error("0xC00D3EA3") == OpenFailure::InUse);
	CHECK(classify_open_error("something else") == OpenFailure::Other);
	return CHECK_DONE();
}
