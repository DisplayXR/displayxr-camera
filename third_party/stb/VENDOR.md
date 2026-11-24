# stb (vendored, pinned)

- Source: https://github.com/nothings/stb at commit `6b5799bae8a1fe3792691ef4b72ae26434c3e799`
- Files: `stb_truetype.h` (v1.28), `stb_image.h` (v2.34), `stb_image_write.h` (v1.19), unmodified.
- Licence: public domain / MIT, dual (text at the end of each header).
- Used by: `src/ui` (stb_truetype, compiled with `STBTT_STATIC` so it never clashes
  with another copy in the app, e.g. Dear ImGui's); `stb_image*` only by the
  host-side `uipreview` tool, and `stb_image_write` by the viewfinder's debug dump
  (`src/preview_renderer.cpp`); `stb_image*` also by the `libs/dxrmedia` tests
  (making and decoding test JPEGs; the dxrmedia core never encodes or decodes pixels).

SHA-256:
```
5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b  stb_image_write.h
dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020  stb_image.h
428cfe93520f2aed5e413a220b0db5bba5b17e2ebe5a64e4a8efa9eeeb67ec5f  stb_truetype.h
```
