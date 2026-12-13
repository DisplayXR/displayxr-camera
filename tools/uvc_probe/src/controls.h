// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
//
// USB video class control requests over any transport. The transport is a
// function, so the rules here are unit-tested without a device:
//   - GET requests only, except setStandard()
//   - setStandard() reaches nothing but a settable standard control on a camera
//     terminal or processing unit that advertises it. There is no code path
//     that can SET an extension unit.
#pragma once

#include "uvc_desc.h"

#include <functional>

namespace uvcprobe {

struct ControlRequest {
	uint8_t requestType, request;
	uint16_t value, index, length;
};
//! Returns "" on success, else a short reason. @p data is length bytes, in or out.
using ControlTransport = std::function<std::string(const ControlRequest &, uint8_t *data)>;

struct ControlReading {
	const StdControl *control = nullptr;
	uint8_t unit = 0, vcInterface = 0;
	int info = -1;                                // GET_INFO, -1 = failed
	std::string cur, min, max, res, def, problem; // decoded text
	long long curValue = 0, minValue = 0, maxValue = 0;
	bool haveCur = false, haveRange = false;
	Bytes curRaw;
};

std::vector<ControlReading> readControls(const Decoded &d, const ControlTransport &t);
void printControls(const std::vector<ControlReading> &r);
//! Length and info of each extension control; values only when @p values.
void printExtensionControls(const Decoded &d, const ControlTransport &t, bool values);

struct SetRequest {
	std::string control, value;
};
//! Sets each in order, calls @p hold, then restores in reverse unless @p keep.
int setStandard(const Decoded &d, const ControlTransport &t, const std::vector<SetRequest> &sets, bool keep,
                const std::function<void()> &hold);

bool parseInteger(const std::string &s, long long &v);

} // namespace uvcprobe
