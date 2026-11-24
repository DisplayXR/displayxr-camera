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
cfg.frames_in_flight = 2;            // frame_slot in [0, 2)
ui_vk.init(cfg);                      // false: log once at WARN and run without UI
ui_vk.set_image(camui::kSlotThumbnail, last_capture_view);  // when the thumbnail changes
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
`SetReviewDepthPlane`, `Scrub`, `WarningAction`, `CameraCardAction`.
Slider intents carry `phase` (`Begin`/`Change`/`End`): preview on `Change`,
commit on `End`. Units: focus in metres (`INFINITY` at the end), exposure in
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
  moving more than 8 dp are not taps.
- One pointer drives the UI; further fingers are ignored until it lifts.
- Pressing a control and sliding off it cancels the press. Sliders jump to
  the touch and drag; a switch row is tappable along its whole width.
- Every touch target is at least 44 dp (enforced in `Painter::hit`, asserted
  by the tests for every control of every scene at 1x and 2x).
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
- **Blending happens in the target's encoding.** The mock-ups were blended in
  sRGB-encoded space (a browser). Draw camui through a **UNORM view** of the
  target (as mediaplayer does on its `_SRGB` HUD) so scrims and text weights
  match the references; through an `_SRGB` view text reads thinner and scrims
  darker.
- **Touch coordinates** are pixels of the UI's own space (the size given to
  `set_viewport`). When that is the SurfaceView's size, pass MotionEvent
  coordinates as they are; when the UI is laid out at an eye tile's size,
  scale the touch by `tile_size / surface_size` before `touch()`.
- **Timing.** `update(state, t)` is deterministic in `t`: same state history
  and times give the same frame (tested). Use a monotonic clock in seconds.
  `settle()` jumps animations to their end (first frame, screenshots).
- **Thumbnail.** Bind the last capture's view to `kSlotThumbnail` and set
  `state.thumbnail_aspect`; it is cropped to fill (object-fit: cover). The
  view must stay valid while frames using it are in flight; call
  `set_image` again when it changes (a fresh descriptor set is made, so the
  in-flight frame keeps the old one).
- **Logging.** The module does not log. `init()` / `prepare()` return false on
  failure; log that once at WARN in the host.
- **Rotation / resize:** call `set_viewport` again. A density change drops the
  glyph cache (re-rasterized at the new size on the next frame).
- **Threading:** one thread calls `touch`/`update`/`take_intents`.

The host decides what the meter and reticle show; the UI only draws them. In
the approved Pro mock-up neither is visible while the panel is open — the
canned `Pro` scene hides them through the state, the UI itself does not.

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
./build-ui/uipreview               # -> docs/ui/native/ (needs MoltenVK / a Vulkan driver)
./build-ui/uipreview --only Pro --diff --out /tmp/ui
```

`uipreview` renders every canned scene (`tools/scenes.cpp`: the five
mock-ups with the mock-ups' values, plus viewer lost, camera paused /
unavailable, front camera, front camera pro, video idle, recording paused, too
deep, review video / 2D / no depth map) at 1280x800 @1 and 2560x1600 @2, the
mock-up screens also at 1280x720, 1024x768 and 1920x1200 @1.5, over the
mock-ups' own scene as the stand-in camera picture, and writes:

| file | contents |
|---|---|
| `contact_mockups_1x.png` | each approved mock-up (left, Chrome) beside the native render (right) |
| `contact_<Screen>_2x.png` | the same at 2560x1600, one sheet per screen (crispness) |
| `contact_states_1x.png` | the "states not drawn" |
| `contact_aspects.png` | the mock-up screens at 16:9, 4:3 and 16:10 @1.5 |
| `contact_motion.png` | three transitions at 0/60/120/180 ms |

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
