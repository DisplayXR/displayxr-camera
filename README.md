# DXR Camera

The 3D camera app for DisplayXR devices: live 3D preview, stereo photos and videos saved unconverged with the suggested convergence in metadata.

Status: in development. See `docs/DESIGN.md` and `docs/FORMAT.md`.

## Desktop (Windows, macOS)

Plug in a USB stereo camera (such as the Acer SpatialLabs Eyes), see it live in 3D in a window, and press the shutter, Space or Enter to take a photo. Photos go to `Pictures/DisplayXR`; click the thumbnail to open the last one. Video is not there yet.

You need the [DisplayXR runtime](https://github.com/DisplayXR/displayxr-runtime) installed and active.

- **Cameras.** Click the camera's name to choose another, to say how the two eyes lie in the picture (automatic, half or full side by side) and to swap them. The app remembers this for each camera. A 3D display's own tracking camera is listed as blocked and never opened.
- **Keys.** Space / Enter photo, Ctrl+Shift+3 2D / 3D (Ctrl+Shift+2 for 2D, Ctrl+Shift+1 for 3D; Control on macOS too), F full screen, Esc back.
- **Photos** are ordinary `.jpg` files with both eyes inside. A half side-by-side camera squeezes both eyes into one frame: a 3840 x 2160 frame holds only 1920 x 2160 samples of each eye. The photo stretches each eye back to its true shape, 3840 x 2160 pixels in the file. Every row is kept and no detail is added across, so `dxr:EyeWidth` is the picture's size in the file, not the camera's resolution.
- **Eye and hand tracking through a webcam.** The optional DisplayXR open camera tracking can choose the same camera as this app. Without a choice of its own it takes the computer's built-in camera, or the first one listed, and on Windows always the first one listed. If the 3D view stops following you, or the app says its camera is in use, name the webcam it should use: `displayxr-cli tracking set open-tracking DEVICE "<part of the webcam's name>"`, then start the app again. Without another webcam, turn it off: `displayxr-cli tracking set open-tracking ENABLE 0`. Hand tracking has the same two settings: `displayxr-cli input set open-tracking-hands ...`.
- **Without a camera:** `--camera=fake`, or `--camera=file:<side-by-side picture>`. `--camera-list` prints the cameras and their formats. `--help` lists the rest.

Build: see `CLAUDE.md`.

## Android

`./gradlew :android:assembleDebug`
