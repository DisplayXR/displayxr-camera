# DXR Camera

The 3D camera app for DisplayXR devices: live 3D preview, stereo photos and videos saved unconverged with the suggested convergence in metadata.

Status: in development. See `docs/DESIGN.md` and `docs/FORMAT.md`.

## Desktop (Windows, macOS)

Plug in a USB stereo camera (such as the Acer SpatialLabs Eyes), see it live in 3D in a window, and press the shutter, Space or Enter to take a photo. Photos go to `Pictures/DisplayXR`; click the thumbnail to open the last one. Video is not there yet.

You need the [DisplayXR runtime](https://github.com/DisplayXR/displayxr-runtime) installed and active.

- **Cameras.** Click the camera's name to choose another, to say how the two eyes lie in the picture (automatic, half or full side by side) and to swap them. The app remembers this for each camera. A 3D display's own tracking camera is listed as blocked and never opened.
- **Keys.** Space / Enter photo, V 2D / 3D, F full screen, Esc back.
- **Photos** are ordinary `.jpg` files with both eyes inside. From a half side-by-side camera each eye is stretched to square pixels with every row kept (3840 x 2160 per eye from a 3840 x 2160 frame).
- **Without a camera:** `--camera=fake`, or `--camera=file:<side-by-side picture>`. `--camera-list` prints the cameras and their formats. `--help` lists the rest.

Build: see `CLAUDE.md`.

## Android

`./gradlew :android:assembleDebug`
