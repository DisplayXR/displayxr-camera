# DisplayXR stereo media format, version 1

What DisplayXR Camera writes, and what the media player and the gallery read.
This file is the contract. `libs/dxrmedia` is its reference writer and reader;
a change here needs a round-trip test. Optional fields that a v1 reader may ignore
(a new attribute, a new JSON member, a new value of a string field that readers
treat as unknown) do not bump `dxr:Version`; anything that changes the meaning of an
existing field does.

## 0. Rules that hold for stills and video

- **Pixels are rectified and unconverged.** Both views are row-aligned and
  parallel: a point at infinity has the same x in both eyes. No horizontal
  shift is ever baked in.
- **Pixels are upright.** The writer rotates before encoding. EXIF orientation
  is always 1; the MP4 rotation matrix is identity.
- **Left is first.** Primary image, or left half, is the camera's own left eye
  as seen from behind the camera. For a front (selfie) camera the pair is NOT
  mirrored in the file; a viewer mirrors both eyes and swaps them if it wants a
  mirror preview.
- **Disparity sign and unit.** `d = x_left - x_right` of the same scene point,
  as a fraction of ONE eye's width. Parallel rig: `d >= 0`, 0 at infinity,
  larger = nearer. This is the media player's and the gallery's convention.
  (The runtime's `u_stereo_auto` uses the opposite sign; convert at that
  boundary only.)
- **Convergence is a suggestion.** `Convergence` is the disparity `d` of the
  scene depth the camera suggests for the screen plane. A viewer puts it there
  by shifting the left view by `-Convergence/2` and the right view by
  `+Convergence/2` (fractions of eye width), or ignores it.
- Numbers are decimal strings with `.` as separator. Unknown = attribute absent
  (never 0, never "NaN"). Writers write plain decimals (no exponent, no
  thousands separator), so a magnitude below 1e-9 is written `0`; readers also
  accept an exponent (`1.5e-3`).

## 1. Stills: `.jpg` with an embedded second view

### 1.1 Container

A baseline JPEG that any viewer shows as the LEFT view, followed by more JPEGs
in the same file, indexed by a CIPA DC-007 Multi-Picture Format (MPF) APP2
segment in the first image. Byte-compatible with `.mpo` readers.

| MPF index | Image | Notes |
|---|---|---|
| 0 | left view | primary; carries EXIF (APP1), XMP (APP1), MPF index (APP2) |
| 1 | right view | same size, same quality; carries the MPF attribute IFD (image number 2) |
| 2 (optional) | disparity map | 8-bit greyscale JPEG, quality >= 95, see 1.4 |
| next 2 (optional) | raw left, raw right | the unrectified lens images ("keep originals") |

Images follow each other with no gap, in index order. The optional images take
the next free indices: with a disparity map the raw pair is 3, 4; without one it
is 2, 3. Readers locate them only through `dxr:DisparityMapIndex` and
`dxr:RawIndex`, never by position.

MPF index IFD: `MPFVersion` "0100", `NumberOfImages`, `MPEntry` (16 bytes per
image: attribute, size, offset relative to the MPF header's TIFF header, two
dependent-image entries = 0). Image 0's entry has offset 0 (CIPA: "the first
image"). Attributes: image 0 = `0x20020002`
(representative, multi-view disparity, JPEG), image 1 = `0x00020002`, images
2+ = `0x00000000` (undefined type). Extension stays `.jpg`.

Every image carries an MPF APP2 segment right after its SOI holding an MP
attribute IFD (in image 0 it follows the index IFD, linked by the index IFD's
next-IFD offset): `MPFVersion`, `MPIndividualNum` = MPF index + 1; images 0 and
1 (disparity type) add `BaseViewpointNum` = 1, `ConvergenceAngle` = 0 (parallel
rig) and, when known, `BaselineLength` (metres, = `dxr:BaselineMm` / 1000).
Either TIFF byte order is valid; the reference writer uses big-endian (`MM`).
The writer strips any JFIF APP0, EXIF/XMP APP1 and MPF APP2 the encoder emitted
from every image it embeds and keeps all other segments (e.g. an ICC profile).
Bytes after an embedded image's EOI are not kept. Known loss: an Ultra HDR
encoder output (its own MPF index plus a gain-map JPEG after EOI) is stored as
its SDR primary only; the reference writer reports this rather than dropping it
silently.

File name: `DXR_YYYYMMDD_HHMMSS.jpg` (videos: `_sbs.mp4`, section 3.1), saved under
`DCIM/DisplayXR/`. A second file of the same second, or a name already taken in
that folder, gets `_<n>` (n = 1, 2, ...) before the suffix, which stays last:
`DXR_20261124_101112_2.jpg`, `DXR_20261124_101112_2_sbs.mp4`.

### 1.2 EXIF (image 0)

`Make`, `Model` (from `Build.MANUFACTURER` / `Build.MODEL`), `Software`
("DisplayXR Camera <version>"), `DateTimeOriginal` + `OffsetTimeOriginal`,
`Orientation` = 1, `ExposureTime`, `ISOSpeedRatings`, `FocalLength`,
`FNumber`, `SubjectDistance` (m, when the lens reports focus), `PixelXDimension`
/ `PixelYDimension` (the stored image: one eye for this still, both eyes for the
side-by-side export of section 2; one eye's size is only in `dxr:EyeWidth` /
`dxr:EyeHeight`). `UserComment` = `DisplayXR stereo v1; <facing>`
(EXIF character code `ASCII`). `DateTimeOriginal` is the EXIF form
`YYYY:MM:DD HH:MM:SS`, `OffsetTimeOriginal` `+HH:MM`; `ExifVersion` is `0232`
(the version that defines `OffsetTime*`). The writer also emits the tags EXIF
requires of a JPEG (`XResolution`/`YResolution` 72, `ResolutionUnit`,
`YCbCrPositioning`, `ComponentsConfiguration`, `FlashpixVersion`, `ColorSpace`
sRGB), so `exiftool -validate` reports OK.


### 1.3 XMP (image 0)

Standard XMP packet in APP1 (`http://ns.adobe.com/xap/1.0/\0`), one
`rdf:Description` with attributes in the namespace
`http://ns.displayxr.org/stereo/1.0/`, prefix `dxr`. The packet is at most
65504 bytes (the APP1 segment limit minus the 29-byte XMP signature; no
extended XMP). Values are XML-escaped (the Calibration JSON's quotes become
`&quot;`). Readers find the namespace by URI, not by prefix, and accept both the
attribute form (`dxr:X="v"`) and the element form (`<dxr:X>v</dxr:X>`), which is
what XMP editors such as exiftool write back; `true`/`false` compare
case-insensitively.

| Attribute | Type | Meaning |
|---|---|---|
| `dxr:Version` | int | 1 |
| `dxr:Layout` | string | `mpf-pair` (this section), `sbs-lr` (side-by-side export, video) |
| `dxr:EyeWidth`, `dxr:EyeHeight` | int | pixels of one view |
| `dxr:Rectified` | `true` / `false` | always `true` from the camera |
| `dxr:Alignment` | string | `parallel` |
| `dxr:Convergence` | float | suggested screen-plane disparity (section 0) |
| `dxr:ConvergenceDistanceMm` | float | the same plane as a distance from the camera |
| `dxr:ConvergenceSource` | string | `auto`, `tap`, `manual` |
| `dxr:DisparityNear`, `dxr:DisparityFar` | float | robust nearest (p95) and farthest (p5) disparity of the scene |
| `dxr:BaselineMm` | float | measured distance between the two (rectified) camera centres |
| `dxr:FocalFrac` | float | rectified fx / eye width |
| `dxr:FocalYFrac` | float | rectified fy / eye width |
| `dxr:CxFrac` | float | rectified left-eye cx / eye width |
| `dxr:CyFrac` | float | rectified left-eye cy / eye height |
| `dxr:Facing` | string | `front`, `rear`, `external` |
| `dxr:FocusDistanceMm` | float | lens-reported focus distance; absent on fixed-focus lenses |
| `dxr:CaptureTimeLeftNs`, `dxr:CaptureTimeRightNs` | int | per-lens start-of-exposure, same clock (an arbitrary monotonic epoch: only the difference is meaningful); lets a reader measure sync |
| `dxr:CalibrationSource` | string | `measured`, `factory`, `unknown` (calibrated, origin not known), `none` |
| `dxr:CameraName` | string | the camera's own label as the runtime reports it (e.g. "Built-in 3D camera"); never a device id |
| `dxr:PixelSource` | string | `still` (a full-resolution still from the camera) or `stream` (a frame of the preview stream: every video, and a still whose full-resolution capture was unavailable) |
| `dxr:SourceLossy` | `true` / `false` | the pixels went through lossy compression (e.g. a per-lens JPEG) before they were rectified; absent = not known |
| `dxr:Calibration` | string | JSON, section 1.5 |
| `dxr:DisparityMapIndex` | int | MPF index of the disparity map, when present |
| `dxr:DisparityMapNear`, `dxr:DisparityMapFar` | float | disparity `d` that pixel value 255 / 0 encodes |
| `dxr:DisparityMapEye` | string | `left` (the map is aligned to the left view) |
| `dxr:RawIndex` | int | MPF index of the raw left image (raw right = +1), when present |

`dxr:EyeWidth`/`dxr:EyeHeight` are mandatory; the reference writer fills them
from the JPEG frame header when the caller does not, and always sets the EXIF
pixel dimensions from it. The `DisparityMap*` and `RawIndex` attributes exist only with
`Layout="mpf-pair"`; an `sbs-lr` file (still or video) never carries them.

The gallery columns map directly: `baseline_mm`, `focal_frac`,
`focal_y_frac`, `cx_frac`, `cy_frac`, `rectified`, `alignment`,
`convergence`.

### 1.4 Disparity map

Aligned to the left view, any size with the view's aspect (typically 1/4
linear). `d = Far + (v / 255) * (Near - Far)`. The writer picks
`dxr:DisparityMapNear` >= every pixel's `d` >= `dxr:DisparityMapFar`, so no
value is clipped and 0 / 255 are ordinary values, not markers. There is no hole
value: unknown pixels are filled by the writer.

### 1.5 Calibration JSON

Everything needed to redo the rectification from the raw lens images.

```json
{
  "raw": {
    "size": [W, H],
    "left":  {"fx":0,"fy":0,"cx":0,"cy":0,"model":"radtan8","coeffs":[k1,k2,p1,p2,k3,k4,k5,k6]},
    "right": {"fx":0,"fy":0,"cx":0,"cy":0,"model":"radtan8","coeffs":[...]},
    "R_right_from_left": [9 numbers, row-major],
    "T_right_from_left_mm": [x, y, z]
  },
  "rectified": {
    "size": [W, H],
    "K": {"fx":0,"fy":0,"cx_left":0,"cx_right":0,"cy":0},
    "R_left": [9 numbers],
    "R_right": [9 numbers],
    "vertical_offset": 0, "vertical_slope": 0
  },
  "source": "measured | factory | unknown",
  "source_id": "free text: record timestamp or factory block hash"
}
```

`raw` intrinsics are stated at `raw.size` in the orientation of the stored raw
images (when present) or of the lens streams the capture used. `model` is one
of `none`, `radtan5`, `radtan8`, `kb4` (OpenXR `XR_DXR_stereo_camera` names),
with `coeffs` of length 0, 5 (`k1,k2,p1,p2,k3`), 8 (`k1,k2,p1,p2,k3,k4,k5,k6`)
and 4 (`k1..k4`). `x_right = R * x_left + T`. `vertical_offset` / `vertical_slope` (optional,
absent = none) are a row refinement applied after `R_left` / `R_right`, in
normalised rectified coordinates (x, y) = (X/Z, Y/Z): the uncorrected right rows
sit at `y + D(y)`, `D(y) = vertical_offset + vertical_slope * y` (+y down), and the
correction is split symmetrically: output row y of eye e samples the rotated row
`y * (1 + s * vertical_slope / 2) + s * vertical_offset / 2`, s = -1 left, +1 right
(`XR_DXR_stereo_camera` spec v8 section 5.9). Either `raw` or `rectified` may
be absent (e.g. a factory block that has no raw model); readers ignore members
they do not know. The whole JSON is absent when `dxr:CalibrationSource` is
`none`.

### 1.6 The shareable copy (gallery upload)

`dxr:Calibration` describes one physical unit (raw intrinsics, distortion and
extrinsics), and the raw lens images ("keep originals") are not for
publication, so neither leaves the device. A still posted to the DisplayXR
Gallery is a copy written for the upload, in the app's cache: exactly the
rectified pair, an MPF with two images (left primary, right; the gallery
refuses anything else). The disparity map and the raw images are dropped, and
with them `dxr:RawIndex`, `dxr:DisparityMapIndex`, `dxr:DisparityMapNear`,
`dxr:DisparityMapFar`, `dxr:DisparityMapEye` and `dxr:Calibration`; every other
byte of the XMP packet is kept (`dxr:CalibrationSource` included), image 0's
EXIF and other segments are kept, the right view is byte-identical, and image
0's MPF index is rewritten for two images. The private original and the gallery
file keep everything. Reference: `dxrmedia::make_upload_copy`
(`libs/dxrmedia/tests/strip_test.cpp`); `dxrmedia::strip_calibration` drops the
calibration alone and keeps every image (MPF offsets move with the XMP
segment's size: only image 0's size when the XMP segment comes before the MPF
segment, whose TIFF header is the offsets' origin; the other images' offsets too
when it comes after).

## 2. Side-by-side still (export)

One JPEG, left | right, full width each, same EXIF and XMP as section 1 with
`dxr:Layout="sbs-lr"` and without the stills-only `DisparityMap*` / `RawIndex`
attributes. No MPF. File name ends `_sbs.jpg`.

## 3. Video: side-by-side HEVC in MP4

### 3.1 Tracks

| Track | Content |
|---|---|
| video | HEVC (`hvc1`), full side-by-side, left | right, each eye full resolution; 30 fps; BT.709 limited range |
| audio | AAC-LC, 48 kHz, stereo (mono source duplicated) |
| metadata | timed metadata, MIME `application/x-displayxr-stereo`, one sample per video frame, same timestamps; in the file: handler `meta`, sample entry `mett` with `mime_format` = the MIME (what Android `MediaMuxer` writes for an `application/*` track) |

File name ends `_sbs.mp4` so name-based detectors recognise the layout.

### 3.2 Static metadata

A top-level `uuid` box with the XMP UUID
(`BE7ACFCB-97A9-42E8-9C71-999491E3AFAC`) holding the same XMP packet as a
still (section 1.3), `dxr:Layout="sbs-lr"`, with `dxr:Convergence` = the
median of the clip. The geometry attributes and `dxr:Calibration` hold for
EVERY frame of the clip: a writer rectifies all of a clip's frames with one
rectification (the one in force at its first frame), so a calibration update
during the recording (e.g. an online vertical refinement) does not change the
clip's pixels; it applies from the next clip on. The packet is at most 1 MiB (1048576 bytes). Written after
`moov`; the writer may patch it in after the muxer closes the file. The reference
post-pass appends it as the last top-level box; re-running it replaces the
previous packet (the older XMP box becomes a `free` box only once the new one is
written).

The video sample entry SHOULD carry an `st3d` box (Spherical Video V2: full box,
version 0, `stereo_mode` 2 = left-right) as the last child of the `hvc1` entry
(before a QuickTime 4-byte terminator, if any), so other players recognise the
packing. A file without it is still valid. The box is 13 bytes; a writer may make
it up to 20 bytes with zero padding after `stereo_mode` (readers skip a box's
unread tail by its size), which the reference post-pass does to absorb a 13-20
byte `free` box after `moov` exactly.

The reference post-pass never moves media data and never rewrites chunk
offsets: the grown `moov` is first written at the end of the file and switched
in, then moved back before `mdat` when the old `moov` plus the `free` boxes after
it can hold it; otherwise `moov` stays at the end (the file is no longer "fast
start"). Every step leaves a playable file.

**Fast start.** A clip PUBLISHED to the gallery (`DCIM/DisplayXR/`) is fast start:
its top-level boxes are `ftyp`, `moov`, the XMP `uuid` (and any other non-media box),
then the media data (`mdat`), so a reader can start playing before it has the
whole file (a clip whose `moov` was already in front is copied as it is, `free`
boxes included). The writer makes this order in the copy that
publishes the clip (`mp4_copy_faststart_fd`: chunk offsets moved, sample bytes
unchanged). A clip in the camera's private storage, as the muxer and the post-pass
left it, may have its `moov` at the end; a reader must accept both.

### 3.3 Timed metadata sample (version 1, 32 bytes, little-endian)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | version = 1 |
| 1 | u8 | convergence source: 0 auto, 1 tap, 2 manual |
| 2 | u16 | flags: bit 0 = convergence valid, bit 1 = focus valid, bit 2 = scene cut at this frame, bit 3 = disparity range valid, bit 4 = exposure and ISO valid, bit 5 = convergence distance valid; bits 6-15 = 0 |
| 4 | f32 | Convergence (section 0) |
| 8 | f32 | ConvergenceDistanceMm |
| 12 | f32 | DisparityNear |
| 16 | f32 | DisparityFar |
| 20 | f32 | FocusDistanceMm |
| 24 | f32 | exposure time, ms |
| 28 | u16 | ISO |
| 30 | i16 | right-minus-left capture time, microseconds, saturated |

Rounding of offset 30: to the nearest microsecond, halves away from zero, then
clamped to [-32768, 32767].

Validity bits are the binary form of section 0's "unknown = absent": a writer
sets a bit only when its value is real and writes 0 in a field whose bit is
clear; a reader ignores a field whose bit is clear. Bit 0 covers offset 4, bit 1
offset 20, bit 3 offsets 12 and 16, bit 4 offsets 24 and 28, bit 5 offset 8.
Offset 1 is meaningful only with bit 0: written 0 when bit 0 is clear, and read
as `auto` (ignored). Offset 30 has no validity bit. A value that is not finite
(NaN, infinity) is never real: the writer clears its bit and writes 0, and a
reader treats a stored non-finite value as if its bit were clear.

A reader accepts samples longer than 32 bytes (later versions append). The
values are the FILTERED convergence the preview showed, so playback is as
smooth as the viewfinder was.

## 4. Reader rules

- No XMP `dxr:Version`: not our file; fall back to the reader's own detection.
- `dxr:Version` greater than known: read the attributes you know.
- Convergence absent: measure it (the player's and the gallery's
  auto-convergence).
- A reader never trusts `dxr:BaselineMm` from another field; it is the only
  source of metric scale.
