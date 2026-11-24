# Stage 0: what the NP02J rear stereo pair delivers

Measured 2026-11-24 on the NP02J tablet (serial 327343950099, Android 13, Snapdragon 8 Gen 2)
with the probe in `tools/stage0_probe/`. Raw results: `docs/stage0_results/result_*.json`
(one file per run). Nobody was in front of the tablet: it lay still in a **dark room**
(auto exposure sat at 33.25 ms, ISO 725/775; the luma thumbnail is near black). That matters
for the focus results and for still-image sizes; it does not matter for rates, latency or
session behaviour.

## Summary for the lead

| question | answer |
|---|---|
| Sensor frame rate | **29.80 fps** (33.558 ms per frame) in every working mode, even with 10 ms manual exposure and `SENSOR_FRAME_DURATION` 33.33 ms. The HAL reports 33.333 ms frame duration but delivers 33.558 ms. Nothing reaches 30.0. |
| Largest YUV size per lens at full rate | **3264x2448**. 4000x3000 and 4208x3120 YUV drop to 27.4-27.5 fps (about 1 frame in 12 lost) and latency doubles. |
| Largest PRIVATE size per lens at full rate | **4208x3120 (full sensor)** holds 29.80 fps on both lenses. |
| HEVC encode 3840x1080 @ 30 from a Surface | yes, `c2.qti.hevc.encoder`, 30.2 fps out, 0 dropped, median 41 ms latency; unpaced it reaches ~95 fps. |
| HEVC encode 5120x1440 @ 30 | yes, same encoder, 30.1 fps out, 0 dropped, median 52 ms; unpaced ~98 fps. |
| Still by reconfigure (stream -> full-res YUV session -> stream) | works; **~1.35 s with no stream frames** (1.53-1.61 s on the sensor clock). |
| Still output in the same session as the stream | **works**, no HAL trouble, for PRIVATE+JPEG, YUV+JPEG and PRIVATE+full-res YUV per lens. With `TEMPLATE_PREVIEW` or `TEMPLATE_ZERO_SHUTTER_LAG` the still arrives in **~320 ms with zero lost stream frames**. With `TEMPLATE_STILL_CAPTURE` it takes ~0.9 s and the stream stalls **403 ms (12 frames)** per still. |
| JPEG-only session, `TEMPLATE_STILL_CAPTURE` on the logical camera | works: one 4208x3120 JPEG per lens, same timestamp, 450-490 ms per pair (844 ms for the first, AE not converged). |
| Manual focus | one logical `LENS_FOCUS_DISTANCE` moves **both** lenses; reported value changes on the next result and is stationary after one frame (~260 ms from request to settled result). Per-lens focus requests are **not** offered (`availablePhysicalCameraRequestKeys` is empty). |
| Auto focus | **drives lens 0 only.** In continuous AF and after an AF trigger, lens 0 sweeps 0.4-15.6 D while lens 2 stays near 0.375 D; the logical result reports lens 2's value. Dark scene, so the AF outcome is not meaningful, but lens 2 not sweeping at all is. |
| Left-right exposure sync | **not measurable from metadata.** Both lenses' physical `SENSOR_TIMESTAMP` are identical on 99.7% of frames, and the image timestamps are perfectly periodic (interval std 0.000 ms): the HAL stamps both lenses with one synthesized time. |
| HAL / camera-service crashes | **none.** `cameraserver` (pid 2119) and the camera provider (pid 1428) kept their pids across all 29 runs; no tombstone, no service event. |

### Recommendation

**(i) Video / preview stream size.** One **PRIVATE** output per lens at **1920x1440** for
preview and video (29.80 fps, ~120 ms exposure-to-app latency, zero-copy to the GPU). Video
is then 3840x1440 SBS (or 3840x1080 after a 16:9 crop), which the HEVC encoder does in real
time with headroom. 4:3 full-sensor PRIVATE also holds 29.80 fps if a larger source is ever
wanted, at ~134 ms latency. If the runtime needs CPU-side YUV (e.g. for stereo matching),
stay at or below 3264x2448 per lens; 1280x960 YUV has the lowest latency (85 ms).
Plan for 29.80 fps, not 30: set the video track's timing from sensor timestamps.

**(ii) Still strategy.** Configure the session once with the stream output **plus one
4208x3120 JPEG (or YUV, if the runtime rectifies before encoding) per lens**, and take
stills with a **`TEMPLATE_ZERO_SHUTTER_LAG` (or `TEMPLATE_PREVIEW`) request targeting the
stream and still outputs**. Measured: ~320 ms request-to-both-JPEGs, both lenses carry the
same timestamp, the preview never drops a frame. Do not use `TEMPLATE_STILL_CAPTURE` on a
live stream (12-frame preview freeze), and do not reconfigure (1.35 s blackout). Image
quality per template was not compared (see below): the STILL_CAPTURE JPEGs were 2.7 MB,
PREVIEW 4.8 MB, ZSL 10.1 MB for the same dark scene, so the templates clearly process
differently (likely noise reduction / JPEG quality). Pick the template on a lit scene before
locking the design; if STILL_CAPTURE quality turns out to be needed, the 403 ms freeze is
the price.

**Focus**: the app's planned stereo-driven focus must drive the lenses with
`CONTROL_AF_MODE_OFF` + one `LENS_FOCUS_DISTANCE` on the logical camera (both follow, one
frame to settle). Do not rely on the HAL's AF: it moves lens 0 only, which would leave the
pair at different focus.

## Method

- Probe: `tools/stage0_probe/` (standalone Gradle app, Kotlin, Camera2, package
  `com.displayxr.camera.stage0`). `RearOnly` refuses ids 1, 3 and 5 by list and any id
  whose (or whose physical lenses') `LENS_FACING` is FRONT; every open goes through it.
  Only logical id 4 (hidden, opened by id) was opened. The app is uninstalled.
- One measurement per app launch (`run.sh`), driven by `run_all.sh` phases. `run.sh`
  records the `cameraserver` and camera-provider pids, the camera service event log and
  error traces before and after each run, and pulls the run's logcat (from the run's start
  time; logcat is never cleared).
- Streams: `OutputConfiguration.setPhysicalCameraId("0")` and `("2")`, one output each,
  `TEMPLATE_PREVIEW`, AE on, `CONTROL_AE_TARGET_FPS_RANGE` [30,30], AF continuous-video.
  ImageReader with 6 buffers; each image is acquired and closed at once (no copy), so the
  numbers are the HAL's, not the app's processing. PRIVATE readers use
  `USAGE_GPU_SAMPLED_IMAGE` (the zero-copy path). 1.5 s warm-up, then 10 s measured.
- fps = (frames - 1) / span of image timestamps. Pair = L and R image timestamps within
  5 ms. L-R start of exposure = difference of the two physical results'
  `SENSOR_TIMESTAMP` (`TotalCaptureResult.getPhysicalCameraTotalResults`). Latency =
  `elapsedRealtimeNanos()` at `onImageAvailable` minus the image timestamp (the timestamp
  source is REALTIME, so this is start of exposure to the app's callback; it includes the
  exposure itself).
- Encoder: `MediaCodec` HEVC, `createInputSurface`, EGL `RECORDABLE` surface, a GLSL
  shader drawing moving gradients plus 25% per-pixel hash noise each frame (hard content).
  VBR, I-frame every 1 s, `KEY_PRIORITY` 0. Paced = frames submitted on a 30 fps clock;
  unpaced = as fast as `eglSwapBuffers` returns (with `KEY_OPERATING_RATE` 240). 300 frames.
  The camera was not running during the encoder runs.

## 1. Pair streaming, one output per lens

Offered sizes (static characteristics, identical for ids 0, 2 and 4): YUV_420_888,
PRIVATE and JPEG at 4208x3120, 4160x3120, 4096x3072, 4080x3072, 4000x3000, 4208x2630,
2976x2976, 4096x2160, 3840x2160, 3280x2460, 3264x2448, 4080x1836, 2592x1944, 2560x1920,
2688x1512, 2304x1728, 2048x1536, 1920x1440, 1920x1200, 1920x1080, 1600x1200, 1440x1080,
1280x960, 1560x720, 1024x1024, 1280x720, 1024x768, 800x600, 864x480, 800x480, 720x480,
640x480, 640x360, 352x288, 320x240, 176x144, every one with a 33.33 ms minimum frame
duration (the table claims 30 fps at full size). JPEG stall durations: 85 ms at 4208x3120,
18 ms at 1920x1440. Also RAW16 4208x3120 and P010 at all YUV sizes. `maxNumOutputStreams`
(raw, processed, stalling) = (1, 3, 2) on id 4. Hardware level 3, sync type APPROXIMATE,
focus calibration APPROXIMATE, min focus 9.09 D on lens 0 and **14.29 D on lens 2** (the
logical camera reports 9.09), AE fps ranges [15,15] [24,24] [15,30] [30,30].

Measured (10 s each, AE on unless noted; "interval std" is over the physical timestamps):

| format | size per lens | fps L | fps R | pairs/s (<=5 ms) | intervals >1.5x frame (L/R) | interval std L (ms) | latency L median / p95 (ms) | latency R median (ms) |
|---|---|---|---|---|---|---|---|---|
| YUV | 1280x960 | 29.80 | 29.80 | 29.80 | 0/0 | 0.000 | 84.7 / 90.0 | 96.1 |
| YUV | 1920x1440 | 29.80 | 29.80 | 29.90 | 0/0 | 1.279 | 83.2 / 89.4 | 99.6 |
| YUV | 2560x1920 | 29.80 | 29.80 | 29.80 | 1/1 | 1.609 | 82.6 / 88.6 | |
| YUV | 3264x2448 | 29.80 | 29.80 | 29.80 | 0/0 | 2.098 | 101.5 / 111.7 | 110.7 |
| YUV | 4000x3000 | **27.38** | **27.39** | 27.48 | 23/23 | 13.114 | 220.8 / 250.8 | |
| YUV | 4208x3120 | **27.49** | **27.48** | 27.49 | 23/23 | 14.625 | 224.0 / 253.6 | 220.5 |
| YUV, 10 ms / ISO 800 manual | 1920x1440 | 29.80 | 29.80 | 29.80 | 0/0 | 1.434 | 59.0 / 63.0 | |
| YUV, 10 ms / ISO 800 manual | 3264x2448 | 29.80 | 29.80 | 29.90 | 0/0 | 0.000 | 65.9 / 77.2 | |
| YUV, 10 ms / ISO 800 manual | 4208x3120 | **27.49** | **27.49** | 27.59 | 21/21 | 14.729 | 197.5 / 229.7 | |
| PRIVATE | 1920x1440 | 29.80 | 29.80 | 29.80 | 0/0 | 0.826 | 119.1 / 123.6 | 128.5 |
| PRIVATE | 2560x1920 | 29.80 | 29.80 | 29.80 | 0/0 | 0.000 | 110.3 / 115.7 | |
| PRIVATE | 3264x2448 | 29.80 | 29.80 | 29.90 | 0/0 | 2.374 | 127.1 / 132.0 | |
| PRIVATE | 4000x3000 | 29.80 | 29.80 | 29.80 | 0/0 | 2.374 | 130.6 / 137.3 | |
| PRIVATE | **4208x3120** | **29.80** | **29.80** | 29.90 | 0/0 | 1.942 | 133.8 / 139.5 | 148.0 |

- **Rate**: 29.80 fps everywhere that keeps up; the image-timestamp interval is exactly
  33.558 ms with std 0.000 ms. Manual 10 ms exposure does not change it, so the sensor
  mode, not exposure, sets it.
- **YUV vs PRIVATE**: full-size YUV loses ~8% of frames (and both lenses lose the same
  frames); full-size PRIVATE does not. So the limit is the CPU-visible YUV path, not the
  sensor. PRIVATE costs ~30-35 ms more latency than YUV at the same size (likely an extra
  ISP/post-processing stage; the logs show the `RealtimePostProcessor*_EVA10` nodes).
- **Latency**: lens 2's images arrive ~12-16 ms after lens 0's (median 99.6 vs 83.2 ms at
  1920x1440 YUV), i.e. the two lenses are processed one after the other. A pairing
  consumer waits for the later one.
- **L-R start-of-exposure difference**: median 0.000 ms and p95 0.000 ms in every
  full-rate mode. This is **not evidence of tight sync**: the two physical results carry
  the same timestamp on 297-298 of 298 frames, and the image timestamps equal the logical
  timestamp for both lenses. The HAL publishes one synthesized stamp. The single frames that
  differ (max 9.6-17.4 ms) show the L stamp jumping by about half a frame and coming back.
  In the lossy full-size YUV modes, mismatched pairs show 16-18 ms (p95) and up to 52 ms.
  The true optical offset between the two sensors needs an optical measurement (e.g. both
  lenses viewing a fast LED or the rolling-shutter phase of 100/120 Hz light flicker); not
  done.
- Session configure took 86-124 ms for every stream combination.

## 2. PRIVATE outputs

Answered in the table above: the HAL accepts one PRIVATE (GPU-sampled) ImageReader per
physical lens at every size tried, and PRIVATE **raises the full-rate limit from
3264x2448 to the full 4208x3120 sensor**. Not tried: a SurfaceTexture consumer (the
ImageReader PRIVATE path is the AHardwareBuffer route the runtime would use).

## 3. HEVC encoding from a Surface

HEVC encoders on the device: `c2.qti.hevc.encoder` (= `OMX.qcom.video.encoder.hevc`), hardware,
96-8192 px each side, up to 160 Mbps; `.hdr` variant limited to 4096x2176; `.cq` variants and
`c2.android.hevc.encoder` limited to 512x512. Declared achievable frame rates: 42-65.5 fps at
3840x1080, 34.9-49.5 fps at 5120x1440.

| size | mode | encoder | input fps | output fps | dropped | encode latency median / p95 (ms) | bitrate set / achieved (Mbps) |
|---|---|---|---|---|---|---|---|
| 3840x1080 | paced 30 | c2.qti.hevc.encoder | 30.09 | 30.21 | 0 | 41.4 / 50.1 | 40 / 49.4 |
| 3840x1080 | unpaced | c2.qti.hevc.encoder | 100.55 | 94.52 | 0 | 257.5 / 289.8 (queueing) | 40 / 49.4 |
| 5120x1440 | paced 30 | c2.qti.hevc.encoder | 30.09 | 30.11 | 0 | 52.2 / 67.7 | 60 / 60.4 |
| 5120x1440 | unpaced | c2.qti.hevc.encoder | 103.63 | 97.78 | 0 | 236.6 / 340.3 (queueing) | 60 / 60.4 |

Both sizes are real time with ~3x headroom (the unpaced rate may be GPU- or EGL-bound rather
than encoder-bound; it is a lower bound on encoder throughput). VBR overshot 40 Mbps to
49 Mbps on the noise content at 3840x1080. Output frame arrival is bursty (interval std
6-8 ms) but averages 30 fps. Not measured: encoding while both camera streams run (shared
ISP/memory bandwidth and thermals).

## 4. Still capture cost

### 4a. Reconfigure: stream -> full-res YUV per lens -> stream

Stream YUV per lens, still = one `TEMPLATE_STILL_CAPTURE` request on a session of two
4208x3120 YUV outputs, then back to the stream. 3 repetitions per stream size.

| stream | still session configure (ms) | capture -> both images (ms) | stream session configure (ms) | stream gap, arrival (ms) | stream gap, sensor (ms) | still L-R phys stamp (ms) |
|---|---|---|---|---|---|---|
| 1920x1440 | 449 / 373 / 400 | 759 / 737 / 726 | 221 / 214 / 200 | **1383 / 1362 / 1343** | 1609 / 1565 / 1559 | 0 / -14.8 / 0 |
| 3264x2448 | 430 / 395 / 432 | 746 / 729 / 719 | 202 / 194 / 187 | **1360 / 1347 / 1316** | 1595 / 1558 / 1533 | -15.0 / 0 / -48.1 |

Exposure of the still matched the stream's (AE state carries over). Note the still pairs'
physical stamps sometimes differ by 15 or 48 ms here, unlike the streaming case.

### 4b. Stream + still output per lens in one session

Each combination: `isSessionConfigurationSupported` first (it answered `true` for all),
then configured once, stream running (1920x1440 per lens), 3 stills requested on top
(request targets both stream and still outputs), 2 s apart. Each was a separate launch
with a health check after; none disturbed the HAL.

| stream per lens | still per lens | still template | request -> still L / R (ms, 3 stills) | JPEG size L | stream max gap around still (ms) | stream fps L during run |
|---|---|---|---|---|---|---|
| PRIVATE 1920x1440 | JPEG 4208x3120 | STILL_CAPTURE (AF cont-picture) | 991/990, 860/908, 886/882 | 2.6-2.8 MB | 403 / 440 / 440 | 22.6 |
| YUV 1920x1440 | JPEG 4208x3120 | STILL_CAPTURE (AF cont-picture) | 968/965, 875/896, 933/886 | 2.6-2.8 MB | 403 / 403 / 403 | 23.3 |
| PRIVATE 1920x1440 | **YUV 4208x3120** | STILL_CAPTURE (AF cont-picture) | 1009/1045, 876/880, 931/912 | (YUV) | 403 / 403 / 403 | 23.8 |
| PRIVATE 1920x1440 | JPEG 4208x3120 | STILL_CAPTURE (AF cont-video) | 1033/1030, 896/919, 910/908 | 2.6-2.7 MB | 403 / 403 / 403 | 23.8 |
| PRIVATE 1920x1440 | JPEG 4208x3120 | **PREVIEW** | **325/321, 313/290, 323/318** | 4.7-4.9 MB | **33.6 (none lost)** | **29.80** |
| PRIVATE 1920x1440 | JPEG 4208x3120 | **ZERO_SHUTTER_LAG** | **344/318, 330/336, 327/324** | 10.0-10.1 MB | **33.6 (none lost)** | **29.80** |

In every case both lenses' still images carry the same timestamp as the request's result
(`still_img_ts_match_result` true) and the physical stamps agree. The second YUV-class output
per physical lens (PRIVATE stream + full-res YUV) **did not** abort the HAL on this build;
the earlier crash was with two YUV outputs on one lens, which was not retried.

### 4c. JPEG-only session, `TEMPLATE_STILL_CAPTURE` on the logical camera

Session = one 4208x3120 JPEG per physical lens, nothing else; 3 single captures, no
preview before them.

| capture | request -> both JPEGs (ms) | JPEG L / R | L-R image stamp | exposure |
|---|---|---|---|---|
| 1 | 844 | 3.38 / 3.14 MB | 0 | 8.33 ms (AE not yet converged) |
| 2 | 452 | 2.39 / 2.34 MB | 0 | |
| 3 | 491 | 2.40 / 2.34 MB | 0 | |

Works, but with no stream the first capture runs on unconverged AE; not a viewfinder design.

## 5. Focus

Stream YUV 1280x960 per lens. `CONTROL_AF_MODE_OFF`, one logical `LENS_FOCUS_DISTANCE`
per step, 1.5 s per step. "Settled" = first result after which `LENS_STATE` is
STATIONARY and the reported distance no longer changes.

| requested (D) | lens 0 reported | lens 2 reported | lens state on first new result | request -> settled result (ms), both lenses |
|---|---|---|---|---|
| 0 | 0.301 | 0.331 | stationary | 236 |
| 1 | 1.004 | 0.985 | MOVING, then stationary next frame | 261 |
| 2 | 2.004 | 1.984 | MOVING, then stationary | 261 |
| 4 | 4.016 | 4.000 | MOVING, then stationary | 259 |
| 6 | 6.024 | 6.024 | MOVING, then stationary | 260 |
| 9 | 9.009 | 9.009 | MOVING, then stationary | 265 |
| 0 (from 9) | 0.301 | 0.331 | MOVING, then stationary | 287 |

- **Both lenses follow one logical request.** The reported values are quantised (DAC steps)
  and never reach 0 D (0.30 / 0.33 D floor, ~hyperfocal 0.31 D). The first result reflecting
  a new request arrives ~220 ms after `setRepeatingRequest` (pipeline depth ~6-7 frames);
  the lens reports MOVING for one frame and STATIONARY on the next, even for 0 -> 9 D. With
  APPROXIMATE calibration the reported value may be the commanded position, not a sensed
  one; whether the image is sharp one frame later was not checked.
- **Per-lens focus request: not available** (`availablePhysicalCameraRequestKeys` empty on
  id 4), so the pair cannot be focused independently.
- **Continuous AF (CONTINUOUS_PICTURE, 5 s)**: lens 0 swept 0.40 -> 4.31 -> 7.87 -> 11.36 ->
  14.71 -> 15.62 D and parked at 0.40 D (PASSIVE_UNFOCUSED); lens 2 sat at 0.375 D
  throughout (single outliers 3.97 and 0.005). Max |L-R| 15.25 D. The logical result
  reported 0.375 (lens 2's value).
- **AF trigger (AUTO, centre region 840x624 on the logical active array)**: from infinity,
  lens 0 swept and locked at 2.004 D (FOCUSED_LOCKED after 2032 ms); lens 2 stayed at
  0.375 D. The trigger moves lens 0 only.
- Caveat: dark, low-contrast scene, so where AF ends is meaningless. The structural result
  (lens 2 does not follow AF) is what counts, and should be confirmed on a lit scene.

## 6. HAL and camera-service health

No crash. `cameraserver` pid 2119 and camera provider pid 1428 before the first run and after
the last (29 runs, every combination above); the camera service event log shows only this
probe's CONNECT/DISCONNECT on device 4; `Camera error traces (0)`; the crash log buffer has
no camera entries. No EVICT/REJECT involving the probe. The head-tracking service held no
camera during the runs (`Active Camera Clients: []`), so coexistence of the rear pair with an
active front tracker was **not** exercised here (the service log from earlier today shows
another app holding device 4 while the tracker held device 3, without eviction).

HAL log noise seen (not failures):

```
E CamX : [ERROR][CORE ] camxnodelegacy.cpp:6850 InputPortIndex() RealtimePostProcessor0_EVA10_cam0 cannot find portId: 32
E CamX : [ERROR][CORE ] camxnodelegacy.cpp:6850 InputPortIndex() RealtimePostProcessor1_EVA10_cam2 cannot find portId: 32
```
~2 lines per frame per lens in every full-rate stream (about 1,320 per 12 s run).

```
E CamX : [ERROR][PPROC ] camxipenode.cpp:13428 GetChiNodeResidualCrop() Invalid chi node residual crop
```
~515 per run in the 4000x3000 / 4208x3120 YUV streams (the ones that lose frames), and ~30
per still reconfigure.

```
I CAM_WARN: CAM-ICP: cam_icp_mgr_handle_frame_process: 2417 ctx_id 3 req 303 dev 3 has been aborted[flushed]
```
on stopping the full-size YUV streams (in-flight requests flushed; expected).

## Measured vs not measured

Measured: offered sizes; per-lens fps, pair rate, interval jitter and exposure-to-callback
latency for YUV (6 sizes + 3 manual-exposure runs) and PRIVATE (5 sizes); HEVC 3840x1080 and
5120x1440 from a synthetic GL Surface, paced and unpaced; still by reconfigure (2 stream sizes
x 3); stream+still single sessions (3 output combinations, 3 templates); JPEG-only logical
still; manual focus steps; continuous AF and AF trigger per lens; HAL health after every run.

Not measured:
- The true optical L-R exposure offset (metadata stamps are synthesized; needs an optical test).
- Anything needing a lit scene: still image quality per template (NR, sharpness, JPEG
  quality), whether AF converges, whether the image is sharp one frame after a manual focus
  step, AE behaviour in light. File sizes above are for a near-black scene.
- Encoding with the camera running (concurrent ISP + encoder load), sustained thermals
  (all runs were 10-12 s), power.
- SurfaceTexture consumers (only ImageReader PRIVATE), 16:9 stream sizes, frame rates other
  than [30,30], RAW / P010 outputs.
- Two YUV outputs on one physical lens (known to abort the HAL; deliberately not retried).
- Coexistence with an active head tracker on the front pair, and with the DisplayXR runtime.
- Still from a full-resolution PRIVATE stream frame (no separate still output); this is
  feasible from the numbers (4208x3120 PRIVATE holds 29.80 fps) but was not tried.
- Eye-tracking rate (stage 0 item in DESIGN.md; out of this workstream).

## Reproduce

```bash
cd tools/stage0_probe && ./gradlew :app:assembleDebug
export ANDROID_SERIAL=327343950099 S0_OUT=/tmp/s0   # take the pad lock first (CLAUDE.md "Devices")
./run_all.sh install
./run_all.sh stream            # then focus_still, encode, combo_priv_jpeg, combo_yuv_jpeg, combo_priv_yuv
./run.sh combo_tpl5 --es test still_combo --es fmt priv --ei w 1920 --ei h 1440 --es still jpeg --ei reps 3 --ei template 5
python3 summarize.py "$S0_OUT"
./run_all.sh uninstall
```
