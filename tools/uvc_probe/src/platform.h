// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "controls.h"
#include "media.h"

#include <atomic>

namespace uvcprobe {

struct Options {
	std::string command, name, out, input, fromFile, location;
	int vid = 0x0733, pid = 0x011a;
	double seconds = 0; // 0 = the command's default
	int width = 0, height = 0;
	double fps = 0;
	bool raw = false, keep = false, audio = false, xuRead = false, noStream = false;
	std::vector<SetRequest> sets;
};

struct Device {
	uint16_t vid = 0, pid = 0;
	std::vector<std::string> names; // first = product name; every name the system knows follows
	std::string location, speed;
	bool video = false;
	std::string refusal; // not empty: never open
	const std::string
	name() const
	{
		return names.empty() ? "(no name)" : names[0];
	}
};

//! Set by Ctrl+C. Every wait checks it.
extern std::atomic<bool> gStop;
double nowSeconds();
void sleepMs(int ms);
//! Wait for --seconds, Enter, or Ctrl+C.
void holdForUser(double seconds);

// Implemented per OS. Callers have already applied the refusal rule.
std::vector<Device> listDevices();
void listExtra(); // cameras that are not USB devices
bool readDescriptors(const Device &d, Bytes &device, std::vector<Bytes> &configs, std::vector<std::string> &notes);
int runControls(const Device &d, const Decoded &dec, const Options &o);
int runSet(const Device &d, const Decoded &dec, const Options &o);
int runStream(const Device &d, const Options &o);
int runListen(const Device &d, const Decoded &dec, const Options &o);
int runStill(const Device &d, const Decoded &dec, const Options &o);
//! Play a movie file through the same frame handler as the camera; -1 = not a movie this OS reads here.
int runMovieFile(const Options &o);

} // namespace uvcprobe
