# DisplayXR stereo media format, version 1 — moved

The format contract and its reference writer/reader (`dxrmedia`) now live in the
public repository **[DisplayXR/displayxr-media](https://github.com/DisplayXR/displayxr-media)**:
[`docs/FORMAT.md`](https://github.com/DisplayXR/displayxr-media/blob/main/docs/FORMAT.md).
Section numbers are unchanged, so every `FORMAT.md §n` reference in this repo
points there. This app consumes the library pinned to a tag (`cmake/dxrmedia.cmake`,
`DXRMEDIA_GIT_TAG`); a format change is a PR there, then a pin bump here.
