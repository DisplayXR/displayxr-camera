# displayxr-openxr (vendored, pinned)

The OpenXR headers this app compiles against: the Khronos core headers plus
the DisplayXR `XR_DXR_*` extension headers, copied verbatim from the runtime.

> **PRE-RELEASE PIN (v9 header).** `XR_DXR_stereo_camera.h` is the head of runtime
> draft PR **DisplayXR/displayxr-runtime#2943** (commit
> `8e89489735d3d7c108fdf5d4ae129da7c0852240`, spec v9: GPU-buffer frame delivery,
> §5.10, revised 2026-12-04 after the first device run: released frames are not held,
> `XR_STEREO_CAMERA_VERTICAL_REFINEMENT_PAUSED_BIT_DXR`), copied over the v8 copy below; no other file changed. The app runs on
> v7 / v8 runtimes too: it asks for GPU buffers only when the runtime reports spec
> 9 or later AND the camera lists the transport (`src/camera_stream.cpp`). Re-pin
> the whole directory to the release tag that ships spec v9 once it exists.
>
> **Earlier pre-release pin (the rest of the directory).** It is the head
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
| `XR_DXR_stereo_camera` | 9 (pre-release, PR #2943 at `8e8948973`: v8 + GPU-buffer delivery, §5.10) | `b72e4bd050bee1851a4406ddfbdec695611d1e338175cb29b8204d2a647625c6` |
| `XR_DXR_stereo_comfort` | 1 | `cb56377f0c066f1e9b0819bdaeedcb424a8a6214d3e2cbf7969ae24cf4cc87ae` |
| `XR_DXR_android_surface_binding` | 3 | `5ccfdedc9f27611a5f1647db7652a1855706c511628521ed318cbab3b224a227` |
| `XR_DXR_display_info` | 26 | `5d871b185ca4602451c1ec3a271da7f72078f8e06ac407e7f66161c105fe9d72` |

Never edit these files here. To update: copy the directory again from a
runtime release tag (or, while v8 is unreleased, from the PR's head commit),
update this table, and rebuild.
