# uvc_probe

A command-line probe for a USB camera. It answers three questions:

- (a) Can the computer control exposure, gain, focus, white balance and zoom?
- (b) Can the computer fire the camera's own full-resolution shutter?
- (c) Can the computer see the camera's physical button?

It also measures what the video stream really delivers. The default target is USB id
`0733:011a`; use `--device VID:PID` or `--name TEXT` for another camera.

**Status: not yet run against a camera.** See [What is verified](#what-is-verified).

| command | what it does | changes the camera? |
|---|---|---|
| `list` | USB devices and cameras | no |
| `describe [--raw]` | decoded descriptors and a summary for (a), (b), (c) | no |
| `controls [--xu-read]` | current / min / max / step / default of each control | no |
| `set <control> <value> ...` | sets, waits for Enter, restores the old values | yes, then back (`--keep` skips the restore) |
| `stream --seconds N --out DIR [--audio]` | frame rate, jitter, repeats, JPEG details, 3 frames, `report.json` | starts the video |
| `listen --seconds N` | prints events while somebody presses the buttons | Windows: starts the video |
| `still --out DIR` | Windows only: fires the **standard** still trigger once | takes one still |

## Safety

- Every command except `list` refuses a camera whose name contains *track*, *IR*, *infrared* or
  *depth*, and USB id `04f2:b70c`. Those are display eye-tracking cameras. A tracking camera with an
  ordinary name would not be caught, so check `list` before using `--device` or `--name`.
- There is no code that writes to a vendor extension unit. `controls` asks an extension unit only for
  the length of its controls (plus the access flags on macOS); `--xu-read` also reads their values.
- No driver is replaced, nothing is installed, no admin rights are needed.
- `set` restores on Enter, at the end of `--seconds`, and on Ctrl+C. It cannot restore if the window is
  closed or the process is killed; unplug the camera in that case.
- `stream --audio` reports sound levels only. No sound is saved.

## On the day: macOS, 5 minutes

Get the binary from the `uvc_probe-macos-universal` artifact of the "Build uvc_probe" run (or build it,
below). Use a new folder for the results:

```bash
tar xzf uvc_probe-macos.tar.gz
xattr -d com.apple.quarantine ./uvc_probe 2>/dev/null   # only needed after a browser download
mkdir -p results-mac
```

1. **Plug the camera straight into the Mac**, no hub. Then:
   ```bash
   ./uvc_probe list | tee results-mac/1-list.txt
   ```
   Look for `0733:011a ... video`. If it shows another id, add `--device VID:PID` to every command below.
2. **Read the descriptors.** This answers most of (a), (b) and (c); if there is time for one step only, do this one.
   ```bash
   ./uvc_probe describe --raw | tee results-mac/2-describe.txt
   ```
3. **Read the controls.**
   ```bash
   ./uvc_probe controls | tee results-mac/3-controls.txt
   ```
4. **Stream.** macOS asks for camera (and microphone) permission for the terminal app: click Allow. If the
   terminal says permission is off, turn it on in System Settings > Privacy & Security, restart the
   terminal and repeat.
   ```bash
   ./uvc_probe stream --seconds 10 --audio --out results-mac/stream | tee results-mac/4-stream.txt
   ```
   Have something moving in view. Repeated frames mean little on a still scene. Look at the three saved frames.
5. **Buttons.** Start this, wait for the line `>>> PRESS THE CAMERA'S BUTTONS NOW`, then press **each button
   once briefly, wait 2 seconds, then hold it for 2 seconds**. Say aloud or write down which button and when.
   ```bash
   ./uvc_probe listen --seconds 30 | tee results-mac/5-listen.txt
   ```
   Some cameras report a button only while the video runs. If nothing showed, repeat with
   `./uvc_probe stream --seconds 60` running in a second terminal window.
6. **Optional, one real change.** Only if step 3 listed the control with values. Watch the picture in another app.
   ```bash
   ./uvc_probe set ae-mode 1 exposure-absolute 100
   ```
   Press Enter to restore.

## On the day: Windows, 5 minutes

Get `uvc_probe.exe` from the `uvc_probe-windows-x64` artifact. Open a normal (not administrator) Command
Prompt in its folder. Close every app that uses the camera. If SmartScreen objects, choose
More info > Run anyway: the file is not signed.

1. **Plug the camera straight into the PC**, then:
   ```bat
   mkdir results-win
   uvc_probe list > results-win\1-list.txt & type results-win\1-list.txt
   ```
   A display's own tracking camera should appear as `REFUSED`. Look for `0733:011a ... video`.
2. **Descriptors.**
   ```bat
   uvc_probe describe --raw > results-win\2-describe.txt & type results-win\2-describe.txt
   ```
   If Windows gives an error for the configuration, replug the camera and run it again at once.
3. **Controls, still pin and extension units.**
   ```bat
   uvc_probe controls > results-win\3-controls.txt & type results-win\3-controls.txt
   ```
4. **Stream.** This is where the JPEG details come from.
   ```bat
   uvc_probe stream --seconds 10 --audio --out results-win\stream > results-win\4-stream.txt & type results-win\4-stream.txt
   ```
   "Access denied": Settings > Privacy & security > Camera > let desktop apps access your camera.
5. **Buttons.** Run without redirection, so the prompt is visible. The tool starts the video itself. At
   `>>> PRESS THE CAMERA'S BUTTONS NOW`, press **each button once briefly, wait 2 seconds, then hold it for
   2 seconds**. Copy the text into `results-win\5-listen.txt`.
   ```bat
   uvc_probe listen --seconds 30 --out results-win\button
   ```
6. **The camera's own shutter.** Only if step 3 printed `still pin: PRESENT`:
   ```bat
   uvc_probe still --out results-win\still
   ```
7. **Optional, one real change**, if step 3 listed exposure with a `manual` mode:
   ```bat
   uvc_probe set exposure -6
   ```
   Press Enter to restore. `set exposure auto` is also accepted.

Zip the results folder. `2-describe.txt` can be decoded again on any computer:
`uvc_probe describe --from-file 2-describe.txt`.

## Reading the answers

- `describe` reports what the descriptors **claim**. `controls`, `still` and `listen` show what works.
- UNKNOWN is never a polite NO. It means the descriptors cannot answer: they were damaged, or the channel
  exists but only the vendor knows its commands.
- Still capture method 1 counts as NO for (b): the "still" is a frame of the running video.

## What each system prevents

**macOS**

- The system camera driver owns the video control interface. `listen` asks for the status endpoint
  politely and never takes it by force, so it will probably print NOT AVAILABLE. macOS has no API that
  passes a camera button on to apps. A missing event on a Mac therefore says nothing about the button; use Windows.
- There is no API to fire a USB camera's own shutter.
- `controls` sends standard GET requests on the shared control pipe, which needs no exclusive access.
  A system or camera that rejects them shows an error per control.
- macOS may decode MJPEG before apps see it. The tool asks for the original bytes. If it gets decoded
  frames it says so, saves `.ppm` files, and the JPEG details have to come from Windows.

**Windows**

- The stock driver hides raw video class requests. `controls` shows what the driver makes of them:
  exposure is a power of two in seconds, and relative controls, auto-exposure priority and power line frequency are
  not listed. `describe` shows the true bitmaps.
- The status endpoint is not readable directly. The driver passes the camera trigger on as an event and as an image on the
  still pin; `listen` watches both. A button declared as "general purpose" may be swallowed by the driver.
- Still capture needs a still pin, which the driver creates only for method 2 or 3.
- `--audio` shows the Windows mixer format; the USB format is in `describe`.
- The Media Foundation parts are missing on Windows N editions until the Media Feature Pack is added.

## Build and test

No dependencies beyond the system SDK.

```bash
cmake -S tools/uvc_probe -B build-uvc && cmake --build build-uvc --config Release
ctest --test-dir build-uvc -C Release --output-on-failure
```

`src/uvc_desc.*` is a pure decoder: bytes in, text and facts out. The tests feed it
`tests/fixtures/stereo_camera_synthetic.txt` (**hand-built, not read from a real camera**), every truncation of it,
descriptors of length 0 and 1, oversized inner counts and random corruption. CI runs them under
the address and undefined-behaviour sanitizers.

`stream --input FILE` plays a `.mjpeg` file (macOS: also `.mov`) through the same frame handling as a camera.

## What is verified

| part | state |
|---|---|
| descriptor decoder, summary, refusal rule, JPEG and timing analysis, set/restore logic | unit-tested, with synthetic data |
| macOS `list`, `describe` | run on real USB devices that are **not** cameras |
| macOS frame and audio handling | run on generated movie files, not on a camera |
| macOS `controls`, `set`, live `stream`, and `listen` with a camera | compiled only |
| Windows `list` | runs in CI, but that machine has no USB devices, so the hub code is untested |
| every other Windows command on a device | compiled only |
