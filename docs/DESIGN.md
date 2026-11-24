# DisplayXR Camera — design (approved 2026-11-24)

## Decisions

1. **Camera ownership.** The runtime opens both camera pairs. The app reads
   frames through `XR_DXR_stereo_camera`, extended (spec v8) with capture
   modes, focus and exposure controls, a full-resolution still request, and
   AHardwareBuffer transport on Android.
2. **Stills.** A `.jpg` with the second view embedded (MPF), metadata in XMP.
3. **Video.** Full side-by-side HEVC MP4 with a per-frame metadata track.
4. **Pixels.** Rectified, unconverged, full resolution; calibration and the
   rectification used in metadata; raw pair optional ("keep originals").
5. **Gallery.** Android share into the gallery upload page in the DisplayXR
   Browser, camera fields pre-filled from the metadata.
6. **Repo.** This one. Only the extension work lands in the runtime repo.
7. **Depth features in v1.** Depth comfort guide, tap-to-converge with subject
   lock, stereo-driven focus, refocus after capture (stills). No baked depth
   of field in video.

## Frame path

1. Stream RAW frames + calibration from the runtime (GPU buffers once v8
   lands; RECTIFIED NV12 over shared memory at 2 x 1280x720 until then).
2. One shader pass rectifies both eyes at stream resolution.
3. The rectified pair feeds: the 3D preview (convergence shift applied), the
   video encoder (no shift), a small luma grid for the convergence
   measurement.
4. Stills: the full-resolution pair through the same rectification, then JPEG.

## Convergence

The runtime's rule, compiled from its own sources (`third_party/dxr_autoconv`):
`u_stereo_auto_estimate` on a 256x24 luma grid per eye about ten times a
second, off the render thread; the screen-plane estimate goes through
`u_lift_autoconv`'s temporal filter (median of 3, dead band, critically damped
follower, short ramp on a scene cut); the shift is applied every frame from the
filter. Tap = take the disparity at that point and track that object; double
tap = automatic. The shift is clamped to the comfort bounds
(`XR_DXR_stereo_comfort`).

Sign: the runtime files use `x_right - x_left` (positive = behind the screen);
the file format and the rest of the app use `x_left - x_right`. Convert once,
at the wrapper around the vendored files.

## Focus (lenses that can focus)

- Linked (default): focus at the convergence plane. Distance = baseline x
  focal / disparity sets the lens, then the camera's autofocus refines around
  the subject.
- Focus lock: focus held, convergence follows the rule.
- Manual: slider; convergence follows the focus distance.

Fixed-focus cameras hide the focus controls.

## UI

Full-screen 3D viewfinder; controls flat at the screen plane on the right edge
(shutter, photo/video, front/rear, last-capture thumbnail); one reticle for
focus + convergence; a depth meter bar on the left edge; a pro drawer (manual
focus, exposure compensation, convergence lock, grid, keep originals); instant
3D review of the last capture with share / open in player / delete, and a
refocus slider for stills. Preview falls back to 2D when the viewer is lost;
capture keeps working.

## Hand-off

- Player: `ACTION_VIEW` with the capture's content URI; Back returns here.
- Gallery: `ACTION_SEND` to the DisplayXR Browser, which opens the gallery
  upload page with the file.

## Stages

0. Measurements on the device (stream sizes at 30 fps, still cost, tracking
   rate, focus behaviour, encoder limits).
1. Runtime extension v8 + vendor plug-in.
2. Viewfinder: skeleton, rectification, 3D preview, convergence.
3. Capture: format library, stills, video, review, focus.
4. Hand-off and gallery.
5. Depth features, polish, phone pass, release.
