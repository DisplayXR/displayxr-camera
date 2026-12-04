# DXR Camera — design (approved 2026-11-24)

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

1. Stream RAW frames + calibration from the runtime. Spec v9: as hardware
   buffers (one per eye, imported and sampled where they are, never copied;
   `src/gpu_pair_source.h`) when the camera offers them and the app is not
   recording; shared memory otherwise, and as the fallback whenever the
   runtime declines or loses the GPU path (`src/gpu_frames.h` decides and
   logs why). RECTIFIED NV12 over shared memory on a runtime before v8.
2. One shader pass rectifies both eyes at stream resolution.
3. The rectified pair feeds: the 3D preview (convergence shift applied), the
   video encoder (no shift), a small luma grid for the convergence
   measurement.
4. Stills: the full-resolution pair through the same rectification, then JPEG.

## Resolution: full field of view always, two sizes each

Every camera captures its full field of view, both eyes full width, never a
crop (2026-11-28). This replaces the earlier stream-mode policy (the largest
mode at most 1920 wide and 16:10 tall, skipping any mode whose measured rate
was below 24 Hz), which reopened the tablet's rear pair at 1280x960 per eye
after 1920x1440 measured 17.9 fps in low light: the app never moves to a
smaller mode by itself. The user picks a size in the Pro panel (docs/UI.md),
kept across launches (`src/capture_settings.h`):

- **Never crop.** Every mode of a camera has the same horizontal field of
  view (spec v8 §5.5), so a mode of another aspect is a vertical crop:
  `same_field_of_view` (equal aspect, 0.5 %) gates every choice
  (`src/camera_modes.h`). The only exception is the default mode, which the
  runtime streams when no mode can be asked for (a v7 runtime, every mode
  refused); the log says when it is a crop.
- **Video / viewfinder.** Full (default): the largest STREAM mode the runtime
  lists for the open camera, front and rear. Smooth: the next smaller STREAM
  mode of the same field of view (1280x960 on the tablet's rear pair; none on
  its front pair, whose only other mode is a 16:9 crop), for frame rate in
  low light. A measured rate never changes the choice; it only breaks a tie
  between two modes of one size. The next mode in the list is used only when
  a mode cannot be opened at all (busy, invalid or unsupported, or its RAW
  calibration rejected by the rectifier), each logged. Changing the size
  reopens the stream (the panel is not shown while recording).
- **Photo Fast** (default): the stream frame on screen at the shutter, at
  the stream's size, saved at once (`dxr:PixelSource="stream"`).
- **Photo Full:** the largest STILL mode of the stream's field of view,
  larger than the stream (4096x3072 per eye on the tablet's rear pair; 8.4 s
  shutter-to-file measured in dim light, 2.1-2.3 s in good light). Offered
  only when such a still exists. The shutter's sound and tap fire at the
  press. The still is waited for for as long as the runtime is taking it;
  after 0.5 s the viewfinder says "Saving full resolution…". The stream frame
  on screen is stored instead (`dxr:PixelSource="stream"`, the reason
  logged) only when the still cannot come: the runtime reports it failed or
  refuses the request, the stream closes (the app left the foreground, the
  camera was switched or lost), the app is tearing down, the still is not
  the stream's field of view, or the runtime gives neither a still nor a
  failure for 20 s (a safety net, about three times the slowest still seen).
  `src/still_logic.h`.
- **Picture shape: what is saved is what the viewfinder framed.** A button
  in the rail (docs/UI.md), kept across launches with the sizes:
  - **Whole** (default; reads `4:3` on the tablet): the viewfinder shows the
    camera's whole picture, nothing cut, beside the controls (on the 16:10
    tablet about 83 % of the screen's width, against the rail), and the photo
    is the whole picture.
  - **Fill** (reads `16:10` on the tablet): the picture fills the screen (the
    viewfinder's fill + centre crop, `src/view_math.h`) and the photo is cut
    to exactly that part: one centred window, the SAME on both eyes, so the
    pair stays row-aligned and unconverged (`aspect_window`,
    `src/capture_geometry.h`): 4096x3072 becomes 4096x2560. This is the one
    crop, and only because the user framed it; "never crop" above is about
    the modes the app picks.
  - **A clip always fills the screen** and is cut to it, in both shapes: in
    Video mode the viewfinder fills (1920x1440 is recorded 1920x1200 per eye).
  - The stored pinhole (`dxr:CxFrac` / `dxr:CyFrac`, the rectified
    calibration) describes the cut pixels; the focal fraction and every
    disparity are fractions of the eye's width, which a cut of rows leaves
    unchanged (a cut of the sides rescales them, `window_disparity_scale`).
  - The preview is converged and the file is not (rule 3): each eye of the
    viewfinder is shifted by half the convergence, so along the left and right
    edges the file holds up to that much (a percent or two of the width) more
    or less than one eye showed. Top and bottom match exactly.
- **Photos in a row.** The runtime takes one still at a time, so the app
  queues: up to three photos outstanding (one being saved, two waiting,
  `kMaxPendingStills`), the notice counting them ("Saving 2 full-resolution
  photos…"); a press beyond that is refused with "One moment: still saving
  the last photos". A queued Full photo's still is taken when the one before
  it is done, so it is a moment later than its press; its stream frame (the
  fallback, and the rectification) is the one at the press. At tear-down the
  queued photos are saved from their stream frames.

## Screen topology

A rectified stereo frame has its disparity along the frame's x axis. The app
turns the screen so that this axis is horizontal, on any device, with no
device names (`src/view_math.h`, `src/screen_layout.h`):

1. **Frame orientation.** `XrStereoCameraOrientationDXR` (spec v7+): the
   clockwise turn that makes the frame upright in the device's natural
   orientation. Unknown (a source that does not say): one eye's long axis
   follows the device's long axis; an eye shaped like the natural screen is
   upright (0), otherwise a quarter turn (rear 90, front 270).
2. **Baseline axis.** Frame x turned by that orientation: the natural x axis
   for 0 / 180, the natural y axis for 90 / 270.
3. **Screen class.** The class (portrait / landscape, either way up) in which
   that axis is horizontal: the natural class for natural x, the other one for
   natural y. The activity asks for it (`sensorPortrait` / `sensorLandscape`,
   its own requested orientation, never a rotation setting) for the open
   stream, rotates on a flip that needs the other class, and starts in the
   class it used last. The swapchain atlas is sized once for every class a
   listed camera needs.
4. **3D there.** The runtime must weave stereo for the screen as held (a 3D
   mode, eyes apart along the screen's x). If it does not, the viewfinder
   shows one eye to both and says "3D is not available in this orientation"
   rather than wrong depth.

Measured: on a portrait-natural phone (1080x2400) with one front pair and a
spec 7 runtime (orientation unknown, 720x1280 eyes), the frames are upright in
portrait and a head 0.5 m away shows +19..+23 px of x disparity (x_left -
x_right) and 0 px of y: portrait. The tablet (portrait-natural, used
landscape; its runtime reports rear 90 / front 270) stays landscape with the
turns it always had.

A device with cameras of one facing opens that camera by itself and shows no
flip button.

## Convergence

The runtime's rule, compiled from its own sources (`third_party/dxr_autoconv`):
`u_stereo_auto_estimate` on a 256x24 luma grid per eye about ten times a
second, off the render thread; the screen-plane estimate goes through
`u_lift_autoconv`'s temporal filter (median of 3, dead band, critically damped
follower, short ramp on a scene cut); the shift is applied every frame from the
filter. Tap = take the disparity at that point and track that object; double
tap = automatic. The shift is clamped to the comfort bounds
(`XR_DXR_stereo_comfort`).

The depth meter does not rely on the rule's range alone: the rule searches
+-20 % of the eye width and takes the p95 of nearness, so a hand nearer than
d = 0.2 (7 cm on a 15 mm phone pair, 18 cm on a 45 mm tablet pair) or smaller
than ~5 % of the picture was invisible to it. The meter adds its own one-sided
coarse-to-fine search on the same grids, out to 0.5 eye widths, with a
left-right check and a connected-region rule (`src/near_probe.h`), and gives
the near end a fast attack and a slow release. It never moves the screen
plane.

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

### Review's common window

Review shows a capture's convergence c by moving the two views against each
other by c of an eye's width, which leaves, at each side, a strip |c| wide
that one eye only has picture for: a doubled black bar on a 3D display. Review
therefore draws the common window (`src/view_math.h`, `ViewParams::edge_crop`):
the picture is enlarged by 1 / (1 - |c|) about its centre inside the rectangle
it already had (|c| cut from the width and from the height, shape kept), so
both eyes fill that rectangle with the region both have and its edges are on
the glass; nothing is drawn outside the rectangle. A still's crop follows the
depth plane slider (one value per position, nothing to settle on release); a
clip takes one value from the largest |c| of its track, so playback does not
change the picture's size. At most 15 % of the width and height is cropped
(`kEdgeCropMax`; the picture is then 17.6 % larger, 1 / 0.85); past that a
larger |c| narrows the frame instead, equally in both eyes. This is display
only, like the depth plane itself: files stay rectified and unconverged (rule
3), and a player that reads the stored convergence can derive the same window
from that one number. The viewfinder has its own, fixed window (next).

### The viewfinder's edge crop

The viewfinder shows the applied convergence the same way, so the same
one-eye strips appear at the sides: with a 4:3 eye filling the 16:10 screen
(a vertical crop only) nothing hides them. But its convergence moves all the
time (the auto rule, a tap), and a window that followed it frame by frame
would make the picture pulse. The viewfinder's window is therefore FIXED
(`kViewfinderEdgeCrop` = 0.04, `src/view_math.h`): the picture is enlarged
by 1 / 0.96 (4.2 %) about its centre whenever it is shown, sized for the
convergence the app usually applies. The rule's c is fx B / (W Z): about
0.014 m / Z on a 15 mm phone pair and 0.036 m / Z on a 45 mm tablet pair, so
0.01 - 0.05 eye widths for what people frame (the filter's whole range is
-0.05 .. 0.30); 0.04 covers a subject at 35 cm or farther on the phone, 90 cm
on the tablet's rear pair. A larger |c| narrows the frame for the excess, the
same in both eyes, and leaves the enlargement as it is: a thin black frame on
the glass, never a strip seen by one eye. An eye wider than the canvas (16:9
on 16:10) already has spare width hidden at the sides, which covers the
shift first; the enlargement is reduced by it (none for 16:9 on 16:10), so
the two are never applied twice. The tap (convergence + focus point), the
reticle and the comfort bounds' conversion to eye widths all go through the
same mapping (`compute_view_mapping`). The convergence rule and the depth
meter measure the whole upright eye, as before (they never sampled only the
shown part). A frame still on screen while the camera switches is drawn with
its own stream's geometry, crop included, so nothing jumps. Display only:
photos and clips save the full frame (rule 3).

## Hand-off

- Player: `ACTION_VIEW` with the capture's content URI; Back returns here.
- Gallery: see "Gallery post" below (supersedes the `ACTION_SEND` plan: the
  app uploads a draft itself and the browser only claims it).

## Gallery post

Review's "Post to Gallery" (stills only in v1; a clip says "Video posting is
coming"). Contract agreed with the gallery's owner (displayxr-gallery-pvt#147,
draft); the camera side is `android/.../gallery/` (`GalleryProtocol` pure,
`GalleryClient` HTTP, `GalleryPoster` on the device), host-tested against
`tools/mock_gallery_server.py`.

1. The upload copy: the published still as the rectified pair only (MPF with two
   images), without `dxr:Calibration`, the raw lens images, the disparity map and
   their XMP fields (FORMAT.md 1.6), in the app's cache, deleted after the post.
2. `POST {origin}/api/camera-drafts` (`X-DXR-Client: displayxr-camera/<semver>
   (android)`), body `{kind, contentType, bytes, sha256, fileName}` -> 201
   `{draftId, uploadUrl, uploadToken, claimUrl, expiresAt}`.
3. `PUT uploadUrl` with the bytes, `Content-Type: image/jpeg`, `x-upsert: false`.
   Supabase signed upload: the token is the `token` query of the signed URL
   (storage-js `createSignedUploadUrl` returns it in `signedUrl`;
   `uploadToSignedUrl` PUTs raw bytes to `/object/upload/sign/<bucket>/<path>?token=`
   with `x-upsert`, `content-type`, `cache-control`). If a URL comes without it, the
   client adds `?token=uploadToken`; `UploadAuth.URL_TOKEN_AND_BEARER` also sends
   `Authorization: Bearer` should a gateway want it. An optional `uploadHeaders`
   object in the create answer (e.g. `{"apikey": "<anon key>"}` if the Supabase
   gateway turns out to need one) is sent as is on the PUT; no key is built into
   the app and header values are never logged.
4. `POST .../<draftId>/complete` -> 200 `{status: "ready"}`. Idempotent: asked once
   more when its answer is lost; 409 `not_uploaded` -> PUT once more, then complete;
   422 `not_ours` / `invalid` (`reason`) -> a plain notice. Photos with dxr
   metadata are exempt from the gallery's 1.8 side-by-side aspect rule (floor 1.0),
   so portrait phone stills post; the app never gates on aspect, and a 422 that
   still names the shape reads "This photo's shape can't be posted yet".
5. Open `claimUrl` (`{origin}/upload?draft=<id>#claim=<token>`) in the DisplayXR
   Browser when installed, else the default browser. The Android DisplayXR Browser's
   package is the unbranded Chromium `org.chromium.chrome`, so it is recognised by
   the manifest meta-data its build stamps (`com.displayxr.BROWSER_VERSION`), among
   the apps that open https links. Not in front when the post ends: it opens on the
   next resume. The claim URL and tokens are never logged.

Origin: a build setting (`BuildConfig.GALLERY_ORIGIN`, default
`https://displayxr-gallery.vercel.app`, `-PdxrcamGalleryOrigin=`); a debug build
also reads `debug.dxrcam.gallery_origin` (e.g. `http://localhost:3000` through
`adb reverse`, `tools/device_post_check.sh`). HTTPS only; cleartext to localhost in
debug builds only (network security config). Limits: still 40 MiB (41,943,040 B),
clip 100 MiB (104,857,600 B; clips are refused anyway while video is off). Errors -> one-line notices: no network, too large, rate limited (with
the Retry-After wait), gallery unavailable (503 / 5xx), not accepted. The post runs
on its own thread for the process: it outlives Review, a tap on the busy button
("Uploading… 42 %") cancels it, and it dies with the process (the stale copy is
swept at the next start; the gallery deletes unclaimed drafts after 24 h).

## Stages

0. Measurements on the device (stream sizes at 30 fps, still cost, tracking
   rate, focus behaviour, encoder limits).
1. Runtime extension v8 + vendor plug-in.
2. Viewfinder: skeleton, rectification, 3D preview, convergence.
3. Capture: format library, stills, video, review, focus.
4. Hand-off and gallery.
5. Depth features, polish, phone pass, release.
