// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// macOS: descriptors and class GET requests through IOKit's USB user client,
// which needs no driver, no admin rights and does not take the device from the
// system camera driver. Streaming through AVFoundation.
#include "platform.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/usb/IOUSBLib.h>

#include <cstdio>
#include <cstring>
#include <map>

namespace uvcprobe {
namespace {

using UsbDevice = IOUSBDeviceInterface500;
using UsbInterface = IOUSBInterfaceInterface500;

std::string
ioError(IOReturn r)
{
	const char *s = "";
	switch (r) {
	case kIOReturnExclusiveAccess: s = "in use by another driver (exclusive access)"; break;
	case kIOReturnNotOpen: s = "macOS wants the device opened first"; break;
	case kIOReturnNotPermitted: s = "not permitted"; break;
	case kIOReturnNotPrivileged: s = "not privileged"; break;
	case kIOUSBPipeStalled: s = "the camera rejected the request (stall)"; break;
	case kIOUSBTransactionTimeout: s = "timed out"; break;
	case kIOReturnNoDevice: s = "device gone"; break;
	case kIOReturnNotResponding: s = "not responding"; break;
	case kIOReturnAborted: s = "aborted"; break;
	default: s = "error"; break;
	}
	char b[128];
	snprintf(b, sizeof b, "%s [0x%08x]", s, unsigned(r));
	return b;
}

long long
numberProp(io_registry_entry_t e, CFStringRef key)
{
	long long v = -1;
	CFTypeRef p = IORegistryEntryCreateCFProperty(e, key, kCFAllocatorDefault, 0);
	if (p && CFGetTypeID(p) == CFNumberGetTypeID()) {
		CFNumberGetValue((CFNumberRef)p, kCFNumberLongLongType, &v);
	}
	if (p) {
		CFRelease(p);
	}
	return v;
}

std::string
stringProp(io_registry_entry_t e, CFStringRef key)
{
	std::string s;
	CFTypeRef p = IORegistryEntryCreateCFProperty(e, key, kCFAllocatorDefault, 0);
	if (p && CFGetTypeID(p) == CFStringGetTypeID()) {
		s = [(__bridge NSString *)p UTF8String] ?: "";
	}
	if (p) {
		CFRelease(p);
	}
	return s;
}

std::string
locationText(long long v)
{
	char b[24];
	snprintf(b, sizeof b, "0x%08llx", v);
	return b;
}

void
addName(std::vector<std::string> &v, const std::string &s)
{
	if (s.empty() || s.rfind("IOUSBHostInterface", 0) == 0) {
		return;
	}
	for (const std::string &x : v) {
		if (x == s) {
			return;
		}
	}
	v.push_back(s);
}

template <class F>
void
forEachChild(io_registry_entry_t parent, F f)
{
	io_iterator_t it = 0;
	if (IORegistryEntryGetChildIterator(parent, kIOServicePlane, &it) != KERN_SUCCESS) {
		return;
	}
	while (io_registry_entry_t c = IOIteratorNext(it)) {
		f(c);
		IOObjectRelease(c);
	}
	IOObjectRelease(it);
}

NSArray<AVCaptureDevice *> *
avDevices(AVMediaType media)
{
	NSMutableArray *types = [NSMutableArray array];
	if (media == AVMediaTypeVideo) {
		[types addObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
		if (@available(macOS 14.0, *)) {
			[types addObject:AVCaptureDeviceTypeExternal];
		} else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			[types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
		}
	} else {
		if (@available(macOS 14.0, *)) {
			[types addObject:AVCaptureDeviceTypeMicrophone];
		} else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			[types addObject:AVCaptureDeviceTypeBuiltInMicrophone];
			[types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
		}
	}
	return [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
	                                                             mediaType:media
	                                                              position:AVCaptureDevicePositionUnspecified]
	    .devices;
}

// USB cameras: modelID "UVC Camera VendorID_1843 ProductID_282".
bool
isCamera(AVCaptureDevice *a, const Device &d)
{
	int v = -1, p = -1;
	NSRange r = [a.modelID rangeOfString:@"VendorID_"];
	if (r.location == NSNotFound) {
		return false;
	}
	if (sscanf([a.modelID substringFromIndex:r.location].UTF8String, "VendorID_%d ProductID_%d", &v, &p) != 2) {
		return false;
	}
	return v == d.vid && p == d.pid;
}

// uniqueID of a USB camera is "0x" + location + vid + pid.
bool
atLocation(AVCaptureDevice *a, const Device &d)
{
	unsigned long long loc = strtoull(d.location.c_str(), nullptr, 16);
	char want[48];
	snprintf(want, sizeof want, "0x%llx%04x%04x", loc, d.vid, d.pid);
	return [a.uniqueID caseInsensitiveCompare:@(want)] == NSOrderedSame;
}

io_service_t
findService(const Device &d)
{
	io_iterator_t it = 0;
	io_service_t found = 0;
	if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOUSBHostDevice"), &it) != KERN_SUCCESS) {
		return 0;
	}
	while (io_service_t s = IOIteratorNext(it)) {
		if (!found && numberProp(s, CFSTR("idVendor")) == d.vid && numberProp(s, CFSTR("idProduct")) == d.pid &&
		    locationText(numberProp(s, CFSTR("locationID"))) == d.location) {
			found = s;
		} else {
			IOObjectRelease(s);
		}
	}
	IOObjectRelease(it);
	return found;
}

template <class T>
T **
makePlugin(io_service_t s, CFUUIDRef clientType, CFUUIDRef iid)
{
	IOCFPlugInInterface **plug = nullptr;
	SInt32 score = 0;
	if (IOCreatePlugInInterfaceForService(s, clientType, kIOCFPlugInInterfaceID, &plug, &score) != KERN_SUCCESS || !plug) {
		return nullptr;
	}
	T **out = nullptr;
	(*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(iid), (LPVOID *)&out);
	IODestroyPlugInInterface(plug);
	return out;
}

UsbDevice **
makeDevice(const Device &d)
{
	io_service_t s = findService(d);
	if (!s) {
		return nullptr;
	}
	UsbDevice **u = makePlugin<UsbDevice>(s, kIOUSBDeviceUserClientTypeID, kIOUSBDeviceInterfaceID500);
	IOObjectRelease(s);
	return u;
}

//! The USB interface @p number of @p d, not opened.
UsbInterface **
makeInterface(const Device &d, int number)
{
	io_service_t s = findService(d);
	UsbInterface **out = nullptr;
	if (!s) {
		return nullptr;
	}
	forEachChild(s, [&](io_registry_entry_t c) {
		if (!out && IOObjectConformsTo(c, "IOUSBHostInterface") && numberProp(c, CFSTR("bInterfaceNumber")) == number) {
			out = makePlugin<UsbInterface>(c, kIOUSBInterfaceUserClientTypeID, kIOUSBInterfaceInterfaceID500);
		}
	});
	IOObjectRelease(s);
	return out;
}

IOReturn
request(UsbDevice **u, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, void *data)
{
	IOUSBDevRequestTO r = {};
	r.bmRequestType = type;
	r.bRequest = req;
	r.wValue = value;
	r.wIndex = index;
	r.wLength = len;
	r.pData = data;
	r.noDataTimeout = 1000;
	r.completionTimeout = 1000;
	IOReturn e = (*u)->DeviceRequestTO(u, &r);
	if (e == kIOReturnSuccess && r.wLenDone != len && (type & 0x80)) {
		return kIOReturnUnderrun;
	}
	return e;
}

//! Class requests on the control pipe, shared with the system camera driver.
struct MacTransport {
	UsbDevice **dev = nullptr;
	const Device *d = nullptr;
	std::map<int, UsbInterface **> ifs;

	explicit MacTransport(const Device &device) : dev(makeDevice(device)), d(&device) {}
	~MacTransport()
	{
		for (auto &i : ifs) {
			if (i.second) {
				(*i.second)->Release(i.second);
			}
		}
		if (dev) {
			(*dev)->Release(dev);
		}
	}
	MacTransport(const MacTransport &) = delete;

	std::string
	operator()(const ControlRequest &q, uint8_t *data)
	{
		if (!dev) {
			return "device not reachable";
		}
		IOReturn e = request(dev, q.requestType, q.request, q.value, q.index, q.length, data);
		if (e == kIOReturnSuccess) {
			return "";
		}
		if (e == kIOReturnNotOpen || e == kIOReturnExclusiveAccess || e == kIOReturnNotPermitted) {
			// Same request, addressed through the interface instead.
			int n = q.index & 0xFF;
			if (!ifs.count(n)) {
				ifs[n] = makeInterface(*d, n);
			}
			if (UsbInterface **i = ifs[n]) {
				IOUSBDevRequestTO r = {};
				r.bmRequestType = q.requestType;
				r.bRequest = q.request;
				r.wValue = q.value;
				r.wIndex = q.index;
				r.wLength = q.length;
				r.pData = data;
				r.noDataTimeout = r.completionTimeout = 1000;
				IOReturn e2 = (*i)->ControlRequestTO(i, 0, &r);
				if (e2 == kIOReturnSuccess) {
					return "";
				}
				return ioError(e2);
			}
		}
		return ioError(e);
	}
};

ControlTransport
asTransport(MacTransport &t)
{
	return [&t](const ControlRequest &q, uint8_t *data) { return t(q, data); };
}

std::string
fourcc(FourCharCode c)
{
	char s[5] = {char(c >> 24), char(c >> 16), char(c >> 8), char(c), 0};
	for (int i = 0; i < 4; i++) {
		if (s[i] < 0x20 || s[i] > 0x7e) {
			s[i] = '?';
		}
	}
	return s;
}

bool
isMjpeg(FourCharCode c)
{
	return c == kCMVideoCodecType_JPEG || c == kCMVideoCodecType_JPEG_OpenDML || c == 'mjpg' || c == 'MJPG';
}

void
handleVideo(CMSampleBufferRef sb, Recorder &rec)
{
	double t = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sb));
	if (!(t == t)) {
		return;
	}
	if (CVImageBufferRef pb = CMSampleBufferGetImageBuffer(sb)) {
		CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
		int w = int(CVPixelBufferGetWidth(pb)), h = int(CVPixelBufferGetHeight(pb));
		OSType f = CVPixelBufferGetPixelFormatType(pb);
		if (f == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || f == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
			rec.raw(PixelLayout::Nv12, w, h, (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0),
			        CVPixelBufferGetBytesPerRowOfPlane(pb, 0), (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1),
			        CVPixelBufferGetBytesPerRowOfPlane(pb, 1), t);
		} else if (f == kCVPixelFormatType_422YpCbCr8 || f == kCVPixelFormatType_422YpCbCr8_yuvs) {
			rec.raw(f == kCVPixelFormatType_422YpCbCr8 ? PixelLayout::Uyvy : PixelLayout::Yuy2, w, h,
			        (const uint8_t *)CVPixelBufferGetBaseAddress(pb), CVPixelBufferGetBytesPerRow(pb), nullptr, 0, t);
		}
		CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
		return;
	}
	CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
	size_t n = bb ? CMBlockBufferGetDataLength(bb) : 0;
	if (n) {
		Bytes b(n);
		if (CMBlockBufferCopyDataBytes(bb, 0, n, b.data()) == noErr) {
			rec.jpeg(b.data(), n, t);
		}
	}
}

void
handleAudio(CMSampleBufferRef sb, AudioStats &a)
{
	CMFormatDescriptionRef f = CMSampleBufferGetFormatDescription(sb);
	const AudioStreamBasicDescription *d = f ? CMAudioFormatDescriptionGetStreamBasicDescription(f) : nullptr;
	CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
	if (!d || !bb || !(d->mFormatFlags & kAudioFormatFlagIsFloat) || d->mBitsPerChannel != 32 ||
	    (d->mFormatFlags & kAudioFormatFlagIsNonInterleaved) || d->mChannelsPerFrame == 0) {
		return;
	}
	std::vector<float> v(CMBlockBufferGetDataLength(bb) / 4);
	if (v.empty() || CMBlockBufferCopyDataBytes(bb, 0, v.size() * 4, v.data()) != noErr) {
		return;
	}
	if (!a.channels) {
		a.rate = d->mSampleRate;
		a.channels = int(d->mChannelsPerFrame);
	}
	if (a.channels == int(d->mChannelsPerFrame)) {
		a.add(v.data(), v.size() / d->mChannelsPerFrame);
	}
}

bool
allowed(AVMediaType media, const char *what)
{
	AVAuthorizationStatus s = [AVCaptureDevice authorizationStatusForMediaType:media];
	if (s == AVAuthorizationStatusNotDetermined) {
		printf("macOS is asking for %s permission: click Allow\n", what);
		__block BOOL ok = NO;
		dispatch_semaphore_t sem = dispatch_semaphore_create(0);
		[AVCaptureDevice requestAccessForMediaType:media
		                         completionHandler:^(BOOL g) {
			                         ok = g;
			                         dispatch_semaphore_signal(sem);
		                         }];
		dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
		return ok;
	}
	if (s != AVAuthorizationStatusAuthorized) {
		fprintf(stderr,
		        "No %s permission. System Settings > Privacy & Security > %s: turn it on for the terminal app, then restart "
		        "the terminal.\n",
		        what, what);
		return false;
	}
	return true;
}

} // namespace
} // namespace uvcprobe

@interface ProbeDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate, AVCaptureAudioDataOutputSampleBufferDelegate>
@property(nonatomic) uvcprobe::Recorder *recorder;
@property(nonatomic) uvcprobe::AudioStats *audio;
@property(nonatomic) std::atomic<size_t> *dropped;
@property(nonatomic, weak) AVCaptureOutput *audioOutput;
@end
@implementation ProbeDelegate
- (void)captureOutput:(AVCaptureOutput *)output
    didOutputSampleBuffer:(CMSampleBufferRef)sb
           fromConnection:(AVCaptureConnection *)connection
{
	if (output == self.audioOutput) {
		uvcprobe::handleAudio(sb, *self.audio);
	} else {
		// With sound in the session, macOS gives the first pictures times near 0, not on the host's clock.
		double t = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sb));
		if (fabs(CMTimeGetSeconds(CMClockGetTime(CMClockGetHostTimeClock())) - t) < 10) {
			uvcprobe::handleVideo(sb, *self.recorder);
		}
	}
}
- (void)captureOutput:(AVCaptureOutput *)output
    didDropSampleBuffer:(CMSampleBufferRef)sb
         fromConnection:(AVCaptureConnection *)connection
{
	(*self.dropped)++;
}
@end

namespace uvcprobe {

std::vector<Device>
listDevices()
{
	std::vector<Device> out;
	@autoreleasepool {
		NSArray<AVCaptureDevice *> *cams = avDevices(AVMediaTypeVideo);
		io_iterator_t it = 0;
		if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOUSBHostDevice"), &it) != KERN_SUCCESS) {
			return out;
		}
		while (io_service_t s = IOIteratorNext(it)) {
			Device d;
			d.vid = uint16_t(numberProp(s, CFSTR("idVendor")));
			d.pid = uint16_t(numberProp(s, CFSTR("idProduct")));
			d.location = locationText(numberProp(s, CFSTR("locationID")));
			double bps = double(numberProp(s, CFSTR("UsbLinkSpeed")));
			char sp[24];
			snprintf(sp, sizeof sp, "%g Mb/s", bps / 1e6);
			d.speed = bps > 0 ? sp : "speed?";
			addName(d.names, stringProp(s, CFSTR("USB Product Name")));
			io_name_t n;
			if (IORegistryEntryGetName(s, n) == KERN_SUCCESS) {
				addName(d.names, n);
			}
			forEachChild(s, [&](io_registry_entry_t c) {
				if (!IOObjectConformsTo(c, "IOUSBHostInterface")) {
					return;
				}
				d.video = d.video || numberProp(c, CFSTR("bInterfaceClass")) == 0x0E;
				addName(d.names, stringProp(c, CFSTR("kUSBString")));
				io_name_t cn;
				if (IORegistryEntryGetName(c, cn) == KERN_SUCCESS) {
					addName(d.names, cn);
				}
			});
			for (AVCaptureDevice *a in cams) {
				if (isCamera(a, d)) {
					addName(d.names, a.localizedName.UTF8String);
				}
			}
			IOObjectRelease(s);
			out.push_back(d);
		}
		IOObjectRelease(it);
	}
	return out;
}

void
listExtra()
{
	@autoreleasepool {
		printf("Cameras macOS offers to apps (names only; built-in ones cannot be picked by this tool):\n");
		for (AVCaptureDevice *a in avDevices(AVMediaTypeVideo)) {
			printf("  %s  (%s)\n", a.localizedName.UTF8String, a.modelID.UTF8String);
		}
	}
}

bool
readDescriptors(const Device &d, Bytes &device, std::vector<Bytes> &configs, std::vector<std::string> &notes)
{
	UsbDevice **u = makeDevice(d);
	if (!u) {
		notes.push_back("macOS gave no access to this USB device");
		return false;
	}
	device.assign(18, 0);
	IOReturn e = request(u, 0x80, 6, 0x0100, 0, 18, device.data()); // GET_DESCRIPTOR, standard and read-only
	if (e != kIOReturnSuccess) {
		notes.push_back("device descriptor rebuilt from the system registry: " + ioError(e));
		io_service_t s = findService(d);
		auto p = [&](CFStringRef k) { return uint16_t(std::max(0ll, numberProp(s, k))); };
		uint16_t usb = p(CFSTR("bcdUSB")), rel = p(CFSTR("bcdDevice"));
		device = {18,
		          1,
		          uint8_t(usb),
		          uint8_t(usb >> 8),
		          uint8_t(p(CFSTR("bDeviceClass"))),
		          uint8_t(p(CFSTR("bDeviceSubClass"))),
		          uint8_t(p(CFSTR("bDeviceProtocol"))),
		          uint8_t(p(CFSTR("bMaxPacketSize0"))),
		          uint8_t(d.vid),
		          uint8_t(d.vid >> 8),
		          uint8_t(d.pid),
		          uint8_t(d.pid >> 8),
		          uint8_t(rel),
		          uint8_t(rel >> 8),
		          uint8_t(p(CFSTR("iManufacturer"))),
		          uint8_t(p(CFSTR("iProduct"))),
		          0,
		          uint8_t(p(CFSTR("bNumConfigurations")))};
		if (s) {
			IOObjectRelease(s);
		}
	}
	UInt8 n = 0;
	(*u)->GetNumberOfConfigurations(u, &n);
	for (UInt8 i = 0; i < n; i++) {
		IOUSBConfigurationDescriptorPtr c = nullptr;
		e = (*u)->GetConfigurationDescriptorPtr(u, i, &c);
		if (e != kIOReturnSuccess || !c) {
			notes.push_back("configuration " + std::to_string(i) + ": " + ioError(e));
			continue;
		}
		const uint8_t *p = (const uint8_t *)c;
		configs.emplace_back(p, p + (p[2] | p[3] << 8)); // the system's cached copy, wTotalLength long
	}
	(*u)->Release(u);
	return !configs.empty();
}

int
runControls(const Device &d, const Decoded &dec, const Options &o)
{
	MacTransport t(d);
	ControlTransport tr = asTransport(t);
	printControls(readControls(dec, tr));
	printExtensionControls(dec, tr, o.xuRead);
	@autoreleasepool {
		for (AVCaptureDevice *a in avDevices(AVMediaTypeVideo)) {
			if (!isCamera(a, d) || !atLocation(a, d)) {
				continue;
			}
			printf("What macOS itself offers apps for this camera (AVFoundation):\n");
			printf("  exposure: locked %d, auto once %d, auto %d\n", [a isExposureModeSupported:AVCaptureExposureModeLocked],
			       [a isExposureModeSupported:AVCaptureExposureModeAutoExpose],
			       [a isExposureModeSupported:AVCaptureExposureModeContinuousAutoExposure]);
			printf("  focus: locked %d, auto once %d, auto %d\n", [a isFocusModeSupported:AVCaptureFocusModeLocked],
			       [a isFocusModeSupported:AVCaptureFocusModeAutoFocus],
			       [a isFocusModeSupported:AVCaptureFocusModeContinuousAutoFocus]);
			printf("  white balance: locked %d, auto %d\n",
			       [a isWhiteBalanceModeSupported:AVCaptureWhiteBalanceModeLocked],
			       [a isWhiteBalanceModeSupported:AVCaptureWhiteBalanceModeContinuousAutoWhiteBalance]);
		}
	}
	return 0;
}

int
runSet(const Device &d, const Decoded &dec, const Options &o)
{
	MacTransport t(d);
	return setStandard(dec, asTransport(t), o.sets, o.keep, [&] { holdForUser(o.seconds); });
}

int
runStream(const Device &d, const Options &o)
{
	@autoreleasepool {
		AVCaptureDevice *cam = nil;
		int matches = 0;
		for (AVCaptureDevice *a in avDevices(AVMediaTypeVideo)) {
			if (isCamera(a, d)) {
				matches++;
				cam = (!cam || atLocation(a, d)) ? a : cam;
			}
		}
		if (!cam || (matches > 1 && !atLocation(cam, d))) {
			fprintf(stderr, "macOS does not offer this USB device as a camera\n");
			return 4;
		}
		std::string why = refusalReason(d.vid, d.pid, {cam.localizedName.UTF8String});
		if (!why.empty()) {
			fprintf(stderr, "REFUSED: %s\n", why.c_str());
			return 3;
		}
		if (!allowed(AVMediaTypeVideo, "Camera")) {
			return 4;
		}

		AVCaptureDeviceFormat *best = nil;
		AVFrameRateRange *bestRange = nil;
		double bestScore = -1;
		printf("formats macOS offers:\n");
		for (AVCaptureDeviceFormat *f in cam.formats) {
			CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(f.formatDescription);
			FourCharCode sub = CMFormatDescriptionGetMediaSubType(f.formatDescription);
			for (AVFrameRateRange *r in f.videoSupportedFrameRateRanges) {
				printf("  %dx%d '%s' %.2f to %.2f fps\n", dim.width, dim.height, fourcc(sub).c_str(), r.minFrameRate,
				       r.maxFrameRate);
				if ((o.width && dim.width != o.width) || (o.height && dim.height != o.height) ||
				    (o.fps > 0 && (o.fps < r.minFrameRate - 0.05 || o.fps > r.maxFrameRate + 0.05))) {
					continue;
				}
				double score = double(dim.width) * dim.height * 1000 + r.maxFrameRate + (isMjpeg(sub) ? 0.5 : 0);
				if (score > bestScore) {
					bestScore = score;
					best = f;
					bestRange = r;
				}
			}
		}
		if (!best) {
			fprintf(stderr, "no format matches --width/--height/--fps\n");
			return 2;
		}

		NSError *err = nil;
		AVCaptureDeviceInput *in = [AVCaptureDeviceInput deviceInputWithDevice:cam error:&err];
		AVCaptureSession *session = [[AVCaptureSession alloc] init];
		AVCaptureVideoDataOutput *out = [[AVCaptureVideoDataOutput alloc] init];
		if (!in || ![session canAddInput:in] || ![session canAddOutput:out]) {
			fprintf(stderr, "cannot open the camera: %s\n", err ? err.localizedDescription.UTF8String : "busy");
			return 4;
		}
		Recorder rec(o.seconds > 0 ? o.seconds : 10, o.out);
		AudioStats audio;
		std::atomic<size_t> dropped{0};
		ProbeDelegate *del = [[ProbeDelegate alloc] init];
		del.recorder = &rec;
		del.audio = &audio;
		del.dropped = &dropped;
		dispatch_queue_t q = dispatch_queue_create("uvc_probe.video", DISPATCH_QUEUE_SERIAL);
		dispatch_queue_t aq = dispatch_queue_create("uvc_probe.audio", DISPATCH_QUEUE_SERIAL);

		[session beginConfiguration];
		[session addInput:in];
		[session addOutput:out];
		out.alwaysDiscardsLateVideoFrames = NO;
		// Empty settings = "as the device delivers it": the only chance to get the JPEG bytes.
		out.videoSettings = @{};
		[out setSampleBufferDelegate:del queue:q];

		AVCaptureAudioDataOutput *aout = nil;
		bool haveAudio = false;
		if (o.audio) {
			char want[16];
			snprintf(want, sizeof want, "%04X:%04X", d.vid, d.pid);
			AVCaptureDevice *mic = nil;
			for (AVCaptureDevice *a in avDevices(AVMediaTypeAudio)) {
				if ([a.modelID rangeOfString:@(want) options:NSCaseInsensitiveSearch].location != NSNotFound) {
					mic = a;
				}
			}
			AVCaptureDeviceInput *ain = nil;
			if (!mic) {
				printf("audio: no microphone of this USB device found\n");
			} else if (allowed(AVMediaTypeAudio, "Microphone")) {
				ain = [AVCaptureDeviceInput deviceInputWithDevice:mic error:&err];
				aout = [[AVCaptureAudioDataOutput alloc] init];
			}
			if (ain && [session canAddInput:ain] && [session canAddOutput:aout]) {
				const AudioStreamBasicDescription *b =
				    CMAudioFormatDescriptionGetStreamBasicDescription(mic.activeFormat.formatDescription);
				[session addInput:ain];
				[session addOutput:aout];
				del.audioOutput = aout;
				NSMutableDictionary *as = [@{
					AVFormatIDKey : @(kAudioFormatLinearPCM),
					AVLinearPCMBitDepthKey : @32,
					AVLinearPCMIsFloatKey : @YES,
					AVLinearPCMIsNonInterleaved : @NO,
					AVLinearPCMIsBigEndianKey : @NO,
				} mutableCopy];
				if (b) {
					as[AVSampleRateKey] = @(b->mSampleRate);
					as[AVNumberOfChannelsKey] = @(b->mChannelsPerFrame);
					audio.format = "device format " + fourcc(b->mFormatID) + " " + std::to_string(b->mBitsPerChannel) + "-bit";
				}
				aout.audioSettings = as;
				[aout setSampleBufferDelegate:del queue:aq];
				haveAudio = true;
			}
		}
		[session commitConfiguration];

		// Held until the session runs; otherwise the session may pick its own format.
		if (![cam lockForConfiguration:&err]) {
			fprintf(stderr, "cannot configure the camera: %s\n", err.localizedDescription.UTF8String);
			return 4;
		}
		cam.activeFormat = best;
		CMTime dur = bestRange.minFrameDuration;
		if (o.fps > 0 && o.fps < bestRange.maxFrameRate - 0.05 && o.fps > bestRange.minFrameRate + 0.05) {
			dur = CMTimeMakeWithSeconds(1 / o.fps, 1000000);
		} else if (o.fps > 0 && o.fps <= bestRange.minFrameRate + 0.05) {
			dur = bestRange.maxFrameDuration;
		}
		cam.activeVideoMinFrameDuration = dur;
		cam.activeVideoMaxFrameDuration = dur;
		id obs = [[NSNotificationCenter defaultCenter]
		    addObserverForName:AVCaptureSessionRuntimeErrorNotification
		                object:session
		                 queue:nil
		            usingBlock:^(NSNotification *n) {
			            NSError *e = n.userInfo[AVCaptureSessionErrorKey];
			            fprintf(stderr, "camera error: %s\n", e.localizedDescription.UTF8String ?: "unknown");
			            gStop = true;
		            }];
		[session startRunning];
		[cam unlockForConfiguration];

		CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(cam.activeFormat.formatDescription);
		char neg[256];
		snprintf(neg, sizeof neg, "%dx%d '%s', asked for %.2f fps, camera set to %.2f fps", dim.width, dim.height,
		         fourcc(CMFormatDescriptionGetMediaSubType(cam.activeFormat.formatDescription)).c_str(),
		         1 / CMTimeGetSeconds(dur), 1 / CMTimeGetSeconds(cam.activeVideoMinFrameDuration));
		rec.negotiated = neg;
		rec.source = "camera " + d.name() + " through AVFoundation";
		rec.fromDevice = true;
		printf("streaming: %s\n", neg);
		double start = nowSeconds();
		double limit = (o.seconds > 0 ? o.seconds : 10) + 10;
		while (!gStop && !rec.done() && nowSeconds() - start < limit) {
			sleepMs(20);
		}
		[session stopRunning];
		[[NSNotificationCenter defaultCenter] removeObserver:obs];
		[out setSampleBufferDelegate:nil queue:nil];
		[aout setSampleBufferDelegate:nil queue:nil];
		dispatch_sync(q, ^{
		});
		dispatch_sync(aq, ^{
		});
		printf("dropped by macOS before this tool saw them: %zu\n", dropped.load());
		return rec.finish(haveAudio ? &audio : nullptr);
	}
}

int
runMovieFile(const Options &o)
{
	NSString *path = [NSString stringWithUTF8String:o.input.c_str()];
	if (!path || ![@[ @"mov", @"mp4", @"m4v" ] containsObject:path.pathExtension.lowercaseString]) {
		return -1;
	}
	@autoreleasepool {
		AVURLAsset *asset = [AVURLAsset assetWithURL:[NSURL fileURLWithPath:path]];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		AVAssetTrack *track = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
		AVAssetTrack *sound = [asset tracksWithMediaType:AVMediaTypeAudio].firstObject;
#pragma clang diagnostic pop
		NSError *err = nil;
		AVAssetReader *reader = track ? [AVAssetReader assetReaderWithAsset:asset error:&err] : nil;
		if (!reader) {
			fprintf(stderr, "cannot read %s\n", o.input.c_str());
			return 2;
		}
		FourCharCode sub = CMFormatDescriptionGetMediaSubType(
		    (__bridge CMFormatDescriptionRef)track.formatDescriptions.firstObject);
		NSDictionary *decode = @{
			(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
		};
		AVAssetReaderTrackOutput *v = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track
		                                                                        outputSettings:isMjpeg(sub) ? nil : decode];
		[reader addOutput:v];
		AVAssetReaderTrackOutput *a = nil;
		if (sound && o.audio) {
			a = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:sound
			                                              outputSettings:@{
				                                              AVFormatIDKey : @(kAudioFormatLinearPCM),
				                                              AVLinearPCMBitDepthKey : @32,
				                                              AVLinearPCMIsFloatKey : @YES,
				                                              AVLinearPCMIsNonInterleaved : @NO,
				                                              AVLinearPCMIsBigEndianKey : @NO
			                                              }];
			[reader addOutput:a];
		}
		Recorder rec(o.seconds > 0 ? o.seconds : CMTimeGetSeconds(asset.duration), o.out);
		rec.source = "file " + o.input;
		rec.negotiated = "none (file, codec '" + fourcc(sub) + "')";
		AudioStats audio;
		[reader startReading];
		while (CMSampleBufferRef sb = [v copyNextSampleBuffer]) {
			handleVideo(sb, rec);
			CFRelease(sb);
		}
		while (CMSampleBufferRef sb = a ? [a copyNextSampleBuffer] : nullptr) {
			handleAudio(sb, audio);
			CFRelease(sb);
		}
		return rec.finish(a ? &audio : nullptr);
	}
}

namespace {

struct StatusListener {
	UsbInterface **i = nullptr;
	UInt8 pipe = 0;
	UInt8 buf[1024] = {};
	UInt32 size = 16;
	double t0 = 0;
	bool stopping = false;

	static void
	onRead(void *ref, IOReturn r, void *arg)
	{
		StatusListener *s = (StatusListener *)ref;
		if (r == kIOReturnSuccess) {
			size_t n = size_t((uintptr_t)arg);
			printf("[%7.2fs] STATUS ENDPOINT: %s\n", nowSeconds() - s->t0, describeStatusPacket(s->buf, n).c_str());
		} else if (!s->stopping) {
			printf("[%7.2fs] status endpoint: %s\n", nowSeconds() - s->t0, ioError(r).c_str());
			if (r == kIOUSBPipeStalled) {
				(*s->i)->ClearPipeStallBothEnds(s->i, s->pipe);
			} else {
				return;
			}
		}
		if (!s->stopping) {
			s->read();
		}
	}
	void
	read()
	{
		IOReturn r = (*i)->ReadPipeAsync(i, pipe, buf, size, onRead, this);
		if (r != kIOReturnSuccess) {
			printf("status endpoint: cannot read: %s\n", ioError(r).c_str());
		}
	}
};

void
onHid(void *ref, IOReturn, void *, IOHIDValueRef v)
{
	IOHIDElementRef e = IOHIDValueGetElement(v);
	printf("[%7.2fs] HID: usage page 0x%02x usage 0x%02x value %ld\n", nowSeconds() - *(double *)ref,
	       IOHIDElementGetUsagePage(e), IOHIDElementGetUsage(e), long(IOHIDValueGetIntegerValue(v)));
}

} // namespace

int
runListen(const Device &d, const Decoded &dec, const Options &o)
{
	double t0 = nowSeconds();
	double seconds = o.seconds > 0 ? o.seconds : 30;

	// 1. The video class status endpoint. A plain open: it fails if the system
	// driver holds the interface, and this tool never takes it by force.
	StatusListener st;
	st.t0 = t0;
	bool opened = false;
	int vc = -1;
	const Endpoint *ep = dec.statusEndpoint();
	for (const Interface &i : dec.interfaces) {
		if (i.cls == 0x0E && i.sub == 1 && vc < 0) {
			vc = i.number;
		}
	}
	if (!ep) {
		printf("status endpoint: the camera has none\n");
	} else if ((st.i = makeInterface(d, vc)) == nullptr) {
		printf("status endpoint: macOS gave no access to interface %d\n", vc);
	} else {
		IOReturn r = (*st.i)->USBInterfaceOpen(st.i);
		if (r != kIOReturnSuccess) {
			printf("status endpoint: NOT AVAILABLE, %s. The macOS camera driver owns it and does not pass button events on.\n",
			       ioError(r).c_str());
		} else {
			opened = true;
			UInt8 n = 0;
			(*st.i)->GetNumEndpoints(st.i, &n);
			for (UInt8 p = 1; p <= n; p++) {
				UInt8 dir = 0, num = 0, type = 0, interval = 0;
				UInt16 max = 0;
				(*st.i)->GetPipeProperties(st.i, p, &dir, &num, &type, &max, &interval);
				if (dir == kUSBIn && type == kUSBInterrupt) {
					st.pipe = p;
					st.size = std::min<UInt32>(std::max<UInt32>(max & 0x7FF, 8), sizeof st.buf);
				}
			}
			CFRunLoopSourceRef src = nullptr;
			if (st.pipe && (*st.i)->CreateInterfaceAsyncEventSource(st.i, &src) == kIOReturnSuccess) {
				CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
				st.read();
				printf("status endpoint: listening\n");
			}
		}
	}

	// 2. HID, limited to this vendor and product.
	IOHIDManagerRef hid = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
	@autoreleasepool {
		NSDictionary *m = @{@kIOHIDVendorIDKey : @(d.vid), @kIOHIDProductIDKey : @(d.pid)};
		IOHIDManagerSetDeviceMatching(hid, (__bridge CFDictionaryRef)m);
	}
	IOHIDManagerRegisterInputValueCallback(hid, onHid, &t0);
	IOHIDManagerScheduleWithRunLoop(hid, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
	IOReturn hr = IOHIDManagerOpen(hid, kIOHIDOptionsTypeNone);
	CFSetRef set = IOHIDManagerCopyDevices(hid);
	long hidCount = set ? CFSetGetCount(set) : 0;
	if (set) {
		CFRelease(set);
	}
	if (hidCount == 0) {
		printf("HID: this camera has no HID device\n");
	} else {
		printf("HID: %ld device(s), %s\n", hidCount,
		       hr == kIOReturnSuccess ? "listening"
		                              : "cannot open (System Settings > Privacy & Security > Input Monitoring)");
	}

	// 3. Standard control values, once a second: a button may change one.
	MacTransport t(d);
	ControlTransport tr = asTransport(t);
	std::vector<ControlReading> before = readControls(dec, tr);
	size_t readable = 0;
	for (const ControlReading &r : before) {
		readable += r.haveCur;
	}
	printf("controls: watching %zu value(s) for changes\n", readable);
	printf("\n>>> PRESS THE CAMERA'S BUTTONS NOW, one at a time, %.0f s <<<\n", seconds);

	bool present = true;
	double next = nowSeconds() + 1;
	while (!gStop && nowSeconds() - t0 < seconds) {
		CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
		if (nowSeconds() < next) {
			continue;
		}
		next = nowSeconds() + 1;
		io_service_t s = findService(d);
		if (bool(s) != present) {
			present = bool(s);
			printf("[%7.2fs] USB: the camera %s\n", nowSeconds() - t0, present ? "came back" : "DISCONNECTED");
		}
		if (s) {
			IOObjectRelease(s);
		}
		if (!present || !readable) {
			continue;
		}
		std::vector<ControlReading> now = readControls(dec, tr);
		for (size_t k = 0; k < now.size() && k < before.size(); k++) {
			if (now[k].haveCur && before[k].haveCur && now[k].curRaw != before[k].curRaw) {
				printf("[%7.2fs] control %s changed: %s -> %s (may also be the auto mode at work)\n", nowSeconds() - t0,
				       now[k].control->name, before[k].cur.c_str(), now[k].cur.c_str());
			}
		}
		before = now;
	}
	printf("done\n");
	if (st.i) {
		st.stopping = true;
		if (opened) {
			if (st.pipe) {
				(*st.i)->AbortPipe(st.i, st.pipe);
				CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
			}
			(*st.i)->USBInterfaceClose(st.i);
		}
		(*st.i)->Release(st.i);
	}
	IOHIDManagerUnscheduleFromRunLoop(hid, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
	IOHIDManagerClose(hid, kIOHIDOptionsTypeNone);
	CFRelease(hid);
	return 0;
}

int
runStill(const Device &, const Decoded &, const Options &)
{
	fprintf(stderr,
	        "macOS has no way to fire a USB camera's own shutter: its camera driver does not expose still capture and\n"
	        "owns the video pipe the still would arrive on. Use the Windows build for this test.\n");
	return 4;
}

} // namespace uvcprobe
