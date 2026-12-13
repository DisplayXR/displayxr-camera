// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// Windows: descriptors through the USB hub driver (no driver swap, no admin
// rights), controls and the still pin through DirectShow / kernel streaming on
// the stock usbvideo.sys, streaming through Media Foundation, HID through raw
// input.
#include "platform.h"

// clang-format off
#include <windows.h>
#include <initguid.h>
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <usbiodef.h>
#include <usbioctl.h>
#include <hidsdi.h>
#include <dshow.h>
#include <ks.h>
#include <ksmedia.h>
#include <vidcap.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
// clang-format on

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>

namespace uvcprobe {
namespace {

template <class T> class Com
{
public:
	Com() = default;
	~Com() { reset(); }
	Com(const Com &) = delete;
	Com &operator=(const Com &) = delete;
	Com(Com &&o) noexcept : p_(o.p_) { o.p_ = nullptr; }
	T **
	put()
	{
		reset();
		return &p_;
	}
	void **putVoid() { return reinterpret_cast<void **>(put()); }
	T *get() const { return p_; }
	T *operator->() const { return p_; }
	explicit operator bool() const { return p_ != nullptr; }
	void
	reset()
	{
		if (p_) {
			p_->Release();
			p_ = nullptr;
		}
	}

private:
	T *p_ = nullptr;
};

// Declared here: qedit.h left the SDK, and ksproxy.h drags in DirectShow base classes.
const GUID kClsidSampleGrabber = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
const GUID kClsidNullRenderer = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
const GUID kIidSampleGrabber = {0x6B652FFF, 0x11FE, 0x4fce, {0x92, 0xAD, 0x02, 0x66, 0xB5, 0xD7, 0xC7, 0x8F}};
const GUID kIidSampleGrabberCB = {0x0579154A, 0x2B53, 0x4994, {0xB0, 0xD0, 0xE7, 0x73, 0x14, 0x8E, 0xFF, 0x85}};
const GUID kIidKsControl = {0x28F54685, 0x06FD, 0x11D2, {0xB2, 0x7A, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
const GUID kIidKsTopologyInfo = {0x720D4AC0, 0x7533, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
const GUID kNodeDevSpecific = {0x941C7AC0, 0xC559, 0x11D0, {0x8A, 0x2B, 0x00, 0xA0, 0xC9, 0x25, 0x5A, 0xC1}};
const GUID kEventSetVidCapToSti = {0xDB47DE20, 0xF628, 0x11d1, {0xBA, 0x41, 0x00, 0xA0, 0xC9, 0x0D, 0x2B, 0x05}};

struct SampleGrabberCB : IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SampleCB(double t, IMediaSample *s) = 0;
	virtual HRESULT STDMETHODCALLTYPE BufferCB(double t, BYTE *p, long n) = 0;
};
struct SampleGrabber : IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetCallback(SampleGrabberCB *, long) = 0;
};
struct KsControl : IUnknown {
	virtual HRESULT STDMETHODCALLTYPE KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *) = 0;
	virtual HRESULT STDMETHODCALLTYPE KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) = 0;
	virtual HRESULT STDMETHODCALLTYPE KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *) = 0;
};

std::string
utf8(const wchar_t *w)
{
	if (!w || !*w) {
		return "";
	}
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(size_t(n > 0 ? n : 1), 0);
	WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	s.resize(strlen(s.c_str()));
	return s;
}

std::string
hrText(HRESULT hr)
{
	const char *s = "";
	switch (unsigned(hr)) {
	case 0x80070005u: s = "access denied (Settings > Privacy & security > Camera, allow desktop apps)"; break;
	case 0x800700AAu: s = "the device is in use"; break;
	case 0x80070490u: s = "not supported by this camera"; break;
	case 0x80070492u: s = "not supported by this camera"; break;
	case 0xC00D3704u: s = "the hardware is in use or cannot start"; break;
	case 0xC00D3EA3u: s = "another program took the camera"; break;
	case 0xC00D36B4u: s = "media type not accepted"; break;
	case 0x8007001Fu: s = "the device is not working (unplugged, or it rejected the request)"; break;
	default: s = "error"; break;
	}
	char b[160];
	snprintf(b, sizeof b, "%s [0x%08x]", s, unsigned(hr));
	return b;
}

std::string
idNeedle(const Device &d)
{
	char b[32];
	snprintf(b, sizeof b, "vid_%04x&pid_%04x", d.vid, d.pid);
	return b;
}

bool
pathMatches(std::string path, const Device &d)
{
	for (char &c : path) {
		c = char(tolower((unsigned char)c));
	}
	return path.find(idNeedle(d)) != std::string::npos;
}

void
addName(std::vector<std::string> &v, const std::string &s)
{
	if (s.empty()) {
		return;
	}
	for (const std::string &x : v) {
		if (x == s) {
			return;
		}
	}
	v.push_back(s);
}

std::string
devProp(DEVINST dev, ULONG prop)
{
	wchar_t b[512] = {};
	ULONG n = sizeof b - sizeof(wchar_t);
	if (CM_Get_DevNode_Registry_PropertyW(dev, prop, nullptr, b, &n, 0) != CR_SUCCESS) {
		return "";
	}
	return utf8(b);
}

void
collectNames(DEVINST dev, std::vector<std::string> &names, int depth)
{
	addName(names, devProp(dev, CM_DRP_FRIENDLYNAME));
	addName(names, devProp(dev, CM_DRP_DEVICEDESC));
	DEVINST c = 0;
	if (depth > 4 || CM_Get_Child(&c, dev, 0) != CR_SUCCESS) {
		return;
	}
	do {
		collectNames(c, names, depth + 1);
	} while (CM_Get_Sibling(&c, c, 0) == CR_SUCCESS);
}

//! The device node whose driver key is @p key, or 0.
DEVINST
nodeFromDriverKey(const std::string &key)
{
	HDEVINFO h = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
	if (h == INVALID_HANDLE_VALUE) {
		return 0;
	}
	DEVINST found = 0;
	SP_DEVINFO_DATA i = {};
	i.cbSize = sizeof i;
	for (DWORD k = 0; !found && SetupDiEnumDeviceInfo(h, k, &i); k++) {
		if (devProp(i.DevInst, CM_DRP_DRIVER) == key) {
			found = i.DevInst;
		}
	}
	SetupDiDestroyDeviceInfoList(h);
	return found;
}

//! GET_DESCRIPTOR, sent by the hub driver on our behalf.
bool
getDescriptor(HANDLE hub, ULONG port, uint8_t type, uint8_t index, uint16_t lang, uint16_t size, Bytes &out, DWORD &err)
{
	std::vector<uint8_t> b(sizeof(USB_DESCRIPTOR_REQUEST) + size);
	USB_DESCRIPTOR_REQUEST *r = reinterpret_cast<USB_DESCRIPTOR_REQUEST *>(b.data());
	const size_t head = offsetof(USB_DESCRIPTOR_REQUEST, Data);
	r->ConnectionIndex = port;
	r->SetupPacket.bmRequest = 0x80;
	r->SetupPacket.bRequest = 6;
	r->SetupPacket.wValue = USHORT(type << 8 | index);
	r->SetupPacket.wIndex = lang;
	r->SetupPacket.wLength = size;
	DWORD got = 0, n = DWORD(head + size);
	if (!DeviceIoControl(hub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION, b.data(), n, b.data(), n, &got, nullptr)) {
		err = GetLastError();
		return false;
	}
	if (got <= head) {
		err = ERROR_NO_DATA;
		return false;
	}
	out.assign(b.begin() + ptrdiff_t(head), b.begin() + ptrdiff_t(got));
	return true;
}

struct Port {
	HANDLE hub;
	ULONG port;
	Bytes deviceDescriptor;
	Device device;
};

//! Calls @p f for every connected device that is not a hub.
void
forEachPort(const std::function<void(const Port &)> &f)
{
	HDEVINFO h = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_HUB, nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
	if (h == INVALID_HANDLE_VALUE) {
		return;
	}
	SP_DEVICE_INTERFACE_DATA i = {};
	i.cbSize = sizeof i;
	for (DWORD k = 0; SetupDiEnumDeviceInterfaces(h, nullptr, &GUID_DEVINTERFACE_USB_HUB, k, &i); k++) {
		DWORD n = 0;
		SetupDiGetDeviceInterfaceDetailW(h, &i, nullptr, 0, &n, nullptr);
		if (n < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
			continue;
		}
		std::vector<uint8_t> b(n);
		auto *det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(b.data());
		det->cbSize = sizeof *det;
		if (!SetupDiGetDeviceInterfaceDetailW(h, &i, det, n, nullptr, nullptr)) {
			continue;
		}
		HANDLE hub = CreateFileW(det->DevicePath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
		                         nullptr);
		if (hub == INVALID_HANDLE_VALUE) {
			continue;
		}
		USB_NODE_INFORMATION ni = {};
		DWORD got = 0;
		ULONG ports = 0;
		if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, &ni, sizeof ni, &ni, sizeof ni, &got, nullptr)) {
			ports = ni.u.HubInformation.HubDescriptor.bNumberOfPorts;
		}
		for (ULONG p = 1; p <= ports; p++) {
			std::vector<uint8_t> cb(sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 64 * sizeof(USB_PIPE_INFO));
			auto *c = reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX *>(cb.data());
			c->ConnectionIndex = p;
			if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, c, DWORD(cb.size()), c, DWORD(cb.size()), &got,
			                     nullptr) ||
			    c->ConnectionStatus != DeviceConnected || c->DeviceIsHub) {
				continue;
			}
			Port out;
			out.hub = hub;
			out.port = p;
			const uint8_t *dd = reinterpret_cast<const uint8_t *>(&c->DeviceDescriptor);
			out.deviceDescriptor.assign(dd, dd + 18);
			Device &d = out.device;
			d.vid = c->DeviceDescriptor.idVendor;
			d.pid = c->DeviceDescriptor.idProduct;
			d.speed = c->Speed == 0 ? "1.5 Mb/s" : c->Speed == 1 ? "12 Mb/s" : c->Speed == 2 ? "480 Mb/s" : "5 Gb/s";
			USB_NODE_CONNECTION_INFORMATION_EX_V2 v2 = {};
			v2.ConnectionIndex = p;
			v2.Length = sizeof v2;
			v2.SupportedUsbProtocols.Usb300 = 1;
			if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, &v2, sizeof v2, &v2, sizeof v2, &got,
			                    nullptr)) {
				// Bits: 0 runs at SuperSpeed, 1 could, 2 runs at SuperSpeed Plus.
				if (v2.Flags.ul & 4) {
					d.speed = "10+ Gb/s";
				} else if (v2.Flags.ul & 1) {
					d.speed = "5 Gb/s";
				}
			}
			d.location = "hub" + std::to_string(k) + ".port" + std::to_string(p);
			Bytes s;
			DWORD err = 0;
			if (c->DeviceDescriptor.iProduct && getDescriptor(hub, p, 3, c->DeviceDescriptor.iProduct, 0x0409, 255, s, err) &&
			    s.size() > 2) {
				std::wstring w;
				for (size_t q = 2; q + 1 < s.size() && q + 1 < s[0]; q += 2) {
					w += wchar_t(s[q] | s[q + 1] << 8);
				}
				addName(d.names, utf8(w.c_str()));
			}
			std::vector<uint8_t> kb(sizeof(USB_NODE_CONNECTION_DRIVERKEY_NAME) + 1024);
			auto *dk = reinterpret_cast<USB_NODE_CONNECTION_DRIVERKEY_NAME *>(kb.data());
			dk->ConnectionIndex = p;
			if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_DRIVERKEY_NAME, dk, DWORD(kb.size() - 2), dk,
			                    DWORD(kb.size() - 2), &got, nullptr)) {
				if (DEVINST node = nodeFromDriverKey(utf8(dk->DriverKeyName))) {
					collectNames(node, d.names, 0);
					std::function<bool(DEVINST, int)> video = [&](DEVINST x, int depth) {
						std::string cls = devProp(x, CM_DRP_CLASS);
						if (cls == "Camera" || cls == "Image" || devProp(x, CM_DRP_SERVICE) == "usbvideo") {
							return true;
						}
						DEVINST ch = 0;
						if (depth > 3 || CM_Get_Child(&ch, x, 0) != CR_SUCCESS) {
							return false;
						}
						do {
							if (video(ch, depth + 1)) {
								return true;
							}
						} while (CM_Get_Sibling(&ch, ch, 0) == CR_SUCCESS);
						return false;
					};
					d.video = video(node, 0);
				}
			}
			f(out);
		}
		CloseHandle(hub);
	}
	SetupDiDestroyDeviceInfoList(h);
}

struct ComScope {
	ComScope() { CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
	~ComScope() { CoUninitialize(); }
};

std::string
monikerProp(IMoniker *m, const wchar_t *name)
{
	Com<IPropertyBag> bag;
	std::string s;
	if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, bag.putVoid()))) {
		VARIANT v;
		VariantInit(&v);
		v.vt = VT_BSTR;
		if (SUCCEEDED(bag->Read(name, &v, nullptr)) && v.vt == VT_BSTR) {
			s = utf8(v.bstrVal);
		}
		VariantClear(&v);
	}
	return s;
}

//! The DirectShow capture filter of exactly this device. 0 = ok.
int
openFilter(const Device &d, Com<IBaseFilter> &out)
{
	Com<ICreateDevEnum> en;
	Com<IEnumMoniker> it;
	HRESULT hr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, en.putVoid());
	if (SUCCEEDED(hr)) {
		hr = en->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, it.put(), 0);
	}
	if (hr != S_OK) {
		fprintf(stderr, "Windows lists no cameras\n");
		return 4;
	}
	Com<IMoniker> found;
	int n = 0;
	while (true) {
		Com<IMoniker> m;
		if (it->Next(1, m.put(), nullptr) != S_OK) {
			break;
		}
		if (!pathMatches(monikerProp(m.get(), L"DevicePath"), d)) {
			continue;
		}
		std::string why = refusalReason(d.vid, d.pid, {monikerProp(m.get(), L"FriendlyName")});
		if (!why.empty()) {
			fprintf(stderr, "REFUSED: %s\n", why.c_str());
			return 3;
		}
		n++;
		m->AddRef();
		*found.put() = m.get();
	}
	if (n != 1) {
		fprintf(stderr, n ? "Windows shows %d cameras with this USB id; unplug the others\n"
		                  : "Windows does not offer this USB device as a camera (%d found)\n",
		        n);
		return 4;
	}
	hr = found->BindToObject(nullptr, nullptr, IID_IBaseFilter, out.putVoid());
	if (FAILED(hr)) {
		fprintf(stderr, "cannot open the camera: %s\n", hrText(hr).c_str());
		return 4;
	}
	return 0;
}

struct DsControl {
	const char *name;
	bool camera; // IAMCameraControl, else IAMVideoProcAmp
	long id;
};
const DsControl kDs[] = {
    {"exposure", true, CameraControl_Exposure},
    {"focus", true, CameraControl_Focus},
    {"zoom", true, CameraControl_Zoom},
    {"iris", true, CameraControl_Iris},
    {"pan", true, CameraControl_Pan},
    {"tilt", true, CameraControl_Tilt},
    {"roll", true, CameraControl_Roll},
    {"gain", false, VideoProcAmp_Gain},
    {"white-balance", false, VideoProcAmp_WhiteBalance},
    {"brightness", false, VideoProcAmp_Brightness},
    {"contrast", false, VideoProcAmp_Contrast},
    {"hue", false, VideoProcAmp_Hue},
    {"saturation", false, VideoProcAmp_Saturation},
    {"sharpness", false, VideoProcAmp_Sharpness},
    {"gamma", false, VideoProcAmp_Gamma},
    {"color-enable", false, VideoProcAmp_ColorEnable},
    {"backlight-compensation", false, VideoProcAmp_BacklightCompensation},
};

struct DsValue {
	bool supported = false, readable = false;
	long cur = 0, min = 0, max = 0, step = 0, def = 0, caps = 0, flags = 0;
	HRESULT hr = 0;
};

struct DsControls {
	Com<IAMCameraControl> cam;
	Com<IAMVideoProcAmp> proc;
	explicit DsControls(IBaseFilter *f)
	{
		f->QueryInterface(IID_IAMCameraControl, cam.putVoid());
		f->QueryInterface(IID_IAMVideoProcAmp, proc.putVoid());
	}
	DsValue
	read(const DsControl &c)
	{
		DsValue v;
		if (c.camera ? !cam : !proc) {
			v.hr = E_NOINTERFACE;
			return v;
		}
		v.hr = c.camera ? cam->GetRange(c.id, &v.min, &v.max, &v.step, &v.def, &v.caps)
		                : proc->GetRange(c.id, &v.min, &v.max, &v.step, &v.def, &v.caps);
		v.supported = SUCCEEDED(v.hr);
		if (v.supported) {
			v.hr = c.camera ? cam->Get(c.id, &v.cur, &v.flags) : proc->Get(c.id, &v.cur, &v.flags);
			v.readable = SUCCEEDED(v.hr);
		}
		return v;
	}
	HRESULT
	set(const DsControl &c, long value, long flags)
	{
		return c.camera ? cam->Set(c.id, value, flags) : proc->Set(c.id, value, flags);
	}
};

const char *
modeName(long f)
{
	return (f & 3) == 1 ? "auto" : (f & 3) == 2 ? "manual" : "?";
}

void
printStillPin(IBaseFilter *f, ICaptureGraphBuilder2 *b)
{
	Com<IPin> pin;
	if (FAILED(b->FindPin(f, PINDIR_OUTPUT, &PIN_CATEGORY_STILL, nullptr, FALSE, 0, pin.put()))) {
		printf("still pin: none. Windows offers no separate still capture for this camera.\n");
		return;
	}
	printf("still pin: PRESENT (Windows sees still capture method 2 or 3)\n");
	Com<IAMStreamConfig> cfg;
	if (SUCCEEDED(pin->QueryInterface(IID_IAMStreamConfig, cfg.putVoid()))) {
		int n = 0, size = 0;
		cfg->GetNumberOfCapabilities(&n, &size);
		std::vector<uint8_t> caps(size_t(size > 0 ? size : 1));
		for (int i = 0; i < n; i++) {
			AM_MEDIA_TYPE *mt = nullptr;
			if (cfg->GetStreamCaps(i, &mt, caps.data()) != S_OK || !mt) {
				continue;
			}
			if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
				const BITMAPINFOHEADER &h = reinterpret_cast<VIDEOINFOHEADER *>(mt->pbFormat)->bmiHeader;
				printf("  still size %ldx%ld\n", h.biWidth, labs(h.biHeight));
			}
			CoTaskMemFree(mt->pbFormat);
			CoTaskMemFree(mt);
		}
	}
	Com<IAMVideoControl> vc;
	long caps = 0;
	if (SUCCEEDED(f->QueryInterface(IID_IAMVideoControl, vc.putVoid())) && SUCCEEDED(vc->GetCaps(pin.get(), &caps))) {
		printf("  software trigger %s, external (button) trigger %s [caps 0x%lx]\n", (caps & 8) ? "YES" : "no",
		       (caps & 4) ? "YES" : "no", caps);
	}
}

//! Extension units through kernel streaming. GET only: no function here can SET one.
void
printExtensionNodes(IBaseFilter *f, const Decoded &dec, bool values)
{
	Com<IKsTopologyInfo> topo;
	Com<KsControl> ks;
	if (FAILED(f->QueryInterface(kIidKsTopologyInfo, topo.putVoid())) || FAILED(f->QueryInterface(kIidKsControl, ks.putVoid()))) {
		printf("extension units: not reachable through this driver\n");
		return;
	}
	DWORD nodes = 0;
	topo->get_NumNodes(&nodes);
	std::vector<DWORD> specific;
	for (DWORD i = 0; i < nodes; i++) {
		GUID t = {};
		if (SUCCEEDED(topo->get_NodeType(i, &t)) && t == kNodeDevSpecific) {
			specific.push_back(i);
		}
	}
	printf("extension units: %zu node(s) in the driver\n", specific.size());
	for (const Unit &u : dec.units) {
		if (u.kind != UnitKind::Extension) {
			continue;
		}
		printf("  unit %u %s\n", u.id, u.guid.c_str());
		GUID set;
		memcpy(&set, u.guidRaw, 16);
		for (unsigned b = 0; b < u.controls.size() * 8; b++) {
			if (!u.bit(b)) {
				continue;
			}
			HRESULT hr = E_FAIL;
			ULONG len = 0;
			DWORD node = 0;
			KSP_NODE q = {};
			for (DWORD n : specific) { // a node that does not own the GUID answers "not found"
				q = {};
				q.Property.Set = set;
				q.Property.Id = b + 1;
				q.Property.Flags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY;
				q.NodeId = n;
				hr = ks->KsProperty(&q.Property, sizeof q, nullptr, 0, &len);
				if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) || (SUCCEEDED(hr) && len)) {
					hr = S_OK;
					node = n;
					break;
				}
			}
			if (hr != S_OK) {
				printf("    selector %u: %s\n", b + 1, hrText(hr).c_str());
				continue;
			}
			printf("    selector %u: node %lu, length %lu", b + 1, node, len);
			if (values && len && len <= 1024) {
				Bytes v(len);
				ULONG got = 0;
				hr = ks->KsProperty(&q.Property, sizeof q, v.data(), len, &got);
				if (SUCCEEDED(hr)) {
					printf(", current 0x");
					for (uint8_t x : v) {
						printf("%02x", x);
					}
				} else {
					printf(", current %s", hrText(hr).c_str());
				}
			}
			printf("\n");
		}
	}
}

//! Runs the camera with its video pin, and its still pin when it has one.
class StillGraph
{
public:
	struct Sink : SampleGrabberCB {
		std::mutex m;
		size_t count = 0;
		Bytes last;
		bool keep = false;
		double t0 = 0;
		HRESULT STDMETHODCALLTYPE
		QueryInterface(REFIID id, void **p) override
		{
			if (id == IID_IUnknown || id == kIidSampleGrabberCB) {
				*p = this;
				return S_OK;
			}
			*p = nullptr;
			return E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return 2; } // owned by StillGraph
		ULONG STDMETHODCALLTYPE Release() override { return 1; }
		HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE
		BufferCB(double, BYTE *p, long n) override
		{
			std::lock_guard<std::mutex> g(m);
			count++;
			if (keep && n > 0) {
				last.assign(p, p + n);
				printf("[%7.2fs] STILL PIN delivered an image, %ld bytes\n", nowSeconds() - t0, n);
			}
			return S_OK;
		}
		size_t
		frames()
		{
			std::lock_guard<std::mutex> g(m);
			return count;
		}
	};
	Sink video, still;
	Com<IPin> stillPin;
	std::string stillFormat;

	~StillGraph() { stop(); }

	bool
	start(IBaseFilter *cam)
	{
		still.keep = true;
		still.t0 = nowSeconds();
		HRESULT hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder, graph_.putVoid());
		if (SUCCEEDED(hr)) {
			hr = CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_ICaptureGraphBuilder2,
			                      builder_.putVoid());
		}
		if (SUCCEEDED(hr)) {
			hr = builder_->SetFiltergraph(graph_.get());
		}
		if (SUCCEEDED(hr)) {
			hr = graph_->AddFilter(cam, L"camera");
		}
		Com<SampleGrabber> unused, sg;
		if (SUCCEEDED(hr)) {
			hr = branch(cam, PIN_CATEGORY_CAPTURE, video, unused);
		}
		if (FAILED(hr)) {
			printf("could not start the video: %s\n", hrText(hr).c_str());
			return false;
		}
		if (SUCCEEDED(builder_->FindPin(cam, PINDIR_OUTPUT, &PIN_CATEGORY_STILL, nullptr, FALSE, 0, stillPin.put()))) {
			hr = branch(cam, PIN_CATEGORY_STILL, still, sg);
			if (FAILED(hr)) {
				printf("the still pin exists but cannot be connected: %s\n", hrText(hr).c_str());
				stillPin.reset();
			} else {
				AM_MEDIA_TYPE mt = {};
				if (SUCCEEDED(sg->GetConnectedMediaType(&mt))) {
					if (mt.formattype == FORMAT_VideoInfo && mt.cbFormat >= sizeof(VIDEOINFOHEADER)) {
						const BITMAPINFOHEADER &h = reinterpret_cast<VIDEOINFOHEADER *>(mt.pbFormat)->bmiHeader;
						char b[80];
						snprintf(b, sizeof b, "%ldx%ld, compression 0x%08lx", h.biWidth, labs(h.biHeight), h.biCompression);
						stillFormat = b;
					}
					CoTaskMemFree(mt.pbFormat);
				}
			}
		}
		graph_->QueryInterface(IID_IMediaControl, control_.putVoid());
		hr = control_ ? control_->Run() : E_FAIL;
		if (FAILED(hr)) {
			printf("could not run the video: %s\n", hrText(hr).c_str());
			return false;
		}
		return true;
	}
	void
	stop()
	{
		if (control_) {
			control_->Stop();
		}
		for (Com<SampleGrabber> &g : grabbers_) {
			g->SetCallback(nullptr, 1);
		}
		grabbers_.clear();
		control_.reset();
	}

private:
	Com<IGraphBuilder> graph_;
	Com<ICaptureGraphBuilder2> builder_;
	Com<IMediaControl> control_;
	std::vector<Com<SampleGrabber>> grabbers_;

	HRESULT
	branch(IBaseFilter *cam, const GUID &category, Sink &sink, Com<SampleGrabber> &outGrabber)
	{
		Com<IBaseFilter> grab, null;
		HRESULT hr = CoCreateInstance(kClsidSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, grab.putVoid());
		if (SUCCEEDED(hr)) {
			hr = CoCreateInstance(kClsidNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, null.putVoid());
		}
		if (SUCCEEDED(hr)) {
			hr = grab->QueryInterface(kIidSampleGrabber, outGrabber.putVoid());
		}
		if (FAILED(hr)) {
			return hr;
		}
		outGrabber->SetCallback(&sink, 1);
		outGrabber->AddRef();
		grabbers_.emplace_back();
		*grabbers_.back().put() = outGrabber.get();
		graph_->AddFilter(grab.get(), L"grabber");
		graph_->AddFilter(null.get(), L"null");
		return builder_->RenderStream(&category, &MEDIATYPE_Video, cam, grab.get(), null.get());
	}
};

std::string
mfFormat(const GUID &g)
{
	std::string s;
	for (int i = 0; i < 4; i++) {
		char c = char(g.Data1 >> (8 * i));
		s += c >= 0x20 && c < 0x7f ? c : '?';
	}
	return s;
}

//! USB audio endpoints do not carry the USB id; their device node's parents do.
bool
audioBelongsTo(const wchar_t *endpointId, const Device &d)
{
	std::wstring id = L"SWD\\MMDEVAPI\\" + std::wstring(endpointId);
	DEVINST n = 0;
	if (CM_Locate_DevNodeW(&n, &id[0], CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
		return false;
	}
	for (int i = 0; i < 4; i++) {
		wchar_t b[MAX_DEVICE_ID_LEN] = {};
		if (CM_Get_Device_IDW(n, b, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS && pathMatches(utf8(b), d)) {
			return true;
		}
		if (CM_Get_Parent(&n, n, 0) != CR_SUCCESS) {
			return false;
		}
	}
	return false;
}

std::string
attrString(IMFAttributes *a, const GUID &key)
{
	wchar_t *w = nullptr;
	UINT32 n = 0;
	std::string s;
	if (SUCCEEDED(a->GetAllocatedString(key, &w, &n))) {
		s = utf8(w);
		CoTaskMemFree(w);
	}
	return s;
}

void
audioThread(const Device &d, AudioStats &st, std::atomic<bool> &stop, std::atomic<bool> &have)
{
	ComScope com;
	Com<IMFAttributes> a;
	IMFActivate **list = nullptr;
	UINT32 n = 0;
	MFCreateAttributes(a.put(), 1);
	a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID);
	if (FAILED(MFEnumDeviceSources(a.get(), &list, &n))) {
		return;
	}
	Com<IMFMediaSource> src;
	for (UINT32 i = 0; i < n; i++) {
		wchar_t *id = nullptr;
		UINT32 len = 0;
		if (!src && SUCCEEDED(list[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_ENDPOINT_ID, &id, &len))) {
			if (audioBelongsTo(id, d)) {
				HRESULT hr = list[i]->ActivateObject(IID_IMFMediaSource, src.putVoid());
				if (FAILED(hr)) {
					printf("audio: cannot open: %s\n", hrText(hr).c_str());
				}
			}
			CoTaskMemFree(id);
		}
		list[i]->Release();
	}
	CoTaskMemFree(list);
	if (!src) {
		printf("audio: no microphone of this USB device found\n");
		return;
	}
	Com<IMFSourceReader> rd;
	Com<IMFMediaType> want, native, cur;
	const DWORD stream = DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
	MFCreateMediaType(want.put());
	want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
	want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
	HRESULT hr = MFCreateSourceReaderFromMediaSource(src.get(), nullptr, rd.put());
	UINT32 ch = 0, rate = 0, bits = 0;
	if (SUCCEEDED(hr)) {
		if (SUCCEEDED(rd->GetNativeMediaType(stream, 0, native.put()))) {
			native->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
		}
		hr = rd->SetCurrentMediaType(stream, nullptr, want.get());
	}
	if (SUCCEEDED(hr) && SUCCEEDED(hr = rd->GetCurrentMediaType(stream, cur.put()))) {
		cur->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
		cur->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
	}
	if (FAILED(hr) || !ch) {
		printf("audio: %s\n", hrText(hr).c_str());
		src->Shutdown();
		return;
	}
	st.channels = int(ch);
	st.rate = rate;
	st.format = "Windows mixer format " + std::to_string(bits) + "-bit (see 'describe' for the USB format)";
	have = true;
	while (!stop && !gStop) {
		DWORD flags = 0;
		Com<IMFSample> s;
		if (FAILED(rd->ReadSample(stream, 0, nullptr, &flags, nullptr, s.put())) || (flags & MF_SOURCE_READERF_ERROR)) {
			break;
		}
		Com<IMFMediaBuffer> b;
		BYTE *p = nullptr;
		DWORD len = 0;
		if (s && SUCCEEDED(s->ConvertToContiguousBuffer(b.put())) && SUCCEEDED(b->Lock(&p, nullptr, &len))) {
			st.add(reinterpret_cast<const float *>(p), len / 4 / ch);
			b->Unlock();
		}
	}
	src->Shutdown();
}

void
handleSample(IMFSample *s, const GUID &sub, UINT32 w, UINT32 h, double t, Recorder &rec)
{
	Com<IMFMediaBuffer> b;
	BYTE *p = nullptr;
	DWORD len = 0;
	if (FAILED(s->ConvertToContiguousBuffer(b.put())) || FAILED(b->Lock(&p, nullptr, &len))) {
		return;
	}
	// A contiguous buffer is tightly packed by definition.
	size_t px = size_t(w) * h;
	if (sub == MFVideoFormat_MJPG) {
		rec.jpeg(p, len, t);
	} else if (sub == MFVideoFormat_NV12 && len >= px * 3 / 2) {
		rec.raw(PixelLayout::Nv12, int(w), int(h), p, w, p + px, w, t);
	} else if (sub == MFVideoFormat_YUY2 && len >= px * 2) {
		rec.raw(PixelLayout::Yuy2, int(w), int(h), p, size_t(w) * 2, nullptr, 0, t);
	} else if (sub == MFVideoFormat_UYVY && len >= px * 2) {
		rec.raw(PixelLayout::Uyvy, int(w), int(h), p, size_t(w) * 2, nullptr, 0, t);
	}
	b->Unlock();
}

//! HID reports of this vid:pid only, through raw input.
struct HidListener {
	HWND wnd = nullptr;
	int collections = 0;
	const Device &d;
	double t0;

	HidListener(const Device &dev, double start) : d(dev), t0(start)
	{
		wnd = CreateWindowExW(0, L"STATIC", L"uvc_probe", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr),
		                      nullptr);
		UINT n = 0;
		GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST));
		std::vector<RAWINPUTDEVICELIST> l(n);
		UINT got = n ? GetRawInputDeviceList(l.data(), &n, sizeof(RAWINPUTDEVICELIST)) : 0;
		for (UINT i = 0; got != UINT(-1) && i < got; i++) {
			if (!pathMatches(name(l[i].hDevice), d)) {
				continue;
			}
			RID_DEVICE_INFO info = {};
			info.cbSize = sizeof info;
			UINT sz = sizeof info;
			GetRawInputDeviceInfoW(l[i].hDevice, RIDI_DEVICEINFO, &info, &sz);
			RAWINPUTDEVICE r = {};
			r.usUsagePage = info.dwType == RIM_TYPEHID ? info.hid.usUsagePage : USHORT(1);
			r.usUsage = info.dwType == RIM_TYPEHID ? info.hid.usUsage : info.dwType == RIM_TYPEKEYBOARD ? USHORT(6) : USHORT(2);
			r.dwFlags = RIDEV_INPUTSINK;
			r.hwndTarget = wnd;
			if (RegisterRawInputDevices(&r, 1, sizeof r)) {
				collections++;
				printf("HID: listening to usage page 0x%02x usage 0x%02x\n", r.usUsagePage, r.usUsage);
			}
		}
	}
	~HidListener()
	{
		if (wnd) {
			DestroyWindow(wnd);
		}
	}
	HidListener(const HidListener &) = delete;
	HidListener &operator=(const HidListener &) = delete;
	static std::string
	name(HANDLE h)
	{
		UINT n = 0;
		GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, nullptr, &n);
		std::wstring w(size_t(n) + 1, 0);
		if (!n || GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, &w[0], &n) == UINT(-1)) {
			return "";
		}
		return utf8(w.c_str());
	}
	void
	pump()
	{
		MSG m;
		while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
			if (m.message == WM_INPUT) {
				input(reinterpret_cast<HRAWINPUT>(m.lParam));
			}
			DispatchMessageW(&m);
		}
	}
	void
	input(HRAWINPUT h)
	{
		UINT n = 0;
		GetRawInputData(h, RID_INPUT, nullptr, &n, sizeof(RAWINPUTHEADER));
		std::vector<uint64_t> b(n / 8 + 1); // aligned for RAWINPUT
		if (!n || GetRawInputData(h, RID_INPUT, b.data(), &n, sizeof(RAWINPUTHEADER)) == UINT(-1)) {
			return;
		}
		const RAWINPUT *r = reinterpret_cast<const RAWINPUT *>(b.data());
		if (!pathMatches(name(r->header.hDevice), d)) {
			return; // another keyboard or mouse: not ours, never printed
		}
		if (r->header.dwType == RIM_TYPEHID) {
			printf("[%7.2fs] HID report:", nowSeconds() - t0);
			for (DWORD i = 0; i < r->data.hid.dwSizeHid * r->data.hid.dwCount && i < 64; i++) {
				printf(" %02x", r->data.hid.bRawData[i]);
			}
			printf("\n");
		} else if (r->header.dwType == RIM_TYPEKEYBOARD) {
			printf("[%7.2fs] HID key: code 0x%02x %s\n", nowSeconds() - t0, r->data.keyboard.VKey,
			       (r->data.keyboard.Flags & RI_KEY_BREAK) ? "up" : "down");
		}
	}
};

} // namespace

std::vector<Device>
listDevices()
{
	std::vector<Device> v;
	forEachPort([&](const Port &p) { v.push_back(p.device); });
	return v;
}

void
listExtra()
{
	ComScope com;
	Com<ICreateDevEnum> en;
	Com<IEnumMoniker> it;
	printf("Cameras Windows offers to apps (names only):\n");
	if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, en.putVoid())) ||
	    en->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, it.put(), 0) != S_OK) {
		printf("  none\n");
		return;
	}
	while (true) {
		Com<IMoniker> m;
		if (it->Next(1, m.put(), nullptr) != S_OK) {
			break;
		}
		printf("  %s\n", monikerProp(m.get(), L"FriendlyName").c_str());
	}
}

bool
readDescriptors(const Device &d, Bytes &device, std::vector<Bytes> &configs, std::vector<std::string> &notes)
{
	bool found = false;
	forEachPort([&](const Port &p) {
		if (found || p.device.vid != d.vid || p.device.pid != d.pid || p.device.location != d.location) {
			return;
		}
		found = true;
		device = p.deviceDescriptor;
		for (int i = 0; i < device[17]; i++) {
			Bytes head, full;
			DWORD err = 0;
			bool ok = getDescriptor(p.hub, p.port, 2, uint8_t(i), 0, 9, head, err) && head.size() >= 4;
			if (ok) {
				ok = getDescriptor(p.hub, p.port, 2, uint8_t(i), 0, uint16_t(head[2] | head[3] << 8), full, err);
			}
			if (!ok) {
				notes.push_back("configuration " + std::to_string(i) + ": Windows error " + std::to_string(err) +
				                " (a sleeping device can cause this: replug it and try again at once)");
				continue;
			}
			configs.push_back(full);
		}
	});
	return !configs.empty();
}

int
runControls(const Device &d, const Decoded &dec, const Options &o)
{
	ComScope com;
	Com<IBaseFilter> f;
	if (int rc = openFilter(d, f)) {
		return rc;
	}
	DsControls c(f.get());
	printf("%-24s %-9s %-9s %-9s %-7s %-9s %-8s %s\n", "control", "current", "min", "max", "step", "default", "mode", "can do");
	for (const DsControl &x : kDs) {
		DsValue v = c.read(x);
		if (!v.supported) {
			printf("%-24s not supported [0x%08x]\n", x.name, unsigned(v.hr));
			continue;
		}
		std::string cur = v.readable ? std::to_string(v.cur) : "-";
		printf("%-24s %-9s %-9ld %-9ld %-7ld %-9ld %-8s %s%s%s\n", x.name, cur.c_str(), v.min, v.max, v.step, v.def,
		       v.readable ? modeName(v.flags) : "-", (v.caps & 1) ? "auto " : "", (v.caps & 2) ? "manual" : "",
		       v.readable ? "" : hrText(v.hr).c_str());
	}
	printf("Units: Windows gives exposure as a power of two in seconds (-5 = 1/32 s), white balance in kelvin.\n");
	Com<ICaptureGraphBuilder2> b;
	if (SUCCEEDED(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_ICaptureGraphBuilder2,
	                               b.putVoid()))) {
		printStillPin(f.get(), b.get());
	}
	printExtensionNodes(f.get(), dec, o.xuRead);
	return 0;
}

int
runSet(const Device &d, const Decoded &, const Options &o)
{
	ComScope com;
	Com<IBaseFilter> f;
	if (int rc = openFilter(d, f)) {
		return rc;
	}
	DsControls c(f.get());
	struct Planned {
		const DsControl *c;
		DsValue old;
		long value, flags;
	};
	std::vector<Planned> plan;
	for (const SetRequest &s : o.sets) {
		Planned p = {nullptr, {}, 0, 2};
		for (const DsControl &x : kDs) {
			if (s.control == x.name) {
				p.c = &x;
			}
		}
		if (!p.c) {
			fprintf(stderr, "'%s' is not a control name on Windows (see 'controls')\n", s.control.c_str());
			return 2;
		}
		p.old = c.read(*p.c);
		if (!p.old.readable) {
			fprintf(stderr, "%s: cannot read the old value, so it could not be restored; nothing was changed: %s\n", p.c->name,
			        hrText(p.old.hr).c_str());
			return 4;
		}
		long long v = 0;
		if (s.value == "auto") {
			p.flags = 1;
			v = p.old.cur;
		} else if (!parseInteger(s.value, v)) {
			fprintf(stderr, "'%s' is neither a whole number nor 'auto'\n", s.value.c_str());
			return 2;
		}
		if (!(p.old.caps & p.flags)) {
			fprintf(stderr, "%s has no %s mode\n", p.c->name, modeName(p.flags));
			return 2;
		}
		if (p.flags == 2 && (v < p.old.min || v > p.old.max)) {
			fprintf(stderr, "%s: %lld is outside %ld..%ld\n", p.c->name, v, p.old.min, p.old.max);
			return 2;
		}
		p.value = long(v);
		plan.push_back(p);
	}
	int rc = 0;
	size_t tried = 0;
	while (tried < plan.size() && !rc) {
		const Planned &p = plan[tried++];
		printf("%s: old value %ld %s, setting %ld %s\n", p.c->name, p.old.cur, modeName(p.old.flags), p.value, modeName(p.flags));
		HRESULT hr = c.set(*p.c, p.value, p.flags);
		if (FAILED(hr)) {
			fprintf(stderr, "%s: the camera refused it: %s\n", p.c->name, hrText(hr).c_str());
			rc = 4;
		} else {
			DsValue now = c.read(*p.c);
			printf("%s: now reads %ld %s\n", p.c->name, now.cur, modeName(now.flags));
		}
	}
	if (!rc) {
		holdForUser(o.seconds);
	}
	if (o.keep && !rc) {
		printf("kept (--keep); Windows may still reset it when the camera goes idle\n");
		return 0;
	}
	while (tried-- > 0) {
		const Planned &p = plan[tried];
		long flags = (p.old.flags & 3) ? (p.old.flags & 3) : 2;
		// Put the number back first, then the auto mode if that is where it was.
		HRESULT hr = (p.old.caps & 2) ? c.set(*p.c, p.old.cur, 2) : S_OK;
		if (flags == 1) {
			hr = c.set(*p.c, p.old.cur, 1);
		}
		if (SUCCEEDED(hr)) {
			printf("%s: restored to %ld %s\n", p.c->name, p.old.cur, modeName(flags));
		} else {
			fprintf(stderr, "%s: COULD NOT RESTORE: %s. Unplug and replug the camera.\n", p.c->name, hrText(hr).c_str());
			rc = 4;
		}
	}
	return rc;
}

int
runStream(const Device &d, const Options &o)
{
	ComScope com;
	HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
	if (FAILED(hr)) {
		fprintf(stderr, "Media Foundation is missing (Windows N edition?): %s\n", hrText(hr).c_str());
		return 4;
	}
	struct MfScope {
		~MfScope() { MFShutdown(); }
	} mf;

	Com<IMFAttributes> a;
	IMFActivate **list = nullptr;
	UINT32 n = 0;
	MFCreateAttributes(a.put(), 1);
	a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
	hr = MFEnumDeviceSources(a.get(), &list, &n);
	if (FAILED(hr)) {
		fprintf(stderr, "cannot list cameras: %s\n", hrText(hr).c_str());
		return 4;
	}
	Com<IMFActivate> act;
	int matches = 0;
	std::string refused;
	for (UINT32 i = 0; i < n; i++) {
		if (pathMatches(attrString(list[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK), d)) {
			std::string why = refusalReason(d.vid, d.pid, {attrString(list[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)});
			refused = why.empty() ? refused : why;
			matches++;
			list[i]->AddRef();
			*act.put() = list[i];
		}
		list[i]->Release();
	}
	CoTaskMemFree(list);
	if (!refused.empty()) {
		fprintf(stderr, "REFUSED: %s\n", refused.c_str());
		return 3;
	}
	if (matches != 1) {
		fprintf(stderr, "Windows shows %d cameras with this USB id; exactly one is needed\n", matches);
		return 4;
	}
	Com<IMFMediaSource> src;
	hr = act->ActivateObject(IID_IMFMediaSource, src.putVoid());
	Com<IMFSourceReader> rd;
	if (SUCCEEDED(hr)) {
		Com<IMFAttributes> ra;
		MFCreateAttributes(ra.put(), 1);
		ra->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE); // the camera's own bytes, never a decoded copy
		hr = MFCreateSourceReaderFromMediaSource(src.get(), ra.get(), rd.put());
	}
	if (FAILED(hr)) {
		fprintf(stderr, "cannot open the camera: %s\n", hrText(hr).c_str());
		if (src) {
			src->Shutdown();
		}
		return 4;
	}
	const DWORD stream = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
	Com<IMFMediaType> best;
	double bestScore = -1;
	printf("formats Windows offers:\n");
	for (DWORD i = 0;; i++) {
		Com<IMFMediaType> t;
		if (FAILED(rd->GetNativeMediaType(stream, i, t.put()))) {
			break;
		}
		GUID sub = {};
		UINT32 w = 0, h = 0, num = 0, den = 1;
		t->GetGUID(MF_MT_SUBTYPE, &sub);
		MFGetAttributeSize(t.get(), MF_MT_FRAME_SIZE, &w, &h);
		MFGetAttributeRatio(t.get(), MF_MT_FRAME_RATE, &num, &den);
		double fps = den ? double(num) / den : 0;
		printf("  %ux%u '%s' %.2f fps\n", w, h, mfFormat(sub).c_str(), fps);
		bool known = sub == MFVideoFormat_MJPG || sub == MFVideoFormat_NV12 || sub == MFVideoFormat_YUY2 || sub == MFVideoFormat_UYVY;
		if (!known || (o.width && int(w) != o.width) || (o.height && int(h) != o.height) || (o.fps > 0 && std::fabs(fps - o.fps) > 0.5)) {
			continue;
		}
		double score = double(w) * h * 1000 + fps + (sub == MFVideoFormat_MJPG ? 0.5 : 0);
		if (score > bestScore) {
			bestScore = score;
			t->AddRef();
			*best.put() = t.get();
		}
	}
	if (!best) {
		fprintf(stderr, "no usable format matches\n");
		src->Shutdown();
		return 2;
	}
	hr = rd->SetCurrentMediaType(stream, nullptr, best.get());
	Com<IMFMediaType> cur;
	if (SUCCEEDED(hr)) {
		hr = rd->GetCurrentMediaType(stream, cur.put());
	}
	if (FAILED(hr)) {
		fprintf(stderr, "the camera refused the format: %s\n", hrText(hr).c_str());
		src->Shutdown();
		return 4;
	}
	GUID sub = {};
	UINT32 w = 0, h = 0, num = 0, den = 1;
	cur->GetGUID(MF_MT_SUBTYPE, &sub);
	MFGetAttributeSize(cur.get(), MF_MT_FRAME_SIZE, &w, &h);
	MFGetAttributeRatio(cur.get(), MF_MT_FRAME_RATE, &num, &den);
	double seconds = o.seconds > 0 ? o.seconds : 10;
	Recorder rec(seconds, o.out);
	char neg[128];
	snprintf(neg, sizeof neg, "%ux%u '%s' %.2f fps", w, h, mfFormat(sub).c_str(), den ? double(num) / den : 0.0);
	rec.negotiated = neg;
	rec.source = "camera " + d.name() + " through Media Foundation";
	rec.fromDevice = true;
	printf("streaming: %s\n", neg);

	AudioStats audio;
	std::atomic<bool> stopAudio{false}, haveAudio{false};
	std::thread at;
	if (o.audio) {
		at = std::thread([&] { audioThread(d, audio, stopAudio, haveAudio); });
	}
	// ReadSample blocks forever on a camera that sends nothing. Shutting the source down frees it.
	std::mutex wm;
	std::condition_variable wc;
	bool finished = false;
	std::thread watchdog([&] {
		std::unique_lock<std::mutex> l(wm);
		double end = nowSeconds() + seconds + 10;
		while (!finished && !gStop && nowSeconds() < end) {
			wc.wait_for(l, std::chrono::milliseconds(100));
		}
		if (!finished) {
			src->Shutdown();
		}
	});
	size_t ticks = 0;
	while (!gStop && !rec.done()) {
		DWORD flags = 0;
		LONGLONG ts = 0;
		Com<IMFSample> s;
		hr = rd->ReadSample(stream, 0, nullptr, &flags, &ts, s.put());
		if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) {
			fprintf(stderr, "the stream stopped: %s\n", hrText(hr).c_str());
			break;
		}
		ticks += (flags & MF_SOURCE_READERF_STREAMTICK) ? 1 : 0;
		if (s) {
			handleSample(s.get(), sub, w, h, double(ts) / 1e7, rec);
		}
	}
	{
		std::lock_guard<std::mutex> l(wm);
		finished = true;
	}
	wc.notify_all();
	watchdog.join();
	stopAudio = true;
	if (at.joinable()) {
		at.join();
	}
	rd.reset();
	src->Shutdown();
	printf("gaps reported by Windows: %zu\n", ticks);
	return rec.finish(haveAudio ? &audio : nullptr);
}

int
runListen(const Device &d, const Decoded &, const Options &o)
{
	ComScope com;
	Com<IBaseFilter> f;
	if (int rc = openFilter(d, f)) {
		return rc;
	}
	double seconds = o.seconds > 0 ? o.seconds : 30;
	double t0 = nowSeconds();

	// The driver turns the status endpoint's button packet into this event.
	Com<KsControl> ks;
	HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	KSEVENTDATA data = {};
	bool armed = false;
	if (SUCCEEDED(f->QueryInterface(kIidKsControl, ks.putVoid()))) {
		KSEVENT e = {};
		e.Set = kEventSetVidCapToSti;
		e.Id = 0; // KSEVENT_VIDCAPTOSTI_EXT_TRIGGER
		e.Flags = KSEVENT_TYPE_ENABLE;
		data.NotificationType = KSEVENTF_EVENT_HANDLE;
		data.EventHandle.Event = ev;
		ULONG got = 0;
		HRESULT hr = ks->KsEvent(&e, sizeof e, &data, sizeof data, &got);
		armed = SUCCEEDED(hr);
		printf("driver button event: %s\n", armed ? "listening" : hrText(hr).c_str());
	} else {
		printf("driver button event: not available\n");
	}
	StillGraph g;
	if (o.noStream) {
		printf("video: not started (--no-stream); a button that starts a still will not show\n");
	} else if (g.start(f.get())) {
		printf("video: running, still pin %s%s\n", g.stillPin ? "connected " : "none", g.stillFormat.c_str());
	}
	HidListener hid(d, t0);
	if (!hid.collections) {
		printf("HID: this camera has no HID device\n");
	}
	DsControls ctl(f.get());
	std::vector<DsValue> before;
	for (const DsControl &x : kDs) {
		before.push_back(ctl.read(x));
	}
	printf("\n>>> PRESS THE CAMERA'S BUTTONS NOW, one at a time, %.0f s <<<\n", seconds);
	bool present = true;
	double next = nowSeconds() + 1;
	while (!gStop && nowSeconds() - t0 < seconds) {
		DWORD w = MsgWaitForMultipleObjects(1, &ev, FALSE, 100, QS_ALLINPUT);
		if (w == WAIT_OBJECT_0) {
			printf("[%7.2fs] BUTTON: the driver reported the camera's trigger\n", nowSeconds() - t0);
		}
		hid.pump();
		if (nowSeconds() < next) {
			continue;
		}
		next = nowSeconds() + 1;
		bool here = false;
		for (const Device &x : listDevices()) {
			here = here || (x.vid == d.vid && x.pid == d.pid);
		}
		if (here != present) {
			present = here;
			printf("[%7.2fs] USB: the camera %s\n", nowSeconds() - t0, present ? "came back" : "DISCONNECTED");
		}
		for (size_t i = 0; present && i < before.size(); i++) {
			if (!before[i].readable) {
				continue;
			}
			DsValue v = ctl.read(kDs[i]);
			if (v.readable && (v.cur != before[i].cur || v.flags != before[i].flags)) {
				printf("[%7.2fs] control %s changed: %ld -> %ld (may also be the auto mode at work)\n", nowSeconds() - t0,
				       kDs[i].name, before[i].cur, v.cur);
				before[i] = v;
			}
		}
	}
	if (!o.noStream) {
		printf("video frames seen: %zu, still images: %zu\n", g.video.frames(), g.still.frames());
	}
	g.stop();
	if (armed) {
		ULONG got = 0;
		ks->KsEvent(nullptr, 0, &data, sizeof data, &got); // disable
	}
	CloseHandle(ev);
	if (!o.out.empty() && !g.still.last.empty() && makeDir(o.out)) {
		writeFile(o.out + "/button_still.bin", g.still.last.data(), g.still.last.size());
	}
	printf("done\n");
	return 0;
}

int
runStill(const Device &d, const Decoded &, const Options &o)
{
	ComScope com;
	Com<IBaseFilter> f;
	if (int rc = openFilter(d, f)) {
		return rc;
	}
	StillGraph g;
	if (!g.start(f.get())) {
		return 4;
	}
	if (!g.stillPin) {
		printf("RESULT: no still pin, so Windows cannot fire this camera's shutter through the video class\n");
		return 4;
	}
	printf("still format: %s\n", g.stillFormat.c_str());
	for (int i = 0; i < 50 && !gStop && g.video.frames() < 30; i++) {
		sleepMs(100);
	}
	size_t early = g.still.frames();
	printf("video running (%zu frames); firing the standard still trigger once\n", g.video.frames());
	Com<IAMVideoControl> vc;
	long mode = 0;
	HRESULT hr = f->QueryInterface(IID_IAMVideoControl, vc.putVoid());
	if (SUCCEEDED(hr)) {
		vc->GetMode(g.stillPin.get(), &mode);
		hr = vc->SetMode(g.stillPin.get(), mode | 8); // VideoControlFlag_Trigger
	}
	if (FAILED(hr)) {
		printf("RESULT: the trigger was refused: %s\n", hrText(hr).c_str());
		return 4;
	}
	for (int i = 0; i < 100 && !gStop && g.still.frames() == early; i++) {
		sleepMs(50);
	}
	bool ok = g.still.frames() > early;
	g.stop();
	if (!ok) {
		printf("RESULT: the trigger was accepted but no image came within 5 s\n");
		return 4;
	}
	printf("RESULT: the camera delivered a still, %zu bytes\n", g.still.last.size());
	JpegInfo j = parseJpeg(g.still.last.data(), g.still.last.size());
	if (j.valid) {
		printf("jpeg: %dx%d, %s, quality about %d\n", j.width, j.height, j.subsampling.c_str(), j.quality);
	}
	if (!o.out.empty()) {
		std::string p = o.out + (j.valid ? "/still.jpg" : "/still.bin");
		bool saved = makeDir(o.out) && writeFile(p, g.still.last.data(), g.still.last.size());
		printf("%s %s\n", saved ? "saved" : "COULD NOT SAVE", p.c_str());
	}
	return 0;
}

int
runMovieFile(const Options &)
{
	return -1;
}

} // namespace uvcprobe
