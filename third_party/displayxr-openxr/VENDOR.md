# displayxr-openxr (vendored, pinned)

The OpenXR headers this app compiles against: the Khronos core headers plus
the DisplayXR `XR_DXR_*` extension headers, copied verbatim from the runtime.

| | |
|---|---|
| Source | `DisplayXR/displayxr-runtime`, `src/external/openxr_includes/openxr/` (the same files the public `displayxr-extensions` mirror publishes) |
| Commit | `1991e461036c2db48ba2d8ccc6e48d1f2514fd02` (tag `v2.70.5`, 2026-11-24) |
| OpenXR API | 1.1.63 (`XR_CURRENT_API_VERSION`); the Android loader AAR in `android/build.gradle` is pinned to the same `1.1.63` |
| Files | every `*.h` of that directory (41) |

Extension spec versions in this copy that the app relies on:

| Extension | Spec | SHA-256 of the header |
|---|---|---|
| `XR_DXR_stereo_camera` | 7 | `e85a6312f8d8c5c7bdc5c32c1476f51589cdd64a26f8f31f6d1b80ae47a02d78` |
| `XR_DXR_stereo_comfort` | 1 | `cb56377f0c066f1e9b0819bdaeedcb424a8a6214d3e2cbf7969ae24cf4cc87ae` |
| `XR_DXR_android_surface_binding` | 3 | `5ccfdedc9f27611a5f1647db7652a1855706c511628521ed318cbab3b224a227` |
| `XR_DXR_display_info` | 26 | `5d871b185ca4602451c1ec3a271da7f72078f8e06ac407e7f66161c105fe9d72` |

Never edit these files here. To update: copy the directory again from a
runtime release tag, update this table, and rebuild.
