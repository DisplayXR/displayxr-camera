// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
#include "controls.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace uvcprobe {
namespace {

enum : uint8_t {
	SET_CUR = 0x01,
	GET_CUR = 0x81,
	GET_MIN = 0x82,
	GET_MAX = 0x83,
	GET_RES = 0x84,
	GET_LEN = 0x85,
	GET_INFO = 0x86,
	GET_DEF = 0x87,
};

std::string
get(const ControlTransport &t, uint8_t vc, uint8_t unit, uint8_t selector, uint8_t req, uint8_t *data, uint16_t n)
{
	if (!(req & 0x80)) {
		return "internal error: not a GET request";
	}
	return t({0xA1, req, uint16_t(selector << 8), uint16_t(unit << 8 | vc), n}, data);
}

long long
toNumber(const Bytes &b, bool isSigned)
{
	unsigned long long v = 0;
	for (size_t i = 0; i < b.size() && i < 8; i++) {
		v |= (unsigned long long)b[i] << (8 * i);
	}
	if (isSigned && !b.empty() && b.size() < 8 && (b.back() & 0x80)) {
		v |= ~0ull << (8 * b.size());
	}
	return (long long)v;
}

std::string
toHex(const Bytes &b)
{
	std::string s = "0x";
	char t[4];
	for (uint8_t v : b) {
		snprintf(t, sizeof t, "%02x", v);
		s += t;
	}
	return s;
}

const Unit *
unitFor(const Decoded &d, const StdControl &c)
{
	for (const Unit &u : d.units) {
		if (u.kind == c.kind && u.bit(c.bit)) {
			return &u;
		}
	}
	return nullptr;
}

ControlReading
readOne(const ControlTransport &t, const Unit &u, const StdControl &c)
{
	ControlReading r;
	r.control = &c;
	r.unit = u.id;
	r.vcInterface = u.vcInterface;
	uint8_t info = 0;
	std::string e = get(t, u.vcInterface, u.id, c.selector, GET_INFO, &info, 1);
	if (e.empty()) {
		r.info = info;
	} else {
		r.problem = "GET_INFO: " + e;
	}
	auto value = [&](uint8_t req, std::string &text, long long &num) {
		Bytes b(c.size);
		std::string err = get(t, u.vcInterface, u.id, c.selector, req, b.data(), c.size);
		if (!err.empty()) {
			text = "-";
			if (req == GET_CUR) {
				r.problem += (r.problem.empty() ? "GET_CUR: " : "; GET_CUR: ") + err;
			}
			return false;
		}
		num = toNumber(b, c.isSigned);
		// Several fields packed together are shown as bytes, not as one number.
		bool scalar = c.settable || c.size == 1;
		text = scalar ? std::to_string(num) : toHex(b);
		if (req == GET_CUR) {
			r.curRaw = b;
		}
		return true;
	};
	long long x = 0;
	r.haveCur = value(GET_CUR, r.cur, r.curValue);
	bool lo = value(GET_MIN, r.min, r.minValue);
	bool hi = value(GET_MAX, r.max, r.maxValue);
	r.haveRange = lo && hi && r.maxValue > r.minValue;
	value(GET_RES, r.res, x);
	value(GET_DEF, r.def, x);
	return r;
}

std::string
setCur(const ControlTransport &t, const ControlReading &r, const Bytes &b)
{
	// Guard against any future caller: only a settable control from the table.
	if (!r.control || !r.control->settable || findControl(r.control->name) != r.control ||
	    r.control->kind == UnitKind::Extension || b.size() != r.control->size) {
		return "internal error: refused";
	}
	Bytes copy = b;
	return t({0x21, SET_CUR, uint16_t(r.control->selector << 8), uint16_t(r.unit << 8 | r.vcInterface), uint16_t(b.size())},
	         copy.data());
}

} // namespace

bool
parseInteger(const std::string &s, long long &v)
{
	char *end = nullptr;
	errno = 0;
	v = strtoll(s.c_str(), &end, 0);
	return !s.empty() && *end == 0 && errno == 0;
}

std::vector<ControlReading>
readControls(const Decoded &d, const ControlTransport &t)
{
	std::vector<ControlReading> out;
	for (const Unit &u : d.units) {
		for (const StdControl &c : standardControls()) {
			if (u.kind == c.kind && u.bit(c.bit)) {
				out.push_back(readOne(t, u, c));
			}
		}
	}
	return out;
}

void
printControls(const std::vector<ControlReading> &v)
{
	if (v.empty()) {
		printf("The descriptors advertise no camera terminal or processing unit controls.\n");
		return;
	}
	printf("%-26s %-5s %-10s %-10s %-10s %-10s %-10s %s\n", "control", "unit", "current", "min", "max", "step", "default",
	       "access");
	for (const ControlReading &r : v) {
		std::string a = r.info < 0 ? "?" : "";
		if (r.info >= 0) {
			a = std::string(r.info & 1 ? "read " : "") + (r.info & 2 ? "write " : "") + (r.info & 4 ? "disabled-by-auto " : "") +
			    (r.info & 8 ? "auto-update " : "");
		}
		printf("%-26s %-5u %-10s %-10s %-10s %-10s %-10s %s%s%s\n", r.control->name, r.unit, r.cur.c_str(), r.min.c_str(),
		       r.max.c_str(), r.res.c_str(), r.def.c_str(), a.c_str(), r.problem.empty() ? "" : " ", r.problem.c_str());
	}
	printf("Units: exposure-absolute is in 0.1 ms, wb-temperature in kelvin, focus-absolute in mm.\n"
	       "ae-mode: 1 manual, 2 auto, 4 shutter priority, 8 aperture priority (its step column is the set of modes).\n");
}

void
printExtensionControls(const Decoded &d, const ControlTransport &t, bool values)
{
	for (const Unit &u : d.units) {
		if (u.kind != UnitKind::Extension) {
			continue;
		}
		printf("extension unit %u %s\n", u.id, u.guid.c_str());
		for (unsigned b = 0; b < u.controls.size() * 8 && b < 255; b++) {
			if (!u.bit(b)) {
				continue;
			}
			uint8_t sel = uint8_t(b + 1);
			uint8_t len[2] = {}, info = 0;
			std::string e = get(t, u.vcInterface, u.id, sel, GET_LEN, len, 2);
			std::string e2 = get(t, u.vcInterface, u.id, sel, GET_INFO, &info, 1);
			unsigned n = len[0] | len[1] << 8;
			printf("  selector %u: length %s, info %s", sel, e.empty() ? std::to_string(n).c_str() : e.c_str(),
			       e2.empty() ? toHex({info}).c_str() : e2.c_str());
			if (values && e.empty() && n > 0 && n <= 1024) {
				Bytes v(n);
				std::string e3 = get(t, u.vcInterface, u.id, sel, GET_CUR, v.data(), uint16_t(n));
				printf(", current %s", e3.empty() ? toHex(v).c_str() : e3.c_str());
			}
			printf("\n");
		}
	}
}

int
setStandard(const Decoded &d, const ControlTransport &t, const std::vector<SetRequest> &sets, bool keep,
            const std::function<void()> &hold)
{
	struct Planned {
		ControlReading before;
		Bytes value;
		long long number;
	};
	std::vector<Planned> plan;
	// Check everything before changing anything.
	for (const SetRequest &s : sets) {
		const StdControl *c = findControl(s.control);
		if (!c) {
			fprintf(stderr, "'%s' is not a standard control name (see 'controls')\n", s.control.c_str());
			return 2;
		}
		if (!c->settable) {
			fprintf(stderr, "'%s' is read-only in this tool\n", c->name);
			return 2;
		}
		const Unit *u = unitFor(d, *c);
		if (!u) {
			fprintf(stderr, "the camera does not advertise '%s'\n", c->name);
			return 2;
		}
		Planned p;
		p.before = readOne(t, *u, *c);
		if (!parseInteger(s.value, p.number)) {
			fprintf(stderr, "'%s' is not a whole number\n", s.value.c_str());
			return 2;
		}
		if (!p.before.haveCur) {
			fprintf(stderr, "%s: cannot read the old value (%s), so it could not be restored; nothing was changed\n", c->name,
			        p.before.problem.c_str());
			return 4;
		}
		long long lo = c->isSigned ? -(1ll << (8 * c->size - 1)) : 0;
		long long hi = c->isSigned ? (1ll << (8 * c->size - 1)) - 1 : (1ll << (8 * c->size)) - 1;
		if (p.before.haveRange && std::string(c->name) != "ae-mode") {
			lo = p.before.minValue;
			hi = p.before.maxValue;
		}
		if (p.number < lo || p.number > hi) {
			fprintf(stderr, "%s: %lld is outside %lld..%lld\n", c->name, p.number, lo, hi);
			return 2;
		}
		for (unsigned i = 0; i < c->size; i++) {
			p.value.push_back(uint8_t((unsigned long long)p.number >> (8 * i)));
		}
		plan.push_back(p);
	}
	int rc = 0;
	size_t attempted = 0;
	for (; attempted < plan.size(); attempted++) {
		const Planned &p = plan[attempted];
		printf("%s: old value %s, setting %lld\n", p.before.control->name, p.before.cur.c_str(), p.number);
		std::string e = setCur(t, p.before, p.value);
		if (!e.empty()) {
			fprintf(stderr, "%s: the camera refused it: %s\n", p.before.control->name, e.c_str());
			if (p.before.info >= 0 && (p.before.info & 4)) {
				fprintf(stderr, "  it is disabled while the matching auto mode is on; set the auto mode to manual first\n");
			}
			rc = 4;
			attempted++; // a failed request may still have had an effect
			break;
		}
		ControlReading now = readOne(t, *unitFor(d, *p.before.control), *p.before.control);
		printf("%s: now reads %s\n", p.before.control->name, now.cur.c_str());
	}
	fflush(stdout);
	if (rc == 0) {
		hold();
	}
	if (keep && rc == 0) {
		printf("kept (--keep)\n");
		return 0;
	}
	for (size_t i = attempted; i-- > 0;) {
		const ControlReading &r = plan[i].before;
		std::string e = setCur(t, r, r.curRaw);
		if (e.empty()) {
			printf("%s: restored to %s\n", r.control->name, r.cur.c_str());
		} else {
			fprintf(stderr, "%s: COULD NOT RESTORE %s: %s. Unplug and replug the camera.\n", r.control->name, r.cur.c_str(),
			        e.c_str());
			rc = 4;
		}
	}
	return rc;
}

} // namespace uvcprobe
