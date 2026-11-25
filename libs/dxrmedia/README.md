# dxrmedia

Reference writer and reader for the DisplayXR stereo media format
([`docs/FORMAT.md`](../../docs/FORMAT.md), version 1). C++17, no platform or
Android dependencies, no pixel codec: the caller brings encoded JPEGs and a
finished MP4; the library writes and reads the container and metadata.

```
cmake -S libs/dxrmedia -B build-host && cmake --build build-host && ctest --test-dir build-host
```

As a subdirectory (`add_subdirectory(libs/dxrmedia)`) only the `dxrmedia` static
library is built; tests and the CLI are on when it is the top-level project
(`DXRMEDIA_BUILD_TESTS`, `DXRMEDIA_BUILD_TOOLS`). `-DDXRMEDIA_SANITIZE=ON` builds
everything with ASan + UBSan.

## API

All in namespace `dxrmedia`. Absent values are empty `std::optional`s or empty
strings; a non-finite number is treated as absent (FORMAT.md 0).

### Metadata — `dxrmedia/metadata.h`

- `ExifMeta` — the EXIF fields of FORMAT.md 1.2.
- `StereoMeta` — every `dxr:` XMP attribute of 1.3, plus `Calibration`
  (1.5, structured) and `calibrationJson` (the verbatim string).
- `StillMeta { ExifMeta exif; StereoMeta stereo; }`.

### Stills — `dxrmedia/stills.h`

```cpp
// Bytes is a borrowed {pointer, size} view: keep each buffer in a named variable
// until write_still returns. A view of a temporary vector does not compile.
std::vector<uint8_t> leftJpeg = encode(left), rightJpeg = encode(right);
StillInputs in;
in.left = leftJpeg;  in.right = rightJpeg;            // required, same size
in.disparityMap = mapJpeg;                            // optional
in.rawLeft = rawL;  in.rawRight = rawR;               // optional, both or neither
std::vector<uint8_t> file;  std::string err;  StillWriteReport rep;
bool ok = write_still(in, meta, file, &err, &rep);    // FORMAT.md 1: MPF .jpg
bool ok2 = write_sbs_still(sbsJpeg, meta, file, &err); // FORMAT.md 2: SBS export

StillFile f = read_still(file);                       // or read_still_file(path)
f.status;        // Ours | NotOurs (plain JPEG / third-party MPO) | Invalid (+ f.error)
f.meta;          // EXIF + dxr: attributes
f.images;        // MPF order: {offset, size, attribute}; one span when there is no MPF
f.left(), f.right(), f.disparityMap(), f.rawLeft(), f.rawRight();  // nullptr if absent
```

The writer sets `dxr:Version`, `dxr:Layout`, `dxr:DisparityMapIndex`,
`dxr:RawIndex` and EXIF `Orientation` itself, always sets the EXIF pixel
dimensions to the stored image size (both eyes for the SBS export), fills
`EyeWidth`/`EyeHeight` (one eye) from the JPEG frame header when not given, and
strips the encoder's own JFIF/EXIF/XMP/MPF segments. It finds each input's end
by walking its markers (progressive scans, RSTn, COM segments are all kept), and
copies entropy-coded data untouched, so each view decodes bit-identically to its
input. **Known loss:** anything after an input's EOI and an input's own MPF index
are not kept, which turns an Ultra HDR JPEG into its SDR primary; `StillWriteReport`
says when that happened (`droppedTrailingData`, `droppedEncoderMpf`, one warning
per input). The reader never reads out of bounds: truncated files and damaged MPF
indexes come back `Invalid`; a `StillFile` holds offsets, never pointers.

### XMP and Calibration JSON — `dxrmedia/xmp.h`

`xmp_serialize(StereoMeta, packet, &err)` / `xmp_parse(packet, StereoMeta&)`
(true when the packet has `dxr:Version`; namespace matched by URI, attribute and
element forms both read). The packet is always well-formed XML 1.0: characters
XML forbids are dropped and invalid UTF-8 becomes U+FFFD. A non-finite `dxr:`
number is left out; a non-finite number in the structured `Calibration` makes
`xmp_serialize` / `calibration_to_json` fail (calibration is never silently
changed). `format_number` / `parse_number`: locale-independent (C and C++ global
locale) shortest round-trip decimals, never in exponent form; magnitudes below
`kZeroBelow` = 1e-9 are written `0`.

### Video — `dxrmedia/video.h`

- `encode_frame_meta(FrameMeta)` -> 32 bytes; `decode_frame_meta(p, n, out)`
  (accepts longer, later-version samples); `saturate_delta_us(ns)`. The six
  flag bits are named (`kFlag*` and the `*Valid` / `sceneCut` bools): set a
  `*Valid` only when the value is real. The encoder writes 0 in a field whose
  bit is clear (including the convergence source without bit 0) and clears the
  bit of a non-finite value; the decoder zeroes fields whose bit is clear or
  whose stored value is not finite.
- **`mp4_finalize(path | fd, {addSt3d, &xmpMeta}, &result, &err)`** — the one
  call to make after `MediaMuxer.stop()`: `st3d` on every video sample entry and
  the XMP `uuid` box, together, in one pass. `result` says whether `moov` stayed
  before `mdat` (`moovAtFront`) or moved to the end (`moovMovedToEnd`).
- Low-level pieces, each safe alone: `mp4_add_st3d`, `mp4_write_xmp`,
  `mp4_write_xmp_packet`. Either order works; if you need both, call
  `mp4_finalize` instead.
- **`mp4_copy_faststart(src, dst)` / `mp4_copy_faststart_fd(srcFd, dstFd)`** — a
  fast-start COPY of a finished MP4 (FORMAT.md 3.2: what the gallery gets): `ftyp`,
  `moov` with every `stco`/`co64` entry moved (an `stco` that would overflow becomes
  `co64`), the boxes after the media (XMP `uuid`), then the `mdat`s (32- or 64-bit size,
  size-0 last) streamed in 1 MiB chunks; `free`/`skip` dropped. Only `moov` is held in
  memory, no temporary file, the source is never modified. A `moov` already in front: a
  plain copy. False on any failure (the destination is then partial: fall back to a
  plain copy). `dxrmedia-faststart in.mp4 out.mp4` is the same from a shell.
- `mp4_probe(path | fd, Mp4Info&)` — top-level boxes, tracks (handler, sample
  entry, `mett` MIME, `st3d`), the XMP packet and which track is the DisplayXR
  metadata track. `mp4_read_samples(path | fd, trackId, max, samples)` — raw
  samples via the sample tables (debugging; consumers demux with
  MediaExtractor / FFmpeg). Malformed `stsc` is rejected; cost is linear.

Every MP4 call has an `_fd` form (an open read-write descriptor; its file offset
is not used) and a path form that just opens the file and calls it.

**Android / scoped storage.** No call ever creates a file next to the video (there
is no temporary file at all). The app records into app-private storage, calls
`mp4_finalize_fd` on the descriptor it owns, and only then publishes the finished
file to MediaStore (`DCIM/DisplayXR/`). Do not finalise a file that is already
published: other apps may be reading it.

**Crash safety.** What the MP4 calls guarantee:
- Everything is validated before the first byte is written; a refused edit leaves
  the file byte-identical.
- Media data is never moved and chunk offsets are never rewritten. The new `moov`
  is appended at the end of the file as a `skip` box, then switched in by
  rewriting box types (4-byte writes), then, when the old `moov` plus the `free`
  boxes after it can hold it, moved back in front of `mdat` the same way; the
  staging copy is truncated off last. An `fsync` (`F_FULLFSYNC` on Apple) follows
  every step.
- So after a crash or a write error at any step the file is a playable MP4 with
  all its samples: the original, the finished file, or an intermediate where the
  old metadata is still in charge or a duplicate `moov` sits after the real one
  (common demuxers use the first). Running `mp4_finalize` again completes the job
  and tidies up. `video_test` injects a failure at every write/truncate/sync of
  every layout it covers and checks this.
- The one assumption is that an aligned write of at most 8 bytes inside one
  sector is not torn; the one 8-byte header write is ordered so that either half
  landing alone still leaves a valid file.
- Cost: when there is no room before `mdat` (no `free` box after `moov`, or one
  smaller than 13 bytes, as ffmpeg's `+faststart` leaves), `moov` ends at the end of
  the file and the old one stays as a `free` box (a few KB to a few hundred KB):
  the file is no longer "fast start". Android's MediaMuxer normally reserves room.

## dxrmedia-info

```
dxrmedia-info <file.jpg|file.mp4> [--samples N] [--xmp]
```

Prints the classification, image spans / tracks, EXIF and every `dxr:` field,
and the first N timed-metadata samples. Exit 0 ours, 1 not ours, 2 invalid.
Builds for Android with the NDK toolchain (push it to the device for debugging).

## Tests

- `xmp_test`: numbers (no exponent, decimal-comma C++ global locale), JSON,
  XMP round trip, foreign forms, XML 1.0 well-formedness.
- `stills_test`: round trips, byte-level MPF checks, stb_image decode of the
  file as the left view, progressive JPEG fixtures with RSTn and FF D9 inside COM
  segments (`tests/fixtures`, regenerated by `make_jpeg_fixtures.py`), Ultra HDR
  report, a hand-built third-party MPO, truncation at every length, damaged MPF.
- `video_test`: sample codec; hand-built MP4s (video + metadata track; `stco`
  and `co64`; `moov` first with no `free`, `free` of 8, 12, 13..20, 21, 4096
  bytes; `moov` last; size-0 last box; trailing bytes; a sample entry with a
  4-byte terminator) through `mp4_finalize` and both orders of the low-level
  calls, with a failure injected at every write step; malformed `stsc`;
  truncated files; the fd forms; and, when ffmpeg + libx265 are installed, real
  HEVC files checked with `ffprobe` and frame MD5s.
- `fuzz_test`: bounded mutation fuzzing of the still reader and writer, XMP,
  JSON and every MP4 entry point (about 15 s; `DXRMEDIA_FUZZ_SCALE` scales it).
- `third_party_readers`: exiftool, ffprobe, Python's expat and Pillow (set
  `DXR_PYTHON` to an interpreter that has it) on the files the tests wrote. A
  missing tool is reported as `SKIPPED` with its check count, and the summary
  then says "N checks skipped".

Test inputs are made with `third_party/stb` (test-only).
