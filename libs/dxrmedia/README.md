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
StillInputs in;                 // Bytes = {pointer, size}; std::vector<uint8_t> converts
in.left = leftJpeg;  in.right = rightJpeg;           // required, same size
in.disparityMap = mapJpeg;                            // optional
in.rawLeft = rawL;  in.rawRight = rawR;               // optional, both or neither
std::vector<uint8_t> file;  std::string err;
bool ok = write_still(in, meta, file, &err);          // FORMAT.md 1: MPF .jpg
bool ok2 = write_sbs_still(sbsJpeg, meta, file, &err); // FORMAT.md 2: SBS export

StillFile f = read_still(Bytes(file));                // or read_still_file(path)
f.status;        // Ours | NotOurs (plain JPEG / third-party MPO) | Invalid (+ f.error)
f.meta;          // EXIF + dxr: attributes
f.images;        // MPF order: {offset, size, attribute}; one span when there is no MPF
f.left(), f.right(), f.disparityMap(), f.rawLeft(), f.rawRight();  // nullptr if absent
```

The writer sets `dxr:Version`, `dxr:Layout`, `dxr:DisparityMapIndex`,
`dxr:RawIndex` and EXIF `Orientation` itself, always sets the EXIF pixel
dimensions to the stored image size (both eyes for the SBS export), fills
`EyeWidth`/`EyeHeight` (one eye) from the JPEG frame header when not given, and strips
the encoder's own JFIF/EXIF/XMP/MPF segments. Entropy-coded data is copied
untouched, so each view decodes bit-identically to its input. The reader never
reads out of bounds: truncated files and damaged MPF indexes come back
`Invalid`.

### XMP and Calibration JSON — `dxrmedia/xmp.h`

`xmp_serialize(StereoMeta)` / `xmp_parse(packet, StereoMeta&)` (true when the
packet has `dxr:Version`; namespace matched by URI, attribute and element forms
both read). `calibration_to_json` / `calibration_from_json`.
`format_number` / `parse_number`: locale-independent shortest round-trip
decimals.

### Video — `dxrmedia/video.h`

- `encode_frame_meta(FrameMeta)` -> 32 bytes; `decode_frame_meta(p, n, out)`
  (accepts longer, later-version samples); `saturate_delta_us(ns)`. The six
  flag bits are named (`kFlag*` and the `*Valid` / `sceneCut` bools): set a
  `*Valid` only when the value is real. The encoder writes 0 in a field whose
  bit is clear and the decoder zeroes it.
- `mp4_write_xmp(path, StereoMeta)` — appends (or replaces) the top-level XMP
  `uuid` box on a finished MP4, in place; never moves media data.
- `mp4_add_st3d(path, &err, &added)` — adds `st3d` (left-right) to each video
  sample entry. Uses a `free` box after `moov` when there is room (in place);
  otherwise rewrites the file through `<path>.dxrtmp` with `stco`/`co64`
  shifted. Refuses fragmented MP4. Idempotent.
- `mp4_probe(path, Mp4Info&)` — top-level boxes, tracks (handler, sample entry,
  `mett` MIME, `st3d`), the XMP packet and which track is the DisplayXR
  metadata track. `mp4_read_samples(path, trackId, max, samples)` — raw
  samples via the sample tables (debugging; consumers demux with
  MediaExtractor / FFmpeg).

Call order on Android after `MediaMuxer.stop()`: `mp4_add_st3d`, then
`mp4_write_xmp` (either order works).

## dxrmedia-info

```
dxrmedia-info <file.jpg|file.mp4> [--samples N] [--xmp]
```

Prints the classification, image spans / tracks, EXIF and every `dxr:` field,
and the first N timed-metadata samples. Exit 0 ours, 1 not ours, 2 invalid.
Builds for Android with the NDK toolchain (push it to the device for debugging).

## Tests

`xmp_test`, `stills_test`, `video_test` (round trips, byte-level MPF checks,
stb_image decode of the file as the left view, a hand-built third-party MPO,
truncation at every length, 20 000 random header corruptions, MP4 post-passes on
a hand-built metadata-track file and, with ffmpeg + libx265 installed, on real
HEVC files in all three `moov` layouts, checked with `ffprobe` and frame MD5s).
`third_party_readers` runs exiftool, ffprobe and Python Pillow (set `DXR_PYTHON`
to an interpreter that has it) on the files the tests wrote; each tool is
optional. Test inputs are made with `third_party/stb` (test-only).
