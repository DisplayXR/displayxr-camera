# displayxr-openxr (vendored, pinned)

The OpenXR headers this app compiles against: the Khronos core headers plus
the DisplayXR `XR_DXR_*` extension headers, copied verbatim from the runtime.

> **PRE-RELEASE PIN.** This copy is NOT from a runtime release. It is the head
> of runtime draft PR **DisplayXR/displayxr-runtime#2803** (`XR_DXR_stereo_camera`
> spec v8: capture modes, controls, capture results, stills, and the vertical refinement
> for RAW consumers of §5.9), which is neither
> merged nor released. Only `XR_DXR_stereo_camera.h` differs from the `v2.70.5`
> release copy that was pinned before. Re-pin to the release tag that ships
> spec v8 once it exists. The app still runs on a v7 runtime (the released one):
> it detects v8 at run time (`src/camera_stream.cpp`, `CameraStream::init`) and
> keeps the runtime-rectified stream as its fallback.

| | |
|---|---|
| Source | `DisplayXR/displayxr-runtime`, `src/external/openxr_includes/openxr/` (the same files the public `displayxr-extensions` mirror publishes) |
| Commit | `92bb253f2ae111feab9c3cdf963e63fd5337e3ba` (branch `feat/stereo-camera-v8`, PR #2803, 2026-11-28: adds the calibration `source`; based on `v2.70.5`) |
| OpenXR API | 1.1.63 (`XR_CURRENT_API_VERSION`); the Android loader AAR in `android/build.gradle` is pinned to the same `1.1.63` |
| Files | every `*.h` of that directory (41) |

Extension spec versions in this copy that the app relies on:

| Extension | Spec | SHA-256 of the header |
|---|---|---|
| `XR_DXR_stereo_camera` | 8 (pre-release, PR #2803, with `XrStereoCameraVerticalRefinementDXR`) | `04ab5ee2e34a33148559a51570a95d2472206c43a21e52932d12e445dd358835` |
| `XR_DXR_stereo_comfort` | 1 | `cb56377f0c066f1e9b0819bdaeedcb424a8a6214d3e2cbf7969ae24cf4cc87ae` |
| `XR_DXR_android_surface_binding` | 3 | `5ccfdedc9f27611a5f1647db7652a1855706c511628521ed318cbab3b224a227` |
| `XR_DXR_display_info` | 26 | `5d871b185ca4602451c1ec3a271da7f72078f8e06ac407e7f66161c105fe9d72` |

Never edit these files here. To update: copy the directory again from a
runtime release tag (or, while v8 is unreleased, from the PR's head commit),
update this table, and rebuild.
