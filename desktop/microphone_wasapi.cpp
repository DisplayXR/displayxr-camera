// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  See microphone_wasapi.h.
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <initguid.h>
#include <windows.h>
#include <objbase.h>

#include <mmdeviceapi.h> // before the property keys
#include <mmreg.h>

#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>

#include "microphone_wasapi.h"

#include "log.h"
#include "mono_clock.h"

#include <algorithm>

namespace dxrcam {

namespace {

constexpr REFERENCE_TIME kBuffer = 10000000; // 1 s, in 100 ns

template <typename T> class Com
{
public:
	Com() = default;
	Com(const Com &) = delete;
	Com &
	operator=(const Com &) = delete;
	~Com()
	{
		if (p != nullptr) {
			p->Release();
		}
	}
	T *
	operator->() const
	{
		return p;
	}
	T *p = nullptr;
};

//! COM for this thread; a thread that has it in another mode keeps that.
struct ComScope
{
	const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	~ComScope()
	{
		if (SUCCEEDED(hr)) {
			CoUninitialize();
		}
	}
};

std::string
utf8(const wchar_t *w)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s((size_t)std::max(n, 1), '\0');
	if (n > 0) {
		WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	}
	s.resize(s.size() - 1);
	return s;
}

std::string
name_of(IMMDevice *d)
{
	Com<IPropertyStore> props;
	std::string out;
	if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props.p))) {
		PROPVARIANT v;
		PropVariantInit(&v);
		if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal != nullptr) {
			out = utf8(v.pwszVal);
		}
		PropVariantClear(&v);
	}
	return out;
}

bool
make_enumerator(Com<IMMDeviceEnumerator> *e)
{
	return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
	                                  (void **)&e->p));
}

} // namespace

WasapiMicrophone::~WasapiMicrophone()
{
	close();
}

MicPermission
WasapiMicrophone::permission()
{
	return system_mic_permission();
}

void
WasapiMicrophone::ask()
{
	ask_system_mic_permission();
}

std::vector<std::string>
WasapiMicrophone::names()
{
	const ComScope com;
	std::vector<std::string> out;
	ids_.clear();
	Com<IMMDeviceEnumerator> e;
	Com<IMMDeviceCollection> all;
	UINT n = 0;
	if (!make_enumerator(&e) || FAILED(e->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &all.p)) ||
	    FAILED(all->GetCount(&n))) {
		return out;
	}
	for (UINT i = 0; i < n; i++) {
		Com<IMMDevice> d;
		LPWSTR id = nullptr;
		if (FAILED(all->Item(i, &d.p)) || FAILED(d->GetId(&id))) {
			continue;
		}
		const std::string name = name_of(d.p);
		if (!name.empty()) {
			ids_.push_back(id);
			out.push_back(name);
		}
		CoTaskMemFree(id);
	}
	return out;
}

bool
WasapiMicrophone::open(int index, Sink sink, std::string *why)
{
	close();
	if (ids_.empty()) {
		*why = "no microphone was found";
		return false;
	}
	sink_ = std::move(sink);
	quit_ = lost_ = false;
	opened_ = 0;
	const std::wstring id = index >= 0 && index < (int)ids_.size() ? ids_[(size_t)index] : std::wstring();
	thread_ = std::thread([this, id] { run(id); });
	bool ok;
	{
		std::unique_lock<std::mutex> lk(mutex_);
		cv_.wait(lk, [this] { return opened_ != 0; });
		ok = opened_ > 0;
	}
	if (!ok) {
		close();
		*why = "the microphone could not be opened";
	}
	return ok;
}

void
WasapiMicrophone::close()
{
	quit_ = true;
	if (thread_.joinable()) {
		thread_.join();
	}
}

void
WasapiMicrophone::run(std::wstring id)
{
	const ComScope com;
	const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	const auto opened = [this](bool ok) {
		{
			std::lock_guard<std::mutex> lk(mutex_);
			opened_ = ok ? 1 : -1;
		}
		cv_.notify_all();
	};

	// 48 kHz stereo float; Windows converts what the device has.
	WAVEFORMATEX f = {};
	f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
	f.nChannels = 2;
	f.nSamplesPerSec = kMicRate;
	f.wBitsPerSample = 32;
	f.nBlockAlign = 8;
	f.nAvgBytesPerSec = kMicRate * 8;

	Com<IMMDeviceEnumerator> e;
	Com<IMMDevice> device;
	Com<IAudioClient> client;
	Com<IAudioCaptureClient> capture;
	const char *step = "the device list";
	HRESULT hr = event != nullptr && make_enumerator(&e) ? S_OK : E_FAIL;
	if (SUCCEEDED(hr)) {
		step = "the device";
		hr = id.empty() ? e->GetDefaultAudioEndpoint(eCapture, eConsole, &device.p) : e->GetDevice(id.c_str(), &device.p);
	}
	if (SUCCEEDED(hr)) {
		step = "its client";
		hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client.p);
	}
	bool raw = false;
	if (SUCCEEDED(hr)) {
		// Without the effects for calls that a computer puts on every microphone: they cut quiet
		// sound to nothing and make the two channels one. A device that cannot: as it comes.
		Com<IAudioClient2> client2;
		if (SUCCEEDED(client->QueryInterface(__uuidof(IAudioClient2), (void **)&client2.p))) {
			AudioClientProperties props = {};
			props.cbSize = sizeof(props);
			props.eCategory = AudioCategory_Other;
			props.Options = AUDCLNT_STREAMOPTIONS_RAW;
			raw = SUCCEEDED(client2->SetClientProperties(&props));
		}
		step = "its format";
		hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
		                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
		                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
		                        kBuffer, 0, &f, nullptr);
	}
	if (SUCCEEDED(hr)) {
		step = "its event";
		hr = client->SetEventHandle(event);
	}
	if (SUCCEEDED(hr)) {
		step = "its capture service";
		hr = client->GetService(__uuidof(IAudioCaptureClient), (void **)&capture.p);
	}
	UINT32 buffer = 0;
	if (SUCCEEDED(hr)) {
		client->GetBufferSize(&buffer);
		step = "its start";
		hr = client->Start();
	}
	if (FAILED(hr)) {
		LOGW("microphone: not opened: %s failed (0x%08lx)", step, (unsigned long)hr);
		opened(false);
		if (event != nullptr) {
			CloseHandle(event);
		}
		return;
	}
	LOGW("microphone: %s%s: %s, a buffer of %u ms", name_of(device.p).c_str(), id.empty() ? " (the system's default)" : "",
	     raw ? "unprocessed" : "with the system's effects", (unsigned)(buffer * 1000ULL / kMicRate));
	opened(true);

	DWORD task = 0;
	const HANDLE urgent = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
	MicClock clock; // for a block without a time of its own
	std::vector<float> silence;
	uint64_t blocks = 0, frames_in = 0, holes = 0;
	int64_t first = 0, last = 0, longest = 0;
	while (!quit_ && SUCCEEDED(hr)) {
		WaitForSingleObject(event, 100);
		while (!quit_) {
			BYTE *data = nullptr;
			UINT32 frames = 0;
			DWORD flags = 0;
			UINT64 position = 0, qpc = 0;
			hr = capture->GetBuffer(&data, &frames, &flags, &position, &qpc);
			if (hr != S_OK) { // AUDCLNT_S_BUFFER_EMPTY is a success
				break;
			}
			const int64_t now = mono_now_ns();
			ClipSound c;
			c.data = (const float *)data;
			c.frames = frames;
			if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
				silence.assign((size_t)frames * 2, 0.0f);
				c.data = silence.data();
			}
			// The performance counter in 100 ns: the clock of mono_now_ns() on Windows.
			const int64_t t = (int64_t)qpc * 100;
			const bool timed = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0 && t <= now && now - t < 3000000000LL;
			c.timestamp_ns = timed ? t : clock.stamp(now, frames);
			if (frames > 0) {
				sink_(c);
				if (blocks == 0) {
					first = now;
				} else {
					longest = std::max(longest, now - last);
					holes += (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0 ? 1 : 0;
				}
				last = now;
				blocks++;
				frames_in += frames;
			}
			hr = capture->ReleaseBuffer(frames);
			if (FAILED(hr)) {
				break;
			}
		}
	}
	if (FAILED(hr)) {
		LOGW("microphone: it stopped (0x%08lx)", (unsigned long)hr);
		lost_ = true;
	}
	client->Stop();
	LOGW("microphone: %llu blocks, %.3f s of sound in %.3f s, %llu holes; longest wait for one %.1f ms",
	     (unsigned long long)blocks, (double)frames_in / kMicRate, (double)(last - first) / 1e9,
	     (unsigned long long)holes, (double)longest / 1e6);
	if (urgent != nullptr) {
		AvRevertMmThreadCharacteristics(urgent);
	}
	CloseHandle(event);
}

} // namespace dxrcam
