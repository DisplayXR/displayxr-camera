# camui — the DisplayXR Camera UI module

The app's controls, built to the approved spec (`docs/UI.md`, mock-ups in
`docs/ui/`). A self-contained C++17 module: **no camera, no OpenXR, no
session**. The host owns every piece of real state; the UI is a pure function
of a plain `State` plus a little animation state, and it returns

- **draw data** for one frame (`DrawList`: instanced quads in surface pixels), and
- **intents** from touch (`Intent`: shutter, set mode, tap at picture point, …).

A Vulkan backend (`camui_vk`) records the draw data into the host's command
buffer and render pass. The same backend renders off-screen on macOS
(MoltenVK) in `uipreview`, so the review renders are the device's pixels, not
an approximation.

```
src/ui/
  include/camui/camui.h        State, Intent, TouchEvent, DrawList, Ui
  include/camui/vk_renderer.h  VkRenderer
  ui.cpp        layout + paint per screen, touch -> intents, motion
  painter.cpp   dp -> pixel prims, pixel snapping, text runs, shadows
  text.cpp      Inter via stb_truetype, glyph atlas, animation helpers
  icons.cpp     the mock-ups' SVG icons, rasterized at exact pixel size
  vk_renderer.cpp, shaders/    one pipeline (ui.vert / ui.frag -> ui_spv.h)
  tools/uipreview.cpp, tools/scenes.cpp   preview + canned states
  tests/test_ui.cpp            host ctest
```

## Technology, and why

A small purpose-built renderer, not Dear ImGui.

- **Shapes are analytic.** Every rounded rect, pill, ring, switch, slider and
  bracket is one instanced quad whose fragment shader evaluates the exact
  signed distance to a rounded rect (per-corner radii, fill + inside stroke).
  Edges are anti-aliased to the pixel at any density and box edges are
  snapped to device pixels, the way a browser lays out the mock-ups. ImGui's
  draw list tessellates arcs into segments with a 1 px fringe, which faceted
  the 84 dp shutter ring and the 24 dp switch knobs at 2x.
- **Text is rasterized at its exact pixel size** (stb_truetype, coverage, x
  sub-pixel positioning in quarter pixels) from Inter instances generated for
  the exact weights *and optical sizes* the UI uses, with tabular figures and
  kerning baked in (`tools/ui/build_fonts.py`). ImGui bakes one atlas size
  per font and has no kerning; matching the mock-ups' text widths (measured
  within 0.05 px of Chrome) was not possible with it.
- **Icons come from the mock-ups' own SVG path data**, parsed once and
  rasterized on the CPU by signed distance at the size drawn, so overlapping
  strokes join cleanly and 2x is as crisp as 1x.
- **No global context.** ImGui's single global context would collide with a
  host (or a debug overlay) that already uses ImGui; camui is a plain object.
- **Small.** ~3 k lines plus stb_truetype. No stock widgets, no styling layer
  to fight: every control is drawn by code in `ui.cpp` that names the
  mock-up value it reproduces.

The cost is owning text layout. That is bounded here: left-to-right Latin
UI strings, one line each, no wrapping (none of the screens wrap).

## API

```cpp
#include "camui/camui.h"
#include "camui/vk_renderer.h"

camui::Ui ui;
ui.set_viewport(width_px, height_px, density);  // density = px per dp (2.0 on 2560x1600)

camui::VkRenderer ui_vk;
camui::VkRenderer::Config cfg;
cfg.physical_device = phys; cfg.device = dev;
cfg.render_pass = pass; cfg.subpass = 0;
cfg.color_attachment_count = 1;       // of that subpass; the UI writes attachment 0
cfg.samples = VK_SAMPLE_COUNT_1_BIT;  // the subpass's sample count
cfg.target_srgb = false;              // true only if attachment 0's VIEW is *_SRGB (see below)
cfg.frames_in_flight = 2;            // frame_slot in [0, 2)
ui_vk.init(cfg);                      // false: log once at WARN and run without UI
ui_vk.set_image(camui::kSlotThumbnail, last_capture_view,  // when the thumbnail changes
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, /*srgb_view=*/false);
```

`State` (see `camui.h` for every field): screen, mode, recording state +
elapsed + clip target, camera name, capture text, viewer tracked, focus
capability, camera status, reticle (position normalised to the picture, distance,
locked, serial), depth meter (fractions of the bar: comfort box, scene range,
screen plane), warning (kind, suggested distance, offer front camera), hint,
pro panel values, review values.

Intents (`IntentKind`): `Shutter`, `PhotoWhileRecording`, `PauseResume`,
`SetMode`, `Flip`, `SetProOpen`, `SetFocusMode`, `SetFocusDistance`,
`SetDepthPlaneMode`, `SetExposure`, `SetGrid`, `SetKeepOriginals`,
`SetDepthGuide`, `TapPicture`, `DoubleTapPicture`, `OpenReview`, `Back`,
`Toggle2D`, `Delete`, `OpenInPlayer`, `PostToGallery`, `SetBlur`,
`SetReviewDepthPlane`, `Scrub`, `WarningAction`, `CameraCardAction`, and for
the app's Review stage `ReviewPrev` / `ReviewNext` (value 1 = a swipe),
`PlayPause`, `ConfirmDelete`, `CancelDelete`.
Slider intents carry `phase` (`Begin`/`Change`/`End`/`Cancel`): preview on
`Change`, commit on `End`; on `Cancel` (the system cancelled the touch, or the
host called `reset_input()`) restore the intent's `value`, which is the value
from before the drag — and a focus drag that had switched the mode to Manual
is followed by `SetFocusMode` back to the original mode. Units: focus in metres (`INFINITY` at the end), exposure in
EV, the review sliders 0..1; `focus_to_slider` / `slider_to_focus` /
`format_distance` / `format_ev` / `format_clock` are public so the host and UI
agree.

Rules the host can rely on:

- A tap that hits no control is a **picture tap**, normalised to
  `ui.picture_rect()` (the viewfinder: the surface left of the rail; review:
  between the bars). Chrome that is not a control (the rail scrim, the panel
  body, cards, bars) swallows taps.
- `TapPicture` fires on release; a second tap within 300 ms and 48 dp fires
  `DoubleTapPicture` instead (so the host sees tap then double tap; double
  tap = automatic overrides the tap's target). Taps longer than 500 ms or
  moving more than 8 dp are not taps. A clock that went backwards between
  two taps counts as "long ago": no double tap.
- One pointer drives the UI. A second finger going down cancels the first
  finger's pending tap or button press (a pinch never focuses); a slider drag
  carries on. A `Cancel` naming any pointer ends the gesture (Android's
  ACTION_CANCEL is gesture-wide).
- Stale gestures cannot block input: a `Down` from the tracked pointer id
  (its `Up` was lost) or from any pointer after the tracked one has been
  silent for 2 s starts a fresh gesture; `update()` drops a gesture silent
  for 30 s; `reset_input()` drops one at once (call it on pause and focus
  loss; `set_viewport()` calls it on every size or density change).
- Inside the pro panel, a vertical drag that starts anywhere but on a slider
  scrolls the content (when it is taller than the panel) and cancels the
  press it started on.
- Pressing a control and sliding off it cancels the press. Sliders jump to
  the touch and drag; a switch row is tappable along its whole width.
- Every touch target is at least 44 dp and no two targets overlap: the tests
  measure the targets the layout produced (and that each is reachable at its
  centre) for every scene on every supported surface (see Tests). The one
  exception is a control partly scrolled out of the pro panel's view.
- Toggles emit the *new* value (`SetGrid 0` when the grid is on).
- Dragging the focus slider while focus is Linked or Lock first emits
  `SetFocusMode Manual`.

## Integrating it in the host (per frame)

```cpp
// UI thread (Kotlin onTouchEvent -> JNI): queue, don't touch camui here.
//   push {type, pointerId, x, y (surface px), t = SystemClock.uptimeNanos()/1e9}
// Render thread:
for (auto &e : drain_touch_queue()) ui.touch(e);
const camui::DrawList &dl = ui.update(state, now_seconds);  // same clock as the touches
for (const camui::Intent &i : ui.take_intents()) apply(i, &state);  // host decides

ui_vk.prepare(cmd, frame_slot, dl, ui);      // OUTSIDE the render pass (atlas upload)
vkCmdBeginRenderPass(cmd, ...);
draw_camera_picture(cmd, left_eye);          // the 3D picture first
draw_camera_picture(cmd, right_eye);
ui_vk.draw(cmd, frame_slot, left_eye_rect);  // then the SAME UI into both eyes:
ui_vk.draw(cmd, frame_slot, right_eye_rect); // zero disparity = at the screen plane
vkCmdEndRenderPass(cmd);
```

- **Both eyes, zero disparity.** `draw()` maps the DrawList's pixel space onto
  the rect you pass. Pass the two eye tiles and the UI lands identically in
  each. For crisp text call `set_viewport` with the *tile's* pixel size and a
  density scaled by `tile_width / panel_width` — one glyph texel per pixel;
  a UI laid out at one size and drawn into a smaller tile is resampled.
  (Alternatively draw it once into a window-space layer swapchain at panel
  resolution, as `displayxr-demo-mediaplayer/android` does for its HUD; the
  runtime then composites it at zero disparity. Same calls, one `draw()`.)
- **Colour encoding — exact fidelity needs a UNORM view.** camui's colours
  are sRGB-encoded values and the mock-ups blend in sRGB-encoded space (a
  browser). Draw through a **UNORM view** of the target; on an OpenXR
  swapchain whose format is `_SRGB` that means creating it with
  `XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT` and making a `_UNORM` view (what
  mediaplayer does for its HUD). If the host can only draw into an `_SRGB`
  view, it must set `Config::target_srgb`: without it every colour is
  encoded twice and the whole UI washes out (measured: the rail scrim over
  black reads (84,90,107) instead of (22,26,37)). With it, opaque colours
  match exactly (the backend test checks the 3D chip and shutter disc), but
  every translucent pixel — scrims, anti-aliased edges, all text — blends in
  linear light: the 72 % rail scrim over the test scene reads (30,36,55)
  instead of (23,26,38), so scrims look lighter and text thinner than the
  approved renders (mean difference 1.7/255 over the whole Main frame, up to
  66/255 on edges). A thumbnail bound through an `_SRGB` view is flagged
  with `set_image(..., srgb_view = true)` and comes out identical either way.
- **Touch coordinates** are pixels of the UI's own space (the size given to
  `set_viewport`). When that is the SurfaceView's size, pass MotionEvent
  coordinates as they are; when the UI is laid out at an eye tile's size,
  scale the touch by `tile_size / surface_size` before `touch()`.
- **Timing.** `update(state, t)` is deterministic in `t`: same state history
  and times give the same frame (tested). Use a monotonic clock in seconds.
  `settle()` jumps animations to their end (first frame, screenshots).
- **Thumbnail.** Bind the last capture's view to `kSlotThumbnail` and set
  `state.thumbnail_aspect`; it is cropped to fill (object-fit: cover). A new
  binding takes effect for each frame slot at that slot's next `prepare()`
  (its descriptor sets are updated then, never while a submission uses
  them). Keep a replaced view alive until every frame slot has been
  prepared once more. `set_image(slot, VK_NULL_HANDLE)` unbinds: image prims
  for that slot are skipped, so the thumbnail's own placeholder fill shows;
  atlas contents are never drawn in its place. For "no capture yet", set
  `state.thumbnail_available = false` (the dim empty frame).
- **Render-pass assumptions.** `draw()` is recorded in the `render_pass` /
  `subpass` given at init, writes colour attachment 0 only (others get write
  mask 0; give `color_attachment_count`), at `samples`. Changing any of
  these (new format, MSAA, a recreated pass) needs `set_render_pass(...)`;
  the old pipeline is destroyed once every frame slot has been prepared
  again. `draw()` leaves its pipeline, vertex buffer, descriptor set, push
  constants, viewport and scissor (= the target rect) bound; a host that
  draws after it re-binds its own pipeline and re-sets viewport/scissor.
- **Frame slots.** `prepare(cmd, slot, ...)` for slot N only after the
  previous submission that used slot N has completed (the host's per-frame
  fence). Everything per slot — the instance buffer, the staging rows, the
  descriptor sets — relies on it; nothing is ever freed or reset while
  recording.
- **Logging.** The module does not log. `init()` / `prepare()` return false on
  failure; log that once at WARN in the host.
- **Rotation / resize:** call `set_viewport` again (it resets input). A
  density change drops the glyph cache (re-rasterized at the new size on the
  next frame).
- **Threading:** one thread calls `touch`/`update`/`take_intents`.

The host decides what the meter and reticle show; the UI only draws them. In
the approved Pro mock-up neither is visible while the panel is open — the
canned `Pro` scene hides them through the state, the UI itself does not.

## Layout on other surfaces

The approved layout is the 1280x800 dp landscape. Elsewhere:

- **Short landscape (phones).** The rail compacts in a fixed order until its
  contents fit its height, nothing overlapping and every target >= 44 dp:
  (0) the approved layout; (1) rail padding and gaps 24/22 -> 12; (2) the
  thumbnail 60 -> 48 dp; (3) the pro button leaves the rail for the
  picture's top-right corner (scrim disc); (4) the thumbnail leaves it for
  the picture's bottom-right corner. 2400x1080 @2.625 (914x411 dp) uses
  stage 2; 800x480 @1.5 (533x320 dp) stage 4. The meter shrinks to fit
  (min 120 dp tall, else hidden). In-picture rail controls hide under an
  open pro panel.
- **Portrait (docs/UI.md "Phone").** The rail runs along the bottom edge,
  132 dp tall, the mode switch horizontal, the same stages along its width
  (a 411 dp-wide phone uses stage 3); the meter stays on the left of the
  picture; the timer pill drops under the chips when they would meet; the
  pro panel sits above the rail, as tall as its content, under the chips.
- **Pro panel content scrolls** when taller than the panel: the header (title,
  close) stays, the content scrolls under it with a 3 dp position bar.
- **Warning card placement**: the first spot clear of the chips, the meter
  (and its labels), the reticle (and its label), the timer pill and any
  in-picture rail control, trying top centre (the mock-up), under the chips,
  under the timer, then the bottom of the picture; at each height centred,
  then beside the meter, then short of an in-picture thumbnail. With no
  clear spot, the least-covering bottom position. It takes taps only within
  its own bounds. When its title would not fit beside the button, the card
  stacks: text over button, advice on up to two lines.
- **Long and translated strings** end in "…" instead of running under
  anything: chips (the name keeps at least 55 % of the row; a chip with no
  room for a few characters is left out), the review top bar's centre group
  (info gives way, then the date), pill and card texts, panel labels and
  values, segment and button labels. The review bottom bar keeps a slider's
  label and value side by side: one row [sliders][actions] when that fits,
  else the actions take a second row, else each slider its own row.

## Fonts

Inter 4.1 instances at the weights and optical sizes used (8 files, 2.41 MB
embedded in total), covering Basic Latin, Latin-1, Latin Extended-A/B and
Extended Additional (Vietnamese), Greek and Cyrillic. Kerning is flattened
from GPOS into a private table among base letters (31-37 k pairs per
instance), and accented letters link to their base letter; text widths
match Chrome within 0.05 px for Latin, Greek, Cyrillic and Vietnamese
samples. Glyphs are rasterized lazily into one 2048x2048 R8 atlas (4 MiB CPU
+ 4 MiB GPU; only the rows in use are uploaded, by dirty band, through a
per-slot staging buffer sized to the band — the churn test peaks at 486 KiB
for 3 slots, where the first version allocated 4 MiB per slot).

A character no bundled font has (CJK, Arabic, emoji, ...) draws as camui's
own **fallback mark**: an x-height dotted circle (eight dots, the
typographic placeholder of U+25CC), 0.6 em wide, in the text's colour. It is
rasterized by camui like an icon, so it never depends on system fonts, and
it reads as "a character we cannot show" rather than a box or a "?".

## Review stage additions

`ReviewState` gained fields whose defaults draw the approved mock-up unchanged
(asserted: the mock-up sheet is pixel-identical, and the Review rects still
match Chrome): `depth_plane_has_distance` (false: the value reads "As shot" /
"Adjusted"), `playing` (clips: a 48 dp play / pause button before the
scrubber), `can_open_in_player` (false hides the button; Post takes its room),
`post_available` (false: Post drawn at 45 % and still tappable, the host says
why), `has_prev` / `has_next` (48 dp scrim arrows at the picture's edges, and
horizontal swipes of at least 64 dp on the picture: right to left = older),
`confirm_delete` (a modal panel-style card, Cancel outlined + Delete white;
while it is up the only controls are its two buttons), `notice` (a pill above
the bottom bar), `loading` ("Loading…" pill), `error` (a card, no action).
Scenes `ReviewStill`, `ReviewClip`, `ReviewDelete`, `ReviewNotice`,
`ReviewLoading`, `ReviewError` render them and join the layout grid test.

## Motion (docs/UI.md: 120–180 ms, ease-out)

Cubic ease-out, driven by `update`'s time: pro panel slide + fade (180 ms,
24 dp), record start/stop (shutter disc morphs to the 32 dp stop square,
rail controls cross-fade, timer pill fades, 180 ms), photo/video highlight
slide (150 ms), segmented highlight and switch knobs (150 ms), warning card
(160 ms, drops 8 dp), camera card (160 ms), hint pills (150 ms), reticle
appear (150 ms from 1.12x) and relax to the idle size 2 s after it was set
(180 ms; held while locked or warning), press feedback on every control
(120 ms; the shutter disc shrinks 10 %). `contact_motion.png` samples three
of them at 0/60/120/180 ms.

## Adding a screen

1. Add the enum value to `Screen` and its state struct to `State`.
2. Add any new control ids to `ControlId` (append; ids are stable).
3. Write `paint_<screen>()` in `ui.cpp` with the `Painter`: build in dp,
   use the `tok::` colours and `ts::` text styles (add styles there, not
   inline), call `p.hit(id, rect)` for each control and `p.absorb(rect)` for
   chrome that must not pass taps to the picture, and set `picture`.
4. Map new ids to intents in `Impl::fire` (buttons) or `Impl::slider`.
5. Add a canned scene in `tools/scenes.cpp`, render it with `uipreview`,
   compare against the design, and add hit/intent tests.

New icons: paste the SVG's path/rect/circle data into `icon_sources()` in
`icons.cpp` (24-unit viewBox; `M L H V A Z`, absolute and relative, are
supported).

## Build, preview, test

```sh
cmake -S src/ui -B build-ui -G Ninja && cmake --build build-ui
ctest --test-dir build-ui          # or ./build-ui/camui_tests
# under the Vulkan validation layers (Homebrew's, incl. synchronization validation):
export DYLD_LIBRARY_PATH=/opt/homebrew/lib VK_LAYER_PATH=/opt/homebrew/share/vulkan/explicit_layer.d
./build-ui/uipreview --validate --backend-test   # frames in flight + churn; exits 1 on any message
./build-ui/uipreview --validate                  # every render, validated
./build-ui/uipreview               # -> docs/ui/native/ (needs MoltenVK / a Vulkan driver)
./build-ui/uipreview --only Pro --diff --out /tmp/ui
```

`uipreview` renders every canned scene (`tools/scenes.cpp`: the five
mock-ups with the mock-ups' values, plus viewer lost, camera paused /
unavailable, front camera, front camera pro, video idle, recording paused, too
deep, review video / 2D / no depth map, and long / translated strings) at
1280x800 @1, 2560x1600 @2 and the phone surfaces 2400x1080 @2.625, 800x480 @1
and 1080x2400 @2.625 (portrait), the mock-up screens also at 1280x720,
1024x768 and 1920x1200 @1.5, over the mock-ups' own scene as the stand-in
camera picture, and writes:

| file | contents |
|---|---|
| `contact_mockups_1x.png` | each approved mock-up (left, Chrome) beside the native render (right) |
| `contact_<Screen>_2x.png` | the same at 2560x1600, one sheet per screen (crispness) |
| `contact_states_1x.png` | the "states not drawn" |
| `contact_aspects.png` | the mock-up screens at 16:9, 4:3 and 16:10 @1.5 |
| `contact_phone.png` | every scene at 2400x1080 @2.625, 800x480 @1 and 1080x2400 @2.625 |
| `contact_motion.png` | three transitions at 0/60/120/180 ms |

`--backend-test` exercises the Vulkan backend the way a host does: 3 frame
slots in flight with no wait-idle per frame, 240 frames drawn into both eyes
of a 2560x800 target, the thumbnail rebound every other frame (UNORM view,
_SRGB view, unbound), density changes (atlas resets), scene changes and a
`set_render_pass`. It fails if anything grows (descriptor sets, retired
objects, pipelines, staging), if the two eyes differ by one pixel value, or if
an `_SRGB` target changes an opaque colour, and prints the sRGB-vs-UNORM
probes quoted above. With `--validate` any validation message fails it.

## Tests

`camui_tests` (host ctest): positions against rects measured in Chrome;
the layout grid — every scene on 1280x800, 2560x1600, 1920x1080, 2400x1080,
800x480 and 1080x2400 at densities 1, 1.5, 2 and 2.625 (skipping the
combinations whose short side is under 320 dp, the supported floor) —
asserting targets >= 44 dp, no overlapping targets, each reachable at its
centre and on-screen, no shape or text partly off-screen, no text over a
control it does not label, no two chrome texts overlapping; hit-testing;
intents; sliders incl. Cancel; input robustness (Cancel from any pointer,
mismatched pointer, lost Up, stale pointer, reset, rotation, pinch, clock
regression, 30 s timeout); the scrolling pro panel; compact rail; portrait;
warning-card placement; ellipsis, UTF-8-safe cuts, script coverage and the
fallback mark; motion determinism; formatting.

Only the contact sheets are committed. References: `docs/ui/ref/` (rendered
by `docs/ui/ref/render_refs.py` with headless Chrome, defaults substituted
into the mock-ups' placeholders, the scene alone under `bg/`).

Android compile check (no app): `cmake -S src/ui -B build-ndk -G Ninja
-DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake
-DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29` builds `libcamui.a`
and `libcamui_vk.a` (tests and preview are off on Android).

Shaders: edit `shaders/ui.{vert,frag}`, run `shaders/build_shaders.sh`
(glslangValidator), commit the regenerated `ui_spv.h`.

## Fidelity notes

Matching the mock-ups meant matching how the browser lays them out, not only
the numbers in the CSS: font metrics are rounded to device pixels per metric
(12 dp Inter is a 15 px line, baseline 12), border widths snap down to whole
device pixels (1.5 dp is 1 px at 1x, 3 px at 2x; 2.5 dp brackets are 2 / 5
px), labels inside buttons are shaped without `tnum` (buttons do not inherit
`font-feature-settings`), and light text gets a coverage gamma
(`Painter::text_gamma_*`) calibrated against the references' ink (within ~3–5 %).

Deliberate differences from the mock-ups:

- **Depth guide card position.** In the mock-up the card (top 28, centred on
  the picture) overlaps the `4096 × 3072 per eye` chip at 1280 wide. The
  native card drops below the chips whenever they would collide.
- **Grid** lines sit exactly on the thirds of the picture; the mock-up's CSS
  background puts them 1 px off and adds a line on the rail edge and the
  bottom edge.
- **Thumbnail** art is the host's image cropped to fill the 56 dp inside the
  border; the mock-up's inline SVG overflows its button by the border width.
