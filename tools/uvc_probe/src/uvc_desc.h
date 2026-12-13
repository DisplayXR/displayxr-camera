// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// Pure USB descriptor decoder. Bytes in, text and facts out. No OS calls, no
// I/O. Every read is bounds-checked: the bytes come from a device and may be
// wrong.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uvcprobe {

using Bytes = std::vector<uint8_t>;

struct Endpoint {
	uint8_t address = 0, attributes = 0, interval = 0;
	uint16_t maxPacket = 0;
	bool isInterruptIn() const { return (address & 0x80) && (attributes & 3) == 3; }
};

struct Interface {
	int config = 0;
	uint8_t number = 0, alt = 0, cls = 0, sub = 0, proto = 0;
	std::vector<Endpoint> endpoints;
};

enum class UnitKind { Camera, Processing, Extension };

struct Unit {
	UnitKind kind = UnitKind::Camera;
	uint8_t id = 0, vcInterface = 0;
	Bytes controls; // bmControls, little endian
	std::string guid;
	uint8_t guidRaw[16] = {};
	uint8_t numControls = 0;
	bool bit(unsigned n) const { return n / 8 < controls.size() && ((controls[n / 8] >> (n % 8)) & 1); }
};

struct VideoFrame {
	uint8_t iface = 0, formatIndex = 0, frameIndex = 0;
	std::string format;
	uint32_t width = 0, height = 0;
	std::vector<uint32_t> intervals; // 100 ns; {min, max, step} when continuous
	bool continuous = false, still = false;
};

struct StreamHeader {
	uint8_t iface = 0, endpoint = 0, stillMethod = 0, triggerSupport = 0, triggerUsage = 0;
	bool complete = false;
};

struct StillSize {
	uint8_t iface = 0;
	uint32_t width = 0, height = 0;
};

struct Decoded {
	std::vector<std::string> lines;    // human-readable dump
	std::vector<std::string> warnings; // anything malformed
	std::vector<Interface> interfaces;
	std::vector<Unit> units;
	std::vector<VideoFrame> frames;
	std::vector<StreamHeader> streams;
	std::vector<StillSize> stills;
	uint8_t deviceClass = 0;
	bool hasVideoControl() const;
	const Endpoint *statusEndpoint() const; // interrupt IN on a VideoControl interface
};

//! @p configs are complete configuration descriptors (wTotalLength bytes each).
Decoded decodeDescriptors(const Bytes &device, const std::vector<Bytes> &configs);

enum class Verdict { No, Yes, Unknown };
struct Answer {
	char group; // 'a' controls, 'b' camera shutter, 'c' button
	std::string what;
	Verdict verdict;
	std::string because; // the descriptor field that says so
};
std::vector<Answer> summarize(const Decoded &d);
const char *verdictName(Verdict v);

//! One standard camera-terminal / processing-unit control.
struct StdControl {
	const char *name;
	UnitKind kind;
	uint8_t bit, selector, size;
	bool isSigned;
	bool settable; // a single absolute value; nothing that starts a motion
};
const std::vector<StdControl> &standardControls();
const StdControl *findControl(const std::string &name);

//! Text for a VideoControl status interrupt packet (UVC 1.5 section 2.4.2.2).
std::string describeStatusPacket(const uint8_t *p, size_t n);

//! Round-trippable hex dump ("describe --raw" / "describe --from-file").
std::string formatDump(const Bytes &device, const std::vector<Bytes> &configs);
bool parseDump(const std::string &text, Bytes &device, std::vector<Bytes> &configs, std::string &err);

} // namespace uvcprobe
