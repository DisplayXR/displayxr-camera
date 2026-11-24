# dxr_autoconv (vendored, verbatim)

The runtime's convergence rule, compiled from its own sources (CLAUDE.md rule 1,
the one stated exception). Pure C, no graphics API, no runtime dependency.

| | |
|---|---|
| Source | `DisplayXR/displayxr-runtime`, `src/xrt/auxiliary/util/` |
| Commit | `1991e461036c2db48ba2d8ccc6e48d1f2514fd02` (tag `v2.70.5`, 2026-11-24) |
| Tests upstream | `tests/tests_aux_stereo_auto.cpp`, `tests/tests_aux_lift_autoconv.cpp` |

| File | SHA-256 |
|---|---|
| `util/u_stereo_auto.c` | `a2bc4dabb2579b703e186e0be7ef8173596372f59b3edac6f5b2b8ec1f674a4a` |
| `util/u_stereo_auto.h` | `7e4480bffb8d859cd809052792f4527f8eae06fd33310da645db2518ccd70210` |
| `util/u_lift_autoconv.c` | `69761e70c940330bd96f80e89ab08bf42157539793db55fd67d028858dfb178b` |
| `util/u_lift_autoconv.h` | `43489b08acd8d93549314669a4437614f9abad5a8c7991d87d8154777f9f6788` |
| `util/u_camera_profile.h` | `fb8ee3a5d642b48f26fbb352778d1ab9b7f9629175642ea53069768449b7c434` |

`u_camera_profile.h` is here only because `u_stereo_auto.h` includes it for
`struct u_legacy_stereo_auto`; its functions are declared but never defined or
called. The files keep the runtime's `util/` directory so their
`#include "util/..."` lines resolve unchanged with `third_party/dxr_autoconv` on
the include path. No shim headers were needed: the files include only the C
standard library.

**Sign.** These files measure disparity as `x_right - x_left` (positive = behind
the screen). The app and `docs/FORMAT.md` use `x_left - x_right`. The ONE place
that converts is `src/convergence.cpp` (see its header). Nothing else in the app
calls these files.

Never edit them here; re-vendor (copy the five files from a runtime tag, update
this table, run the host tests in `tests/`).
