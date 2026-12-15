# CLAUDE.md — DXR Camera

The 3D camera app for DisplayXR devices (Android first; Windows and macOS in
`desktop/`). It previews in 3D,
saves rectified, unconverged stereo photos and videos with the suggested
convergence in metadata, and hands off to the DisplayXR Media Player and the
DisplayXR Gallery. It replaces the vendor camera app.

Design (approved 2026-11-24): `docs/DESIGN.md`. File format contract:
`docs/FORMAT.md`. Read both before changing anything.

## The rules

1. **Extension wire protocol only.** The app is an OpenXR client. It never
   links or includes runtime internals (`xrt_*`, `aux_*`, compositor, driver
   code) and never a vendor SDK. It consumes the published DisplayXR extension
   headers (vendored under `third_party/displayxr-openxr/`, pinned).
   One stated exception: the convergence rule. `third_party/dxr_autoconv/`
   holds verbatim copies of the runtime's pure C files `u_stereo_auto.{c,h}`,
   `u_lift_autoconv.{c,h}` and what they include, with a `VENDOR.md` naming the
   runtime commit. Never edit them here; re-vendor.
2. **Who opens the camera** (desktop part decided by the owner, 2026-12-13).
   - **Android: the app never opens a camera.** Every frame comes from the
     runtime through `XR_DXR_stereo_camera`. No Camera2, no NDK camera, no
     CameraX in the app. The runtime owns the device so eye tracking keeps
     working on the front pair. (`tools/` probes may open the REAR pair for
     measurements; never the front.)
   - **Desktop: the app opens USB stereo cameras itself** (SDL3's camera API,
     `desktop/camera_usb.cpp`), **never a display's tracking camera**: anything
     named tracking, IR, infrared or depth is listed as blocked and refused
     even by its exact name (`desktop/camera_select.*` and its test). Opening
     it would stop the display from following the viewer. A plain webcam is
     opened only when the user picks it.
   - Both are a `CameraFeed` (`src/camera_feed.h`) to the shared code, so the
     runtime's `XR_DXR_stereo_camera` can be a second source on the desktop.
3. **Recorded pixels are rectified and unconverged.** (An external camera
   without a calibration is saved as it is and says so: `dxr:Rectified="false"`,
   no calibration, no baseline.) Convergence, focus and
   every effect live in metadata. The preview applies them; the file does not.
4. **Vendor neutral.** No device names, camera ids or vendor strings in app
   code. Device facts come from the runtime (camera properties, calibration).
   One stated exception: `desktop/camera_select.cpp` knows a USB stereo camera
   by its product name, because its frame (16:9, two squeezed eyes) looks like
   any webcam's and the system gives nothing else to tell it by.
5. **The stereo baseline is horizontal on the screen; never touch rotation
   settings** of a device. The activity asks for the orientation class the
   open camera needs (docs/DESIGN.md "Screen topology"): landscape on the
   tablets, portrait on a phone whose pair is side by side in portrait.

## Layout

```
android/            Gradle app (Kotlin activity + native Vulkan renderer)
desktop/            Windows / macOS app (SDL3 window, USB cameras, CMake)
src/                shared C++ (session, camera stream, rectify, preview, convergence, capture)
cmake/dxrmedia.cmake  the format library (public DisplayXR/displayxr-media, pinned tag; docs/FORMAT.md there)
shaders/            GLSL
third_party/        pinned vendored code (extension headers, dxr_autoconv, stb)
tools/              probes and scripts
branding/           logo sources and generator
docs/
```

The Android skeleton is adapted from `displayxr-demo-mediaplayer/android`
(read, adapt, re-type; do not depend on that repo at build time). Keep its
git-derived `versionCode` scheme.

## Build

`./gradlew :android:assembleDebug` (NDK 26.3, SDK at `~/Library/Android/sdk`).
Host tests: `cmake -S tests -B build-host-tests && cmake --build build-host-tests && ctest --test-dir build-host-tests`.

Desktop: `cmake -S desktop -B build-desktop -G Ninja -DCMAKE_BUILD_TYPE=Release
&& cmake --build build-desktop && ctest --test-dir build-desktop` (Vulkan SDK;
on macOS `brew install cmake ninja sdl3 jsoncpp vulkan-headers vulkan-loader
molten-vk glslang`). CI: `.github/workflows/build-desktop.yml`. Without a
camera: `--camera=fake` (`desktop/camera_fake.h` lists the options). For
unattended checks add `-DDXRCAM_DEBUG_TRIGGERS=ON` and `--commands=<file>`
(`desktop/app.cpp` `poll_commands`). **On a computer whose own camera must stay
off, run with `DXR_TRACKING_PROVIDERS=0 DXR_INPUT_PROVIDERS=0`**: an installed
webcam eye- or hand-tracking provider opens it as soon as any app asks the
runtime for the viewer. Video: the app owns the microphone (48 kHz stereo, open
only while recording, `desktop/clip_session.h`; WASAPI on Windows, because SDL's
capture buffer there is too small for a busy computer, SDL on macOS); the size, the colours and the
encoder are behind `desktop/clip_recorder.h`: the library in
`src/desktop/recorder/` (its own build, tests and
`dxr_record_test`: see its `CMakeLists.txt`; CI `build-recorder.yml`). It needs
an encode-only LGPL FFmpeg, built once by `scripts/build-recorder-ffmpeg.sh`
(Windows: `.ps1`, needs MSYS2) into `build-recorder-ffmpeg/install`.
`-DDXRCAM_RECORDER=OFF` builds the app without video, its controls then stay
hidden; `-DDXRCAM_STUB_RECORDER=ON` shows them with a recorder that writes
nothing. Never enable a GPL or nonfree part of FFmpeg. The synthetic camera brings a
synthetic microphone whose click falls on a flash in the picture. Linux is guarded in the code, not built.

The format library is the public `DisplayXR/displayxr-media` (pinned in
`cmake/dxrmedia.cmake`; `-DDXRMEDIA_SOURCE_DIR=<checkout>` for local work); it
builds and tests on its own: `cmake -S . -B build && cmake --build build && ctest --test-dir build`.

## Devices (shared hardware — read before any adb command)

- Take the pad lock first and act only if it prints `took:`:
  `~/Documents/GitHub/displayxr-installer/android-bundle/scripts/pad-lock.sh
  take|release|status <handle> [reason]` with `ANDROID_SERIAL` set. A refused
  take does not stop a chained command, so test the output.
- Tablet NP02J: `ANDROID_SERIAL=327343950099`. Never uninstall or clear
  `com.leialoft.display.config`, never install a locally built head-tracking
  service, keep 60 Hz, write no config values, do not change rotation.
- Anything that needs a person's face or eyes in front of the device: ask the
  user first.
- Uninstall or close what you launched when done.
- After a reinstall the runtime's camera-consent dialog (CameraConsentActivity)
  comes back and needs a person: device scripts detect it and stop with a clear
  message (tools/device_post_check.sh) rather than wait for a first frame.

## Working rules

- Branch per change; PRs are opened as drafts; nothing merges to `main`
  without the user's per-PR go.
- Logs: one-off lifecycle events at WARN, never per frame.
- Agents: you were given one workstream. Stay in it; report what you did not
  verify.
