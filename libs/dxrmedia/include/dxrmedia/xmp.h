// SPDX-License-Identifier: Apache-2.0
//
// dxrmedia — XMP packet and Calibration JSON (FORMAT.md 1.3, 1.5).
#pragma once

#include "dxrmedia/metadata.h"

#include <string>

namespace dxrmedia {

// A complete XMP packet (<?xpacket ...?> ... <?xpacket end="w"?>), UTF-8, with one
// rdf:Description carrying the dxr: attributes of `m` that are present. dxr:Version
// is always written (kFormatVersion).
std::string xmp_serialize(const StereoMeta& m);

// Parse a packet. Tolerant: the dxr namespace is found by URI (any prefix), and both
// the attribute form (dxr:X="v") and the element form (<dxr:X>v</dxr:X>, what
// exiftool writes when it rewrites a packet) are read. Unknown attributes are
// ignored; a value that does not parse as its type is ignored (left absent).
// Returns true when the packet has a dxr:Version (i.e. it is ours, FORMAT.md 4).
bool xmp_parse(const std::string& packet, StereoMeta& out);

// Calibration JSON, compact, one line.
std::string calibration_to_json(const Calibration& c);
// Returns false (and leaves `out` unspecified) when the text is not valid JSON or
// not an object. Missing members keep their defaults; a member of the wrong type
// is ignored.
bool calibration_from_json(const std::string& json, Calibration& out);

// Locale-independent shortest round-trip decimal (no exponent), e.g. "0.0125".
// Used for every number in XMP and JSON.
std::string format_number(double v);
bool parse_number(const std::string& s, double& out);

}  // namespace dxrmedia
