// Copyright 2026, DisplayXR contributors
// SPDX-License-Identifier: Apache-2.0
#include "media.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace uvcprobe {
namespace {

std::string
fmt(const char *f, double a, double b = 0, double c = 0)
{
	char s[256];
	snprintf(s, sizeof s, f, a, b, c);
	return s;
}

bool
isAlpha(char c)
{
	return isalpha((unsigned char)c) != 0;
}

// "IR" as a word of its own ("Integrated IR Camera", "cam_ir2") or as a
// capital prefix ("IRCamera"), but not inside "Mirror" or "Wireless".
bool
hasIrWord(const std::string &s)
{
	for (size_t i = 0; i + 1 < s.size(); i++) {
		if (tolower((unsigned char)s[i]) != 'i' || tolower((unsigned char)s[i + 1]) != 'r') {
			continue;
		}
		bool startOk = i == 0 || !isAlpha(s[i - 1]) ||
		               (s[i] == 'I' && s[i + 1] == 'R' && islower((unsigned char)s[i - 1]));
		bool endOk = i + 2 >= s.size() || !isAlpha(s[i + 2]) ||
		             (s[i] == 'I' && s[i + 1] == 'R' && isupper((unsigned char)s[i + 2]) && i + 3 < s.size() &&
		              islower((unsigned char)s[i + 3]));
		if (startOk && endOk) {
			return true;
		}
	}
	return false;
}

// Annex K luminance table, zigzag order.
const uint8_t kLuma[64] = {16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16, 19, 24,  40,  26, 24, 22, 22, 24, 49,
                           35, 37, 29, 40, 58, 51, 61, 60, 57, 51, 56, 55, 64, 72, 92,  78,  64, 68, 87, 69, 55, 56,
                           80, 109, 81, 87, 95, 98, 103, 104, 103, 62, 77, 113, 121, 112, 100, 120, 92, 101, 103, 99};

int
scaled(int base, int quality)
{
	int s = quality < 50 ? 5000 / quality : 200 - quality * 2;
	return std::min(255, std::max(1, (base * s + 50) / 100));
}

uint8_t
clamp8(int v)
{
	return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
}

Bytes
toPpm(PixelLayout l, int w, int h, const uint8_t *p0, size_t s0, const uint8_t *p1, size_t s1)
{
	char head[64];
	int n = snprintf(head, sizeof head, "P6\n%d %d\n255\n", w, h);
	Bytes out(size_t(n) + size_t(w) * h * 3);
	memcpy(out.data(), head, size_t(n));
	uint8_t *d = out.data() + n;
	for (int y = 0; y < h; y++) {
		const uint8_t *a = p0 + s0 * y;
		const uint8_t *c = l == PixelLayout::Nv12 ? p1 + s1 * (y / 2) : nullptr;
		for (int x = 0; x < w; x++) {
			int Y, U, V, e = x & ~1;
			if (l == PixelLayout::Nv12) {
				Y = a[x], U = c[e], V = c[e + 1];
			} else if (l == PixelLayout::Yuy2) {
				Y = a[x * 2], U = a[e * 2 + 1], V = a[e * 2 + 3];
			} else {
				Y = a[x * 2 + 1], U = a[e * 2], V = a[e * 2 + 2];
			}
			// BT.709 video range; for looking at, not for measuring color.
			int yy = 298 * (Y - 16), u = U - 128, v = V - 128;
			*d++ = clamp8((yy + 459 * v + 128) >> 8);
			*d++ = clamp8((yy - 55 * u - 136 * v + 128) >> 8);
			*d++ = clamp8((yy + 541 * u + 128) >> 8);
		}
	}
	return out;
}

} // namespace

std::string
refusalReason(uint16_t vid, uint16_t pid, const std::vector<std::string> &names)
{
	if (vid == 0x04f2 && pid == 0xb70c) {
		return "USB id 04f2:b70c is a display's eye-tracking camera";
	}
	for (const std::string &n : names) {
		std::string low = n;
		for (char &c : low) {
			c = char(tolower((unsigned char)c));
		}
		for (const char *w : {"track", "infrared", "infra-red", "depth"}) {
			if (low.find(w) != std::string::npos) {
				return "its name \"" + n + "\" contains \"" + w + "\"";
			}
		}
		if (hasIrWord(n)) {
			return "its name \"" + n + "\" contains \"IR\"";
		}
	}
	return "";
}

JpegInfo
parseJpeg(const uint8_t *p, size_t n)
{
	JpegInfo j;
	if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) {
		j.error = "does not start with a JPEG marker";
		return j;
	}
	size_t end = n;
	while (end > 2 && p[end - 1] == 0) { // cameras pad payloads with zeros
		end--;
	}
	j.endMarker = p[end - 2] == 0xFF && p[end - 1] == 0xD9;
	size_t o = 2;
	while (o + 4 <= n) {
		if (p[o] != 0xFF) {
			j.error = "broken marker chain";
			return j;
		}
		uint8_t m = p[o + 1];
		if (m == 0xFF) {
			o++;
			continue;
		}
		size_t len = size_t(p[o + 2]) << 8 | p[o + 3];
		if (len < 2 || o + 2 + len > n) {
			j.error = "segment runs past the end";
			return j;
		}
		const uint8_t *s = p + o + 4;
		size_t sl = len - 2;
		if (m == 0xDB) {
			size_t k = 0;
			while (k < sl) {
				bool wide = (s[k] >> 4) != 0;
				int id = s[k] & 15;
				size_t need = wide ? 128 : 64;
				k++;
				if (k + need > sl) {
					j.error = "quantisation table truncated";
					return j;
				}
				if (id == 0) {
					int q[64];
					for (int i = 0; i < 64; i++) {
						q[i] = wide ? s[k + i * 2] << 8 | s[k + i * 2 + 1] : s[k + i];
					}
					long best = -1;
					for (int t = 1; t <= 100; t++) {
						long err = 0;
						for (int i = 0; i < 64; i++) {
							err += std::labs(long(q[i]) - scaled(kLuma[i], t));
						}
						if (best < 0 || err < best) {
							best = err;
							j.quality = t;
						}
					}
					j.standardTable = best == 0;
				}
				k += need;
			}
		} else if (m == 0xC4) {
			j.hasHuffman = true;
		} else if (m >= 0xC0 && m <= 0xCF && m != 0xC8 && m != 0xCC) {
			if (sl < 6 || sl < 6 + size_t(s[5]) * 3) {
				j.error = "frame header truncated";
				return j;
			}
			j.process = m == 0xC0 ? "baseline" : m == 0xC1 ? "extended" : m == 0xC2 ? "progressive" : "other";
			j.bits = s[0];
			j.height = s[1] << 8 | s[2];
			j.width = s[3] << 8 | s[4];
			j.components = s[5];
			if (j.components == 1) {
				j.subsampling = "grayscale";
			} else if (j.components == 3) {
				int y = s[7], a = s[10], b = s[13];
				std::string f;
				int ch = a >> 4, cv = a & 15;
				if (a == b && ch && cv && (y >> 4) % ch == 0 && (y & 15) % cv == 0) {
					int rx = (y >> 4) / ch, ry = (y & 15) / cv; // luma samples per chroma sample
					f = rx == 1 && ry == 1   ? "4:4:4"
					    : rx == 2 && ry == 1 ? "4:2:2"
					    : rx == 2 && ry == 2 ? "4:2:0"
					    : rx == 1 && ry == 2 ? "4:4:0"
					    : rx == 4 && ry == 1 ? "4:1:1"
					                         : "";
				}
				char t[40];
				snprintf(t, sizeof t, "factors %02x/%02x/%02x", y, a, b);
				j.subsampling = f.empty() ? t : f;
			}
		} else if ((m >= 0xE0 && m <= 0xEF) || m == 0xFE) {
			std::string id;
			for (size_t i = 0; i < sl && i < 12 && s[i] >= 0x20 && s[i] < 0x7f; i++) {
				id += char(s[i]);
			}
			j.segments.push_back((m == 0xFE ? std::string("COM") : "APP" + std::to_string(m - 0xE0)) + " " +
			                     std::to_string(sl) + " bytes" + (id.empty() ? "" : " \"" + id + "\""));
		} else if (m == 0xDA) {
			break;
		}
		o += 2 + len;
	}
	j.valid = j.width > 0 && j.height > 0;
	if (!j.valid) {
		j.error = "no frame header";
	}
	return j;
}

std::vector<Bytes>
splitMjpeg(const Bytes &b)
{
	std::vector<Bytes> out;
	size_t start = std::string::npos;
	for (size_t i = 0; i + 2 < b.size(); i++) {
		// SOI is always followed by another marker; FF D8 cannot occur in scan data.
		if (b[i] == 0xFF && b[i + 1] == 0xD8 && b[i + 2] == 0xFF) {
			if (start != std::string::npos) {
				out.emplace_back(b.begin() + long(start), b.begin() + long(i));
			}
			start = i;
		}
	}
	if (start != std::string::npos) {
		out.emplace_back(b.begin() + long(start), b.end());
	}
	return out;
}

uint64_t
hashBytes(const uint8_t *p, size_t n, size_t step)
{
	uint64_t h = 1469598103934665603ull ^ n;
	for (size_t i = 0; i + 8 <= n; i += 8 * step) {
		uint64_t v;
		memcpy(&v, p + i, 8);
		h = (h ^ v) * 1099511628211ull;
		h ^= h >> 29;
	}
	for (size_t i = n & ~size_t(7); i < n; i++) {
		h = (h ^ p[i]) * 1099511628211ull;
	}
	return h;
}

TimingStats
computeTiming(const std::vector<FrameTime> &f)
{
	TimingStats s;
	s.frames = f.size();
	if (f.empty()) {
		return s;
	}
	std::vector<double> d;
	double bytes = double(f[0].bytes);
	for (size_t i = 1; i < f.size(); i++) {
		double ms = (f[i].seconds - f[i - 1].seconds) * 1000;
		d.push_back(ms);
		s.backwards += ms <= 0;
		s.repeated += f[i].hash == f[i - 1].hash && f[i].bytes == f[i - 1].bytes;
		bytes += double(f[i].bytes);
	}
	s.meanBytes = bytes / double(f.size());
	if (d.empty()) {
		return s;
	}
	s.span = f.back().seconds - f.front().seconds;
	s.fps = s.span > 0 ? double(d.size()) / s.span : 0;
	s.meanMs = s.span * 1000 / double(d.size());
	std::vector<double> o = d;
	std::sort(o.begin(), o.end());
	s.minMs = o.front();
	s.maxMs = o.back();
	s.medianMs = o[o.size() / 2];
	s.p95Ms = o[size_t(double(o.size() - 1) * 0.95)];
	for (double v : d) {
		s.stddevMs += (v - s.meanMs) * (v - s.meanMs);
		s.longGaps += v > 1.5 * s.medianMs;
	}
	s.stddevMs = std::sqrt(s.stddevMs / double(d.size()));
	return s;
}

void
AudioStats::add(const float *p, size_t frames)
{
	std::lock_guard<std::mutex> g(m_);
	if (channels <= 0) {
		return;
	}
	size_t c = size_t(channels);
	sum2_.resize(c);
	peak_.resize(c);
	for (size_t i = 0; i < frames; i++, p += c) {
		for (size_t k = 0; k < c; k++) {
			double v = p[k];
			sum2_[k] += v * v;
			peak_[k] = std::max(peak_[k], std::fabs(v));
			diff2_ += (v - p[0]) * (v - p[0]);
		}
	}
	n_ += frames;
}

static double
db(double v)
{
	return v > 1e-7 ? 20 * std::log10(v) : -140;
}

// More than 60 dB below the sound itself is rounding, not a second microphone.
bool
AudioStats::differ() const
{
	double total = 0;
	for (double v : sum2_) {
		total += v;
	}
	return diff2_ > total * 1e-6;
}

std::string
AudioStats::text() const
{
	std::lock_guard<std::mutex> g(m_);
	std::string s = fmt("%.0f channel(s), %.0f Hz, ", channels, rate) + format + fmt(format.empty() ? "%.0f sample frames" : ", %.0f sample frames", double(n_));
	for (size_t k = 0; k < sum2_.size() && n_; k++) {
		s += fmt("\n    channel %.0f: rms %.1f dBFS, peak %.1f dBFS", double(k), db(std::sqrt(sum2_[k] / double(n_))),
		         db(peak_[k]));
	}
	if (n_ && channels > 1) {
		s += differ() ? "\n    channels differ (real multi-channel)" : "\n    all channels are identical (mono content)";
	}
	return s;
}

std::string
AudioStats::json() const
{
	std::lock_guard<std::mutex> g(m_);
	std::string s = fmt("{\"channels\": %.0f, \"sample_rate\": %.0f, \"sample_frames\": %.0f", channels, rate, double(n_));
	s += ", \"format\": \"" + jsonEscape(format) + "\", \"channels_differ\": " + (differ() ? "true" : "false") + ", \"rms_dbfs\": [";
	for (size_t k = 0; k < sum2_.size() && n_; k++) {
		s += fmt(k ? ", %.1f" : "%.1f", db(std::sqrt(sum2_[k] / double(n_))));
	}
	return s + "]}";
}

size_t
Recorder::count() const
{
	std::lock_guard<std::mutex> g(m_);
	return times_.size();
}

bool
Recorder::done() const
{
	std::lock_guard<std::mutex> g(m_);
	return !times_.empty() && times_.back().seconds - first_ >= seconds_;
}

// At 1/4, 1/2 and 3/4 of the run, so auto exposure has settled.
bool
Recorder::wantKeep(double t) const
{
	return kept_.size() < 3 && t - first_ >= seconds_ * double(kept_.size() + 1) / 4;
}

void
Recorder::jpeg(const uint8_t *p, size_t n, double t)
{
	uint64_t h = hashBytes(p, n);
	std::lock_guard<std::mutex> g(m_);
	if (times_.empty()) {
		first_ = t;
	}
	times_.push_back({t, h, n});
	size_t end = n;
	while (end > 4 && p[end - 1] == 0) {
		end--;
	}
	damaged_ += end < 4 || p[0] != 0xFF || p[1] != 0xD8 || p[end - 2] != 0xFF || p[end - 1] != 0xD9;
	if (!haveInfo_) {
		info_ = parseJpeg(p, n);
		haveInfo_ = true;
	}
	if (wantKeep(t)) {
		Kept k;
		k.data.assign(p, p + n);
		k.isJpeg = true;
		kept_.push_back(std::move(k));
	}
}

void
Recorder::raw(PixelLayout l, int w, int h, const uint8_t *p0, size_t s0, const uint8_t *p1, size_t s1, double t)
{
	size_t n = s0 * size_t(h);
	uint64_t hash = hashBytes(p0, n, 61); // sparse: a full 4K hash per frame would disturb the timing
	std::lock_guard<std::mutex> g(m_);
	if (times_.empty()) {
		first_ = t;
	}
	times_.push_back({t, hash, l == PixelLayout::Nv12 ? n + s1 * size_t(h) / 2 : n});
	if (wantKeep(t)) {
		Kept k; // converted in finish(), not here: that would delay the next frame
		k.data.assign(p0, p0 + n);
		if (l == PixelLayout::Nv12) {
			k.plane1.assign(p1, p1 + s1 * size_t((h + 1) / 2));
		}
		k.layout = l;
		k.w = w;
		k.h = h;
		k.s0 = s0;
		k.s1 = s1;
		kept_.push_back(std::move(k));
	}
}

int
Recorder::finish(const AudioStats *audio)
{
	std::lock_guard<std::mutex> g(m_);
	TimingStats s = computeTiming(times_);
	printf("source:      %s\n", source.c_str());
	printf("negotiated:  %s\n", negotiated.c_str());
	if (!fromDevice) {
		printf("NOTE: this came from a file, so rate and jitter say nothing about a camera.\n");
	}
	if (times_.empty()) {
		printf("NO FRAMES ARRIVED.\n");
	} else {
		printf("frames:      %zu in %.2f s = %.2f fps\n", s.frames, s.span, s.fps);
		printf("interval ms: median %.2f, min %.2f, max %.2f, std dev %.2f, 95%% below %.2f\n", s.medianMs, s.minMs, s.maxMs,
		       s.stddevMs, s.p95Ms);
		printf("repeated:    %zu frame(s) identical to the one before\n", s.repeated);
		printf("long gaps:   %zu interval(s) over 1.5x the median (likely dropped frames)\n", s.longGaps);
		printf("mean size:   %.0f bytes per frame\n", s.meanBytes);
	}
	if (haveInfo_ && info_.valid) {
		printf("jpeg:        %dx%d, %d-bit, %s, %s, quality about %d%s, Huffman tables %s\n", info_.width, info_.height,
		       info_.bits, info_.process.c_str(), info_.subsampling.c_str(), info_.quality,
		       info_.standardTable ? " (standard table)" : " (custom table, rough estimate)",
		       info_.hasHuffman ? "included" : "missing (some viewers will not open the files)");
		for (const std::string &x : info_.segments) {
			printf("             %s\n", x.c_str());
		}
	} else if (haveInfo_) {
		printf("jpeg:        not readable: %s\n", info_.error.c_str());
	} else if (!times_.empty()) {
		printf("jpeg:        not reachable here; the system decoded the frames, so compression details are lost\n");
	}
	if (haveInfo_) {
		printf("damaged:     %zu JPEG(s) without a proper start or end\n", damaged_);
	}
	if (audio) {
		printf("audio:       %s\n", audio->text().c_str());
	}

	bool ok = true;
	std::string files;
	if (!out_.empty()) {
		ok = makeDir(out_);
		for (size_t i = 0; i < kept_.size(); i++) {
			std::string name = "frame_" + std::to_string(i + 1) + (kept_[i].isJpeg ? ".jpg" : ".ppm");
			Kept &k = kept_[i];
			if (!k.isJpeg) {
				k.data = toPpm(k.layout, k.w, k.h, k.data.data(), k.s0, k.plane1.data(), k.s1);
			}
			bool w = writeFile(out_ + "/" + name, k.data.data(), k.data.size());
			ok = ok && w;
			if (w) {
				files += (files.empty() ? "\"" : ", \"") + name + "\"";
			}
		}
		std::string j = "{\n  \"source\": \"" + jsonEscape(source) + "\",\n  \"from_device\": " + (fromDevice ? "true" : "false") +
		                ",\n  \"negotiated\": \"" + jsonEscape(negotiated) + "\",\n";
		j += fmt("  \"frames\": %.0f,\n  \"seconds\": %.4f,\n  \"fps\": %.4f,\n", double(s.frames), s.span, s.fps);
		j += fmt("  \"interval_ms\": {\"median\": %.4f, \"min\": %.4f, \"max\": %.4f", s.medianMs, s.minMs, s.maxMs);
		j += fmt(", \"stddev\": %.4f, \"p95\": %.4f},\n", s.stddevMs, s.p95Ms);
		j += fmt("  \"repeated_frames\": %.0f,\n  \"long_gaps\": %.0f,\n  \"mean_bytes\": %.0f,\n", double(s.repeated),
		         double(s.longGaps), s.meanBytes);
		if (haveInfo_ && info_.valid) {
			j += fmt("  \"jpeg\": {\"width\": %.0f, \"height\": %.0f, \"quality_estimate\": %.0f", info_.width, info_.height,
			         info_.quality);
			j += std::string(", \"standard_table\": ") + (info_.standardTable ? "true" : "false") + ", \"subsampling\": \"" +
			     info_.subsampling + "\", \"process\": \"" + info_.process + "\", \"huffman_tables\": " +
			     (info_.hasHuffman ? "true" : "false") + ", \"damaged\": " + std::to_string(damaged_) + "},\n";
		} else {
			j += "  \"jpeg\": null,\n";
		}
		j += "  \"audio\": " + (audio ? audio->json() : std::string("null")) + ",\n  \"files\": [" + files + "]\n}\n";
		ok = writeFile(out_ + "/report.json", j.data(), j.size()) && ok;
		printf("%s %s (%zu frame file(s) and report.json)\n", ok ? "saved to:   " : "COULD NOT SAVE everything to", out_.c_str(),
		       kept_.size());
	}
	return times_.empty() ? 4 : ok ? 0 : 5;
}

std::string
jsonEscape(const std::string &s)
{
	std::string o;
	for (char c : s) {
		if (c == '"' || c == '\\') {
			o += '\\';
			o += c;
		} else if ((unsigned char)c < 0x20) {
			char b[8];
			snprintf(b, sizeof b, "\\u%04x", c);
			o += b;
		} else {
			o += c;
		}
	}
	return o;
}

bool
writeFile(const std::string &path, const void *p, size_t n)
{
	std::ofstream f(std::filesystem::u8path(path), std::ios::binary);
	f.write(static_cast<const char *>(p), std::streamsize(n));
	f.flush();
	return bool(f);
}

bool
readFile(const std::string &path, Bytes &out)
{
	std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
	if (!f) {
		return false;
	}
	out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	return true;
}

bool
makeDir(const std::string &path)
{
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::u8path(path), ec);
	return !ec;
}

} // namespace uvcprobe
