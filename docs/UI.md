# DXR Camera — UI specification (approved 2026-11-24)

The owner approved the five mock-up screens. Their sources are in `docs/ui/`
(`Main`, `DepthHint`, `Recording`, `Pro`, `Review`, each a self-contained HTML
mock-up at 1280x800; open one in a browser to see it, the missing
`support.js` only matters for the design tool). The mock-ups are the
reference for layout, sizes, colours and wording. This file states the rules
they follow, so the native UI can be built to match and extended consistently.

## Principles

- The picture is the interface: the viewfinder fills the screen, in 3D.
- **Every control is flat, at the screen plane (zero disparity), identical in
  both eyes.** Nothing in the UI has depth. Text and icons stay sharp over the
  scene.
- Few controls, one accent. No decoration: no gradients, glows, blur panels or
  animated flourishes. Motion is short (120 to 180 ms, ease-out) and only
  explains a state change.
- Landscape first. All sizes below are for a 1280x800 dp reference; scale by
  the display's density, keep touch targets at or above 44 dp.

## Tokens

| Token | Value | Use |
|---|---|---|
| ink | `#FFFFFF` | text, icons, primary shapes |
| ink-dim | `#C3C6CD` | secondary text (on scrim only) |
| ground | `#0B0C0F` | text on white controls |
| scrim | `rgba(10,11,14,0.72)` | rail, bars, pills over the picture |
| scrim-light | `rgba(10,11,14,0.62)` | small chips and hints |
| panel | `rgba(14,15,19,0.92)` + 1 px `rgba(255,255,255,0.10)` border | pro panel |
| control | `rgba(255,255,255,0.12)` | round secondary buttons |
| track | `rgba(255,255,255,0.18)` | slider tracks, off switches |
| accent | `#F5C542` | focus + depth: reticle, screen-plane tick, active slider, on switches |
| record | `#FF453A` | recording only |
| warn | `#FF9F0A` | depth guide warnings only |

Type: Inter (or the system sans if Inter cannot be bundled), tabular figures.
Sizes: 17/600 titles and timer, 15/500-600 body and buttons, 13/500 hints,
12/600-700 chips and segment labels (caps labels +0.06em), 11/600 meter
labels. Text never sits on the bare picture without a scrim or pill, except
the meter labels, which carry a dark text shadow.

Radii: chips 6, pills 999, segments 9-14, buttons 12-14, panel 20, thumbnail
14. Round buttons 48, shutter 84 (4 px ring, 5 px gap, filled disc).

## Screens

### Viewfinder (`Main`)
- Right rail, 132 wide, full height, scrim. Top: pro button. Centre group:
  Photo/Video segmented switch (vertical), shutter, flip camera. Bottom:
  last-capture thumbnail (60, 2 px white border).
- Picture shape button (added 2026-11-30): a round 48 control in the rail
  under the pro button, reading the shape in force, `4:3` or `16:10`; a tap
  switches. The mode switch, shutter and flip keep their approved places. Shown
  only when the screen's shape is not the camera's; hidden in Video mode and
  while recording (a clip always fills the screen). On a rail too short for it
  (stage 5) it sits under the pro button on the picture's right edge.
  - `4:3` (default): the camera's whole picture, nothing cut, against the
    rail; the strip left of it and the rail are opaque black, so the shutter,
    flip, mode switch, pro button, thumbnail and the depth meter sit beside the
    picture, not over it. The chips, the hint pill, the reticle and cards stay
    over the picture. The grid divides the picture. A tap in the strip does
    nothing.
  - `16:10`: the picture fills the screen under the rail's scrim (the approved
    mock-up) and the photo is cut to the screen's shape.
  - The capture chip shows the size the next photo or clip will have, cut
    included (`4096 × 2560 per eye`).
- Top-left chips: `3D` (white chip, dark text; reads `2D` in dim style when
  the viewer is lost), camera name, capture size.
- Depth meter, left edge, 420 tall: a 6 px bar; an outlined box = the
  comfortable range; a filled white segment = the scene's near-to-far range;
  an accent tick = the screen plane. Labels FAR (top), SCREEN, NEAR (bottom).
  The scale is the ON-SCREEN disparity (what the viewer feels), from the
  runtime's comfort bounds (front f, behind b): the top three quarters of the
  bar span -1.5 b .. f on one linear scale (far overshoot, comfortable box,
  screen tick in true proportion); the bottom quarter is the near warn zone,
  f .. 3 f; nearer than 3 f, or nearer than the meter can measure, the segment
  is pegged at the bottom. The near end follows a hand within two probes
  (100-200 ms), holds its nearest reading for 1 s (`kPeakHoldS`) and then
  lets go slowly (time constant 0.6 s); see `src/near_probe.h`. The far end
  never reads behind infinity: blocks below the convergence rule's texture
  floor or matched at the search's far end are not taken for it, and it is
  clamped at 0 minus `kFarBehindInfinityTol` (0.005 eye widths, calibration
  residue); the convergence target uses the same clamped far end.
- Distance labels beside the scene's two ends (11/600, the meter style): how
  far that content is from the camera, Z = fx B / disparity from the
  rectified calibration (`meter_distance_label`, `src/depth_math.h`). The bar
  stays in on-screen depth; only the labels are camera distance. Precision
  follows half a pixel of disparity error: under 1 m in cm to 1 cm ("6 cm"),
  1-3 m to 0.5 m ("1.5 m"), then to 1 m up to the distance where half a pixel
  exceeds 25 % of the value (0.25 fx B / 0.5 px: 5.25 m on a 15 mm phone pair,
  about 16 m on a 45 mm pair), beyond it "> N m" (N that distance rounded
  down); disparity within half a pixel of zero reads "∞"; a near end beyond
  the meter's search reads "< 6 cm". No calibration: no labels. A label
  takes the place of FAR / NEAR when it lands on it and is dropped when it
  would cover SCREEN or a warning label.
- The screen plane's distance beside SCREEN, on its row, in the accent and
  the same 11/600 ("SCREEN 45 cm", "SCREEN ∞"): Z = fx B / (c W) for the
  APPLIED convergence c (the smoothed shift the preview draws with, not the
  probe's target), through the same formatter (`meter_screen_label`); c
  within half a pixel of zero, or behind it, reads "∞". Hidden without a
  calibration or a convergence. It never takes a row of its own, so it cannot
  land on FAR / NEAR, a distance or a warning label wherever the tick is; a
  scene-end distance on SCREEN's row gives way to it as before. The text
  changes at most every 0.25 s (`LabelThrottle`, `kScreenLabelMinIntervalS`).
  A tapped reticle words its distance with the same formatter (and so does
  Manual focus's, through `meter_distance_label_m`), so the two agree.
- Reticle: four corner brackets (2.5 px, accent), 140 square, with a label
  below: distance and "focus and depth" (rear) or distance and "depth" (fixed
  focus). Appears on tap, relaxes to a smaller idle state after 2 s.
- Hint pill, bottom centre of the picture area: shown the first few sessions
  only.
- The picture is enlarged by a fixed 4.2 % about its centre
  (`kViewfinderEdgeCrop` = 0.04 of the eye's width cut, shape kept), so the
  convergence shift leaves no strip at the sides that one eye only has
  picture for, up to |c| = 0.04 (typical: 0.01 - 0.05). It does NOT follow
  the convergence (the picture would pulse); a larger |c| narrows the frame
  for the excess, the same in both eyes. An eye wider than the screen uses
  its hidden spare width first (16:9 on 16:10: no enlargement). Taps, the
  reticle and the comfort bounds use the same mapping. Display only: photos
  and clips are not cropped, they save the full frame
  (DESIGN.md "The viewfinder's edge crop").

### Depth guide warning (`DepthHint`)
- The part of the scene range outside the comfortable box is drawn in warn,
  with a `TOO NEAR` (or `TOO DEEP`) label. TOO NEAR shows once the nearest
  content is 20 % past the front bound (a clear margin, not a flicker at the
  box's edge), or nearer than the meter can measure.
- A message card, top centre: warning icon, one-line title, one-line advice,
  and at most one action button. Reticle and its label switch to warn.
- Wording is plain and says what to do: "Too close for comfortable 3D" /
  "Step back to about 0.6 m, or use the front camera for close-ups".
- Capture is never blocked by a warning.

### Recording (`Recording`)
- Timer pill top centre: record dot, time, and the clip target when one is
  set. A 4 px progress line along the top edge of the picture, with a mark at
  the gallery clip length.
- Rail: photo-while-recording (48), stop (84 ring with a 32 rounded record
  square), pause. Mode switch, flip and thumbnail are hidden while recording.
- Reticle label shows a lock icon and "Subject locked".

### Pro controls (`Pro`)
- A 340-wide panel left of the rail, 16 margin, never covering the rail.
  Sections: Focus (Linked / Lock / Manual + distance slider, 11 cm to
  infinity), Depth plane (Follow subject / Hold), Exposure (EV slider with a
  centre mark), then switches: Grid, Keep originals, Depth guide.
- The pro button is filled white while the panel is open. Grid = rule of
  thirds, 1 px, 28 % white.
- Focus section is hidden on fixed-focus cameras.
- Capture sizes, after Exposure, each a two-segment control like Depth plane
  with the chosen size per eye in the header and one caption below. Every
  option keeps the full field of view, both eyes full width (never a crop):
  - PHOTO SIZE: Full (the camera's full still, e.g. 4096 × 3072; "Full
    resolution, takes a few seconds") / Fast (the viewfinder frame, e.g.
    1920 × 1440; "Viewfinder resolution, saved at once"). Default Fast.
    Hidden when the camera has no still larger than the viewfinder (no v8
    stills, e.g. the phone).
  - VIDEO SIZE: Full (the largest stream mode; "Most detail") / Smooth (the
    next smaller mode of the same field of view, e.g. 1280 × 960; "Smoother in
    low light"). Default Full. Hidden when there is only one such mode.
  Both are kept across launches. The capture chip shows the size the NEXT
  photo or clip will have (the exposure while the panel is open, as drawn).
- Full photos do not block the shutter: up to three photos may be outstanding
  (one being saved, two waiting). While a Full photo waits for its still, the
  hint pill reads "Saving full resolution…", or "Saving 2 full-resolution
  photos…" when more than one is outstanding; a press beyond that shows "One
  moment: still saving the last photos" for 2 s and takes nothing.

### Review and share (`Review`)
- Top bar 72, scrim: back to camera, `3D` chip + time + camera, then 2D
  toggle and delete.
- Bottom bar, scrim: Background blur slider (stills with a depth map only),
  Depth plane slider with an "as shot" mark, then two actions: Open in Player
  (outlined) and Post to Gallery (filled white, the single primary action).
  While a post runs, the same button reads its progress ("Uploading… 42 %")
  with a close icon, and a tap cancels it; the outcome is one notice pill
  (what happened, what to do). On a clip it is dimmed: "Video posting is
  coming".
- Videos replace the blur slider with a scrubber.
- The picture shows the common window: the shift that sets the depth plane
  leaves a strip at each side that one eye only has picture for (a doubled
  black bar on a 3D display), so the picture is enlarged about its centre
  inside the same rectangle, by 1 / (1 - |c|) for a shown convergence c (the
  same share cut top and bottom: the shape is kept), until both eyes fill the
  rectangle and its edges sit on the glass. A still follows the Depth plane
  slider as it moves (c of 0.03 is 3 %); a clip uses one value for the whole
  clip (its largest |c|, plus the slider's adjustment), so the size does not
  follow the per-frame convergence while it plays. At most 15 % of the width
  and height is cropped (the picture is then 17.6 % larger); past that the
  frame narrows instead, the same in both eyes. 2D shows
  the whole picture. Display only: files, Open in Player and Post to Gallery
  get the capture as saved (DESIGN.md "Review's common window").

## States not drawn (follow the same rules)

- Taking a photo (the shutter blink): at the press the picture closes like a
  shutter (a black veil to 92 % in 45 ms, with a 3 px white frame inside the
  picture's edge so it shows on a dark picture too) and opens again (160 ms)
  on the first new camera frame after the still, never sooner than 140 ms
  after the press. A photo that does not pause the camera's stream blinks for
  about a third of a second and waits for nothing. A photo that does (a
  sensor leaving its preview mode for one full read-out) stays closed for the
  pause, relaxing to a 66 % dim so the last picture shows through, with the
  shutter's disc held in. The veil and the frame are flat, under every
  control, the same in both eyes; the frame loop never stops. It opens 0.8 s
  after the press at the latest, whatever the camera does. A new capture's
  thumbnail pops once in the rail (114 % to 100 %, 180 ms). Rules and
  numbers: `src/shutter_blink.h`.
- Viewer lost: `3D` chip becomes `2D` (dim), one hint pill "Showing 2D until
  your eyes are found"; nothing else changes.
- Camera paused / unavailable: centred card in the picture area, panel style,
  one sentence and one action.
- Camera starting or switching (front <-> rear, another video size): no
  card and never a black picture. The last frame of the camera that was
  closed stays, at 38 % and flat (one eye in both, at the screen), and the
  new camera's picture rises from that dim in 0.2 s; at the app's start the
  first picture fades in from black. If the wait passes a quarter of a
  second, three small dots pulse in the middle of the picture. A card
  appears only when the user has something to read or do (permission,
  refused, unavailable, stopped).
- Front camera: same layout, mirrored preview, no focus controls.
- Phone (portrait-natural, pair upright in portrait): rail moves to the bottom
  edge, meter stays on the left; same tokens. The screen turns to the class in
  which the open camera's stereo baseline is horizontal (DESIGN.md "Screen
  topology").
- One facing only (e.g. a front pair and no rear): no flip button; the mode
  switch and the shutter re-centre between the pro button and the thumbnail.
- A dp is the same physical size in every orientation: 1280 dp along the
  panel's long side (on a 1080x2400 phone, portrait is 576x1280 dp; the rail
  stays 132 dp, the shutter 84 dp, the meter 420 dp).
- 3D not woven for the screen as held: `2D` chip and the hint pill "3D is not
  available in this orientation: showing 2D".
