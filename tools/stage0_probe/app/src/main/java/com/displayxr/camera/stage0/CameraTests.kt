package com.displayxr.camera.stage0

import android.graphics.Bitmap
import android.graphics.ImageFormat
import android.graphics.Rect
import android.hardware.HardwareBuffer
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.params.MeteringRectangle
import android.util.Log
import android.util.Range
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.abs

/**
 * Rear-pair measurements (docs/STAGE0.md). The logical camera is the hidden id 4 with physical
 * lenses 0 (L, main) and 2 (R, sub). One test per process launch: a new stream combination may
 * kill the camera HAL, and the host script checks the camera service between runs.
 */
class CameraTests(private val cm: CameraManager, private val outDir: File) {
    val LOGICAL = "4"; val L = "0"; val R = "2"

    private fun fmtOf(s: String) = when (s) {
        "yuv" -> ImageFormat.YUV_420_888
        "priv" -> ImageFormat.PRIVATE
        "jpeg" -> ImageFormat.JPEG
        else -> error("format $s")
    }

    /** PRIVATE readers ask for GPU sampling: the zero-copy (AHardwareBuffer -> texture) path. */
    private fun mkReader(cam: Cam, name: String, phys: String, w: Int, h: Int, fmt: String, max: Int = 6) =
        if (fmt == "priv") cam.reader(name, phys, w, h, ImageFormat.PRIVATE, max, HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE)
        else cam.reader(name, phys, w, h, fmtOf(fmt), max)

    private fun streamReq(cam: Cam, targets: List<Stream>, template: Int = CameraDevice.TEMPLATE_PREVIEW) =
        cam.device!!.createCaptureRequest(template).apply {
            targets.forEach { addTarget(it.reader.surface) }
            set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO)
            set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
            set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
            set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
        }

    /** Pair statistics over [imgs]/[res] for streams named [a] (lens L) and [b] (lens R). */
    fun analyzePair(imgs: List<ImgRec>, res: List<ResRec>, a: String, b: String): JSONObject {
        val ia = imgs.filter { it.stream == a }; val ib = imgs.filter { it.stream == b }
        val o = JSONObject()
        o.put("lens_L_images", Stats.intervals(ia.map { it.ts }))
        o.put("lens_R_images", Stats.intervals(ib.map { it.ts }))
        // pairs: image timestamps within 5 ms (two pointers)
        val ta = ia.map { it.ts }.sorted(); val tb = ib.map { it.ts }.sorted()
        var i = 0; var j = 0; var pairs = 0; val imgDiff = ArrayList<Double>()
        while (i < ta.size && j < tb.size) {
            val d = ta[i] - tb[j]
            if (abs(d) <= 5_000_000L) { pairs++; imgDiff.add(d / 1e6); i++; j++ } else if (d < 0) i++ else j++
        }
        val span = if (ta.size > 1) (ta.last() - ta.first()) / 1e9 else Double.NaN
        o.put("pairs_within_5ms", pairs)
        o.put("pair_rate_fps", Stats.r(pairs / span, 2))
        o.put("image_ts_L_minus_R_ms", Stats.summary(imgDiff))
        // start-of-exposure difference from each lens's own physical result
        val withBoth = res.filter { it.phys[L] != null && it.phys[R] != null && it.phys[L]!!.ts > 0 && it.phys[R]!!.ts > 0 }
        val soe = withBoth.map { (it.phys[L]!!.ts - it.phys[R]!!.ts) / 1e6 }
        o.put("results", res.size)
        o.put("results_with_both_physical", withBoth.size)
        o.put("phys_SOE_L_minus_R_ms", Stats.summary(soe))
        o.put("phys_SOE_abs_ms", Stats.summary(soe.map { abs(it) }))
        o.put("phys_L_intervals", Stats.intervals(withBoth.map { it.phys[L]!!.ts }))
        o.put("phys_R_intervals", Stats.intervals(withBoth.map { it.phys[R]!!.ts }))
        // does the image carry the logical stamp or its lens's own physical stamp?
        val physTsL = withBoth.map { it.phys[L]!!.ts }.toHashSet(); val physTsR = withBoth.map { it.phys[R]!!.ts }.toHashSet()
        val logTs = res.map { it.ts }.toHashSet()
        o.put("img_L_ts_equals_phys_L", ia.count { it.ts in physTsL }); o.put("img_L_ts_equals_logical", ia.count { it.ts in logTs })
        o.put("img_R_ts_equals_phys_R", ib.count { it.ts in physTsR }); o.put("img_R_ts_equals_logical", ib.count { it.ts in logTs })
        // latency: start of exposure (image ts, REALTIME clock) -> onImageAvailable
        o.put("latency_img_L_ms", Stats.summary(ia.map { (it.arrivalNs - it.ts) / 1e6 }, 2))
        o.put("latency_img_R_ms", Stats.summary(ib.map { (it.arrivalNs - it.ts) / 1e6 }, 2))
        o.put("latency_result_ms", Stats.summary(res.filter { it.ts > 0 }.map { (it.arrivalNs - it.ts) / 1e6 }, 2))
        o.put("exposure_L_ms", Stats.summary(withBoth.map { it.phys[L]!!.exposureNs / 1e6 }, 3))
        o.put("exposure_R_ms", Stats.summary(withBoth.map { it.phys[R]!!.exposureNs / 1e6 }, 3))
        o.put("frame_duration_L_ms", Stats.summary(withBoth.map { it.phys[L]!!.frameDurNs / 1e6 }, 3))
        o.put("iso_L", Stats.summary(withBoth.map { it.phys[L]!!.iso.toDouble() }, 0))
        o.put("iso_R", Stats.summary(withBoth.map { it.phys[R]!!.iso.toDouble() }, 0))
        return o
    }

    fun characteristics(): JSONObject {
        val o = JSONObject()
        for (id in listOf(LOGICAL, L, R)) {
            RearOnly.check(cm, id)
            val ch = cm.getCameraCharacteristics(id)
            o.put(id, JSONObject().apply {
                put("facing", ch.get(CameraCharacteristics.LENS_FACING))
                put("hw_level", ch.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL))
                put("physical_ids", JSONArray(ch.physicalCameraIds.toList()))
                put("active_array", ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE).toString())
                put("min_focus_diopters", ch.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE))
                put("hyperfocal", ch.get(CameraCharacteristics.LENS_INFO_HYPERFOCAL_DISTANCE))
                put("focus_calibration", ch.get(CameraCharacteristics.LENS_INFO_FOCUS_DISTANCE_CALIBRATION))
                put("sync_type", ch.get(CameraCharacteristics.LOGICAL_MULTI_CAMERA_SENSOR_SYNC_TYPE))
                put("fps_ranges", ch.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)?.joinToString())
                put("phys_request_keys", JSONArray(ch.availablePhysicalCameraRequestKeys?.map { it.name } ?: emptyList<String>()))
                put("max_regions_af", ch.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF))
                put("timestamp_source", ch.get(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE))
            })
        }
        return o
    }

    /** Test 1/2: one output of [fmt] per lens at w x h, [secs] measured after a 1.5 s warm-up. */
    fun pair(fmt: String, w: Int, h: Int, secs: Int, expNs: Long = 0, iso: Int = 0): JSONObject {
        val o = JSONObject().put("test", "pair").put("fmt", fmt).put("w", w).put("h", h).put("manual_exposure_ns", expNs).put("manual_iso", iso)
        val cam = Cam(cm)
        try {
            if (!cam.open(LOGICAL)) return o.put("ok", false).put("error", cam.error)
            val sl = mkReader(cam, "L", L, w, h, fmt); val sr = mkReader(cam, "R", R, w, h, fmt)
            o.put("supported_query", cam.supported(listOf(sl, sr)))
            val t0 = cam.now()
            val s = cam.configure(listOf(sl, sr)) ?: return o.put("ok", false).put("error", cam.error)
            o.put("configure_ms", (cam.now() - t0) / 1e6)
            s.setRepeatingRequest(streamReq(cam, listOf(sl, sr)).apply {
                if (expNs > 0) {
                    set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
                    set(CaptureRequest.SENSOR_EXPOSURE_TIME, expNs); set(CaptureRequest.SENSOR_SENSITIVITY, iso)
                    set(CaptureRequest.SENSOR_FRAME_DURATION, 33_333_333L)
                }
            }.build(), cam.resultCb, cam.handler)
            Thread.sleep(1500)
            o.put("warmup_images", cam.images.size)
            cam.clear()
            Thread.sleep(secs * 1000L)
            s.stopRepeating()
            val imgs = cam.images.toList(); val res = cam.results.toList()
            o.put("ok", true).put("capture_failures", cam.failures).put("device_error", cam.error)
            o.put("stats", analyzePair(imgs, res, "L", "R"))
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally { cam.close() }
        return o
    }

    /**
     * Test 4a: stream at [w]x[h] YUV, then reconfigure to full-res YUV per lens, take one pair
     * (TEMPLATE_STILL_CAPTURE), reconfigure back to the stream. [reps] times. Gap = first stream
     * frame after minus last stream frame before (sensor clock), per lens.
     */
    fun stillReconfig(w: Int, h: Int, reps: Int, fullW: Int = 4208, fullH: Int = 3120): JSONObject {
        val o = JSONObject().put("test", "still_reconfig").put("stream", "${w}x$h").put("still", "${fullW}x$fullH YUV")
        val cam = Cam(cm)
        try {
            if (!cam.open(LOGICAL)) return o.put("ok", false).put("error", cam.error)
            val sl = mkReader(cam, "L", L, w, h, "yuv"); val sr = mkReader(cam, "R", R, w, h, "yuv")
            val fl = mkReader(cam, "FL", L, fullW, fullH, "yuv", 2); val fr = mkReader(cam, "FR", R, fullW, fullH, "yuv", 2)
            val arr = JSONArray()
            var s = cam.configure(listOf(sl, sr)) ?: return o.put("ok", false).put("error", cam.error)
            s.setRepeatingRequest(streamReq(cam, listOf(sl, sr)).build(), cam.resultCb, cam.handler)
            Thread.sleep(2500)
            for (k in 0 until reps) {
                val rep = JSONObject()
                val tStart = cam.now()
                val streamExp = cam.results.lastOrNull()?.phys?.get(L)?.exposureNs
                // still session (createCaptureSession closes the stream session)
                val s2 = cam.configure(listOf(fl, fr)) ?: return o.put("ok", false).put("error", cam.error).put("reps", arr)
                val tCfg = cam.now()
                val before = cam.images.size
                s2.capture(streamReq(cam, listOf(fl, fr), CameraDevice.TEMPLATE_STILL_CAPTURE).apply {
                    set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
                    setTag("still")
                }.build(), cam.resultCb, cam.handler)
                val deadline = cam.now() + 5_000_000_000L
                while (cam.images.count { it.stream == "FL" || it.stream == "FR" } < 2 * (k + 1) && cam.now() < deadline) Thread.sleep(5)
                val tStill = cam.now()
                val st = cam.images.filter { (it.stream == "FL" || it.stream == "FR") }.takeLast(2)
                val stillRes = cam.results.lastOrNull { it.tag == "still" }
                // back to the stream
                s = cam.configure(listOf(sl, sr)) ?: return o.put("ok", false).put("error", cam.error).put("reps", arr)
                val tCfg2 = cam.now()
                s.setRepeatingRequest(streamReq(cam, listOf(sl, sr)).build(), cam.resultCb, cam.handler)
                val d2 = cam.now() + 5_000_000_000L
                while (cam.images.none { it.stream == "L" && it.ts > tStill } && cam.now() < d2) Thread.sleep(2)
                val tFirst = cam.now()
                // sensor-clock gap: last stream frame exposed before the still, first one after it
                val stillTs = st.minOfOrNull { it.ts } ?: tStill
                val lastBefore = cam.images.filter { (it.stream == "L" || it.stream == "R") && it.ts < stillTs }.maxOfOrNull { it.ts } ?: -1L
                val firstAfter = cam.images.filter { (it.stream == "L" || it.stream == "R") && it.ts > stillTs }.minOfOrNull { it.ts } ?: -1L
                rep.put("still_session_configure_ms", (tCfg - tStart) / 1e6)
                rep.put("still_capture_to_both_images_ms", (tStill - tCfg) / 1e6)
                rep.put("still_images", st.size)
                rep.put("still_L_minus_R_image_ts_ms", if (st.size == 2) (st.first { it.stream == "FL" }.ts - st.first { it.stream == "FR" }.ts) / 1e6 else JSONObject.NULL)
                stillRes?.let { r ->
                    val pl = r.phys[L]; val pr = r.phys[R]
                    if (pl != null && pr != null) rep.put("still_phys_SOE_L_minus_R_ms", (pl.ts - pr.ts) / 1e6)
                    rep.put("still_exposure_L_ms", pl?.exposureNs?.div(1e6)); rep.put("stream_exposure_before_ms", streamExp?.div(1e6))
                }
                rep.put("stream_session_configure_ms", (tCfg2 - tStill) / 1e6)
                rep.put("wall_total_ms", (tFirst - tStart) / 1e6)
                rep.put("stream_gap_sensor_ms", if (firstAfter > 0 && lastBefore > 0) (firstAfter - lastBefore) / 1e6 else JSONObject.NULL)
                val aB = cam.images.firstOrNull { it.ts == lastBefore }?.arrivalNs; val aA = cam.images.firstOrNull { it.ts == firstAfter }?.arrivalNs
                rep.put("stream_gap_arrival_ms", if (aA != null && aB != null) (aA - aB) / 1e6 else JSONObject.NULL)
                arr.put(rep)
                Thread.sleep(2000)
            }
            s.stopRepeating()
            o.put("ok", true).put("device_error", cam.error).put("capture_failures", cam.failures).put("reps", arr)
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally { cam.close() }
        return o
    }

    /**
     * Test 4b: one session holding a stream output AND a still output per physical lens.
     * [streamFmt] yuv|priv at w x h, [stillFmt] jpeg|yuv at full res. The HAL is first asked
     * (isSessionConfigurationSupported), then the session is configured once; if it works, the
     * stream runs and [reps] stills are requested on top of it.
     */
    fun stillCombo(streamFmt: String, w: Int, h: Int, stillFmt: String, reps: Int, fullW: Int = 4208, fullH: Int = 3120,
                   stillTemplate: Int = CameraDevice.TEMPLATE_STILL_CAPTURE): JSONObject {
        val o = JSONObject().put("test", "still_combo").put("stream", "$streamFmt ${w}x$h").put("still", "$stillFmt ${fullW}x$fullH").put("still_template", stillTemplate)
        val cam = Cam(cm)
        try {
            if (!cam.open(LOGICAL)) return o.put("ok", false).put("error", cam.error)
            val sl = mkReader(cam, "L", L, w, h, streamFmt); val sr = mkReader(cam, "R", R, w, h, streamFmt)
            val fl = mkReader(cam, "FL", L, fullW, fullH, stillFmt, 2); val fr = mkReader(cam, "FR", R, fullW, fullH, stillFmt, 2)
            val all = listOf(sl, sr, fl, fr)
            o.put("supported_query", cam.supported(all))
            Log.w(TAG, "still_combo: configuring $streamFmt ${w}x$h + $stillFmt ${fullW}x$fullH per lens (supported_query=${o.opt("supported_query")})")
            val s = cam.configure(all) ?: return o.put("ok", false).put("error", cam.error)
            o.put("configured", true)
            s.setRepeatingRequest(streamReq(cam, listOf(sl, sr)).build(), cam.resultCb, cam.handler)
            Thread.sleep(2500)
            cam.clear()
            val tReq = ArrayList<Long>()
            for (k in 0 until reps) {
                tReq.add(cam.now())
                s.capture(streamReq(cam, all, stillTemplate).apply {
                    set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                    setTag("still$k")
                }.build(), cam.resultCb, cam.handler)
                Thread.sleep(2000)
            }
            s.stopRepeating()
            val imgs = cam.images.toList(); val res = cam.results.toList()
            val arr = JSONArray()
            for (k in 0 until reps) {
                val r = res.firstOrNull { it.tag == "still$k" }
                val rep = JSONObject()
                if (r != null) {
                    val stl = imgs.firstOrNull { it.stream == "FL" && it.ts == r.ts }; val str = imgs.firstOrNull { it.stream == "FR" && it.ts == r.ts }
                    val anyL = imgs.filter { it.stream == "FL" && it.arrivalNs > tReq[k] }.minByOrNull { it.arrivalNs }
                    val anyR = imgs.filter { it.stream == "FR" && it.arrivalNs > tReq[k] }.minByOrNull { it.arrivalNs }
                    rep.put("request_to_still_L_ms", anyL?.let { (it.arrivalNs - tReq[k]) / 1e6 })
                    rep.put("request_to_still_R_ms", anyR?.let { (it.arrivalNs - tReq[k]) / 1e6 })
                    rep.put("still_L_bytes", anyL?.bytes); rep.put("still_R_bytes", anyR?.bytes)
                    rep.put("still_img_ts_match_result", stl != null && str != null)
                    if (anyL != null && anyR != null) rep.put("still_L_minus_R_img_ts_ms", (anyL.ts - anyR.ts) / 1e6)
                    val pl = r.phys[L]; val pr = r.phys[R]
                    if (pl != null && pr != null) rep.put("still_phys_SOE_L_minus_R_ms", (pl.ts - pr.ts) / 1e6)
                    // stream frames around the still: largest gap in the stream within +-1 s of it
                    val win = imgs.filter { it.stream == "L" && abs(it.ts - r.ts) < 1_000_000_000L }.map { it.ts }.sorted()
                    rep.put("stream_L_max_gap_around_still_ms", win.zipWithNext { a, b -> (b - a) / 1e6 }.maxOrNull())
                } else rep.put("still_result", "missing")
                arr.put(rep)
            }
            o.put("ok", true).put("device_error", cam.error).put("capture_failures", cam.failures).put("reps", arr)
            o.put("stream_stats_during_stills", analyzePair(imgs, res, "L", "R"))
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally { cam.close() }
        return o
    }

    /** Test 4c: a session of one JPEG per physical lens only; TEMPLATE_STILL_CAPTURE on the logical camera. */
    fun stillJpegOnly(reps: Int, fullW: Int = 4208, fullH: Int = 3120): JSONObject {
        val o = JSONObject().put("test", "still_jpeg_only").put("still", "jpeg ${fullW}x$fullH per lens")
        val cam = Cam(cm)
        try {
            if (!cam.open(LOGICAL)) return o.put("ok", false).put("error", cam.error)
            val fl = mkReader(cam, "FL", L, fullW, fullH, "jpeg", 2); val fr = mkReader(cam, "FR", R, fullW, fullH, "jpeg", 2)
            o.put("supported_query", cam.supported(listOf(fl, fr)))
            val s = cam.configure(listOf(fl, fr)) ?: return o.put("ok", false).put("error", cam.error)
            val arr = JSONArray()
            for (k in 0 until reps) {
                val t = cam.now(); val n0 = cam.images.size
                s.capture(streamReq(cam, listOf(fl, fr), CameraDevice.TEMPLATE_STILL_CAPTURE).apply {
                    set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
                    setTag("still$k")
                }.build(), cam.resultCb, cam.handler)
                val dl = cam.now() + 6_000_000_000L
                while (cam.images.size < n0 + 2 && cam.now() < dl) Thread.sleep(5)
                val got = cam.images.toList().drop(n0)
                val r = cam.results.lastOrNull { it.tag == "still$k" }
                arr.put(JSONObject().apply {
                    put("images", got.size)
                    put("request_to_both_ms", if (got.size >= 2) (got.maxOf { it.arrivalNs } - t) / 1e6 else JSONObject.NULL)
                    got.forEach { put("${it.stream}_bytes", it.bytes) }
                    val gl = got.firstOrNull { it.stream == "FL" }; val gr = got.firstOrNull { it.stream == "FR" }
                    if (gl != null && gr != null) put("L_minus_R_img_ts_ms", (gl.ts - gr.ts) / 1e6)
                    r?.phys?.let { p -> if (p[L] != null && p[R] != null) put("phys_SOE_L_minus_R_ms", (p[L]!!.ts - p[R]!!.ts) / 1e6); put("exposure_L_ms", p[L]?.exposureNs?.div(1e6)) }
                })
                Thread.sleep(1500)
            }
            o.put("ok", true).put("device_error", cam.error).put("capture_failures", cam.failures).put("reps", arr)
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally { cam.close() }
        return o
    }

    /** Test 5: manual focus steps, per-lens focus request (if allowed), continuous AF, AF trigger. */
    fun focus(w: Int, h: Int): JSONObject {
        val o = JSONObject().put("test", "focus").put("stream", "yuv ${w}x$h")
        val cam = Cam(cm)
        var thumbDone = false
        try {
            if (!cam.open(LOGICAL)) return o.put("ok", false).put("error", cam.error)
            val sl = cam.reader("L", L, w, h, ImageFormat.YUV_420_888, 6) { img ->
                if (!thumbDone) { thumbDone = true; saveThumb(img, File(outDir, "scene_L.jpg")) }
            }
            val sr = mkReader(cam, "R", R, w, h, "yuv")
            val s = cam.configure(listOf(sl, sr)) ?: return o.put("ok", false).put("error", cam.error)
            fun manual(d: Float, tag: String) = streamReq(cam, listOf(sl, sr)).apply {
                set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
                set(CaptureRequest.LENS_FOCUS_DISTANCE, d); setTag(tag)
            }.build()

            // 5a: steps
            s.setRepeatingRequest(manual(0f, "init"), cam.resultCb, cam.handler)
            Thread.sleep(2000)
            val steps = listOf(0f, 1f, 2f, 4f, 6f, 9f, 0f)
            val stepArr = JSONArray()
            for ((k, d) in steps.withIndex()) {
                cam.clear()
                val tag = "step$k"
                val tSet = cam.now()
                s.setRepeatingRequest(manual(d, tag), cam.resultCb, cam.handler)
                Thread.sleep(1500)
                val res = cam.results.toList().filter { it.tag == tag }.sortedBy { it.ts }
                stepArr.put(settle(d, res, tSet))
            }
            o.put("manual_steps", stepArr)

            // 5a': per-physical focus request (L 2 D, R 6 D), if the key is a physical request key
            val physKeys = cm.getCameraCharacteristics(LOGICAL).availablePhysicalCameraRequestKeys?.map { it.name } ?: emptyList()
            o.put("phys_request_keys_has_focus", "android.lens.focusDistance" in physKeys)
            if ("android.lens.focusDistance" in physKeys) {
                cam.clear()
                val b = cam.device!!.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW, setOf(L, R)).apply {
                    addTarget(sl.reader.surface); addTarget(sr.reader.surface)
                    set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
                    set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
                    set(CaptureRequest.LENS_FOCUS_DISTANCE, 4f)
                    setPhysicalCameraKey(CaptureRequest.LENS_FOCUS_DISTANCE, 2f, L)
                    setPhysicalCameraKey(CaptureRequest.LENS_FOCUS_DISTANCE, 6f, R)
                    setTag("perlens")
                }
                val t = cam.now()
                s.setRepeatingRequest(b.build(), cam.resultCb, cam.handler)
                Thread.sleep(1500)
                val res = cam.results.toList().filter { it.tag == "perlens" }.sortedBy { it.ts }
                o.put("per_lens_request_L2_R6", settle(Float.NaN, res, t))
            }

            // 5b: continuous AF
            cam.clear()
            s.setRepeatingRequest(streamReq(cam, listOf(sl, sr)).apply {
                set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE); setTag("caf")
            }.build(), cam.resultCb, cam.handler)
            Thread.sleep(5000)
            val caf = cam.results.toList().filter { it.tag == "caf" }.sortedBy { it.ts }
            o.put("continuous_af", trace(caf, 6))

            // 5c: move both to infinity, then AF_MODE_AUTO + trigger with a centre region
            s.setRepeatingRequest(manual(0f, "inf"), cam.resultCb, cam.handler)
            Thread.sleep(1500)
            val aa = cm.getCameraCharacteristics(LOGICAL).get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)!!
            val reg = MeteringRectangle(Rect(aa.centerX() - aa.width() / 10, aa.centerY() - aa.height() / 10, aa.centerX() + aa.width() / 10, aa.centerY() + aa.height() / 10), 1000)
            fun auto(trigger: Int?, tag: String) = streamReq(cam, listOf(sl, sr)).apply {
                set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_AUTO)
                set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(reg))
                trigger?.let { set(CaptureRequest.CONTROL_AF_TRIGGER, it) }
                setTag(tag)
            }.build()
            cam.clear()
            s.setRepeatingRequest(auto(null, "auto"), cam.resultCb, cam.handler)
            Thread.sleep(500)
            val tTrig = cam.now()
            s.capture(auto(CameraMetadata.CONTROL_AF_TRIGGER_START, "trigger"), cam.resultCb, cam.handler)
            Thread.sleep(3000)
            val at = cam.results.toList().filter { it.tag == "auto" || it.tag == "trigger" }.sortedBy { it.ts }
            val tr = trace(at, 6)
            val locked = at.firstOrNull { it.arrivalNs > tTrig && (it.afState == CameraMetadata.CONTROL_AF_STATE_FOCUSED_LOCKED || it.afState == CameraMetadata.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED) }
            tr.put("trigger_to_locked_ms", locked?.let { (it.arrivalNs - tTrig) / 1e6 })
            tr.put("locked_state", locked?.afState)
            tr.put("region", reg.toString())
            o.put("af_trigger_centre", tr)
            s.stopRepeating()
            o.put("ok", true).put("device_error", cam.error).put("capture_failures", cam.failures)
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally { cam.close() }
        return o
    }

    /** Settling of a focus step: per lens, reported distance over time and when LENS_STATE went STATIONARY for good. */
    private fun settle(target: Float, res: List<ResRec>, tSet: Long): JSONObject {
        val o = JSONObject().put("target_diopters", if (target.isNaN()) JSONObject.NULL else target)
        o.put("results", res.size)
        if (res.isEmpty()) return o
        o.put("first_result_after_set_ms", (res.first().arrivalNs - tSet) / 1e6)
        for ((name, id) in listOf("L" to L, "R" to R)) {
            val seq = res.mapNotNull { r -> r.phys[id]?.let { r to it } }
            if (seq.isEmpty()) { o.put(name, "no physical results"); continue }
            val final = seq.last().second
            // first index after which the lens is STATIONARY and the reported distance no longer changes
            var idx = seq.size - 1
            while (idx > 0 && seq[idx - 1].second.lensState == CameraMetadata.LENS_STATE_STATIONARY &&
                abs(seq[idx - 1].second.focusDist - final.focusDist) < 1e-3) idx--
            o.put(name, JSONObject().apply {
                put("reported_final", final.focusDist.toDouble())
                put("lens_state_final", final.lensState)
                put("settled_frame_index", idx)
                put("settle_ms_from_set", (seq[idx].first.arrivalNs - tSet) / 1e6)
                put("settle_ms_sensor_from_first", (seq[idx].first.ts - seq.first().first.ts) / 1e6)
                put("trace", JSONArray(seq.take(12).map { "%.3f/%d".format(it.second.focusDist, it.second.lensState) }))
            })
        }
        o.put("logical_reported_final", res.last().focusDist.toDouble())
        return o
    }

    /** Per-lens focus distance trace (every [every]th result) + final values and max |L-R|. */
    private fun trace(res: List<ResRec>, every: Int): JSONObject {
        val o = JSONObject()
        val both = res.filter { it.phys[L] != null && it.phys[R] != null }
        o.put("results", res.size)
        o.put("trace_L_R_afstate", JSONArray(both.filterIndexed { i, _ -> i % every == 0 }.map {
            "%.3f/%.3f/%d".format(it.phys[L]!!.focusDist, it.phys[R]!!.focusDist, it.afState)
        }))
        both.lastOrNull()?.let {
            o.put("final_L", it.phys[L]!!.focusDist.toDouble()); o.put("final_R", it.phys[R]!!.focusDist.toDouble())
            o.put("final_logical", it.focusDist.toDouble()); o.put("final_af_state", it.afState)
        }
        o.put("max_abs_L_minus_R", both.maxOfOrNull { abs(it.phys[L]!!.focusDist - it.phys[R]!!.focusDist).toDouble() })
        o.put("L_range", both.map { it.phys[L]!!.focusDist }.let { if (it.isEmpty()) "" else "${it.min()}..${it.max()}" })
        o.put("R_range", both.map { it.phys[R]!!.focusDist }.let { if (it.isEmpty()) "" else "${it.min()}..${it.max()}" })
        return o
    }

    /** A small grayscale JPEG of the luma plane, to see what the lens is looking at. */
    private fun saveThumb(img: android.media.Image, f: File) {
        runCatching {
            val p = img.planes[0]; val buf = p.buffer; val rs = p.rowStride
            val step = 4; val tw = img.width / step; val th = img.height / step
            val px = IntArray(tw * th)
            for (y in 0 until th) for (x in 0 until tw) {
                val v = buf.get(y * step * rs + x * step).toInt() and 0xff
                px[y * tw + x] = (0xff shl 24) or (v shl 16) or (v shl 8) or v
            }
            val bmp = Bitmap.createBitmap(px, tw, th, Bitmap.Config.ARGB_8888)
            f.outputStream().use { bmp.compress(Bitmap.CompressFormat.JPEG, 85, it) }
        }.onFailure { Log.w(TAG, "thumb failed: $it") }
    }
}
