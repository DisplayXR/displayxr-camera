package com.displayxr.camera.stage0

import android.graphics.BitmapFactory
import android.graphics.ImageFormat
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.util.Range
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executor
import java.util.concurrent.TimeUnit

/**
 * Which SENSOR MODE the rear pair runs for a given session, and what a still costs in it.
 *
 * One launch = one configuration of the logical camera 4 (lenses 0 + 2):
 *   one YUV_420_888 output per lens at w x h, optionally one JPEG output per lens at jw x jh,
 *   AE_TARGET_FPS_RANGE [fps, fps] as a session parameter and on every request, optional vendor
 *   int keys ("name=value,name=value") on the session parameters and the requests.
 * Reported per lens from the capture results: SENSOR_ROLLING_SHUTTER_SKEW (the readout time of
 * the sensor mode in use), SENSOR_FRAME_DURATION, SCALER_CROP_REGION, exposure, and the time
 * from an image's stamp to its arrival.
 * Stills, [stills] times:
 *   shot = "session":  a request to all outputs of the running session (needs the JPEG outputs);
 *   shot = "reconfig": a new session of the YUV outputs plus one JPEG per lens at jw x jh (or of
 *                      the JPEGs alone with shot = "reconfig_jpeg"), one request, then the stream
 *                      session again. The JPEG outputs are then NOT in the stream session.
 * sfps = the rate the in-session still request carries (0 = the stream's): 30 under a 59 fps
 * stream is read out from the full array, 59 is the binned image scaled up to the JPEG size.
 *
 * NEVER TEMPLATE_STILL_CAPTURE (template 2) above 30 fps: on the NP02J it starts a multi-frame
 * pipeline that never completes, and the camera service then lists no camera for any client until
 * the HAL process is restarted. The test refuses it.
 *
 * What it found on the NP02J (2026-11-29): the HAL picks the sensor mode from the requested rate.
 * 30 = full array (read-out 32.5 ms); 59 = the 2x2 binned whole-field mode (16.4 ms, steady 59 fps);
 * 60 = a high-speed mode at 42 irregular fps.
 */
class ModeTests(private val cm: CameraManager, private val outDir: java.io.File? = null, private val name: String = "mode") {
    /** Set to a stream name ("L" / "R") to write that stream's next image's luma as y_<name>_<stream>.pgm. */
    @Volatile var torch = false
    @Volatile var stillFps = 0
    private val dumpWanted = java.util.concurrent.ConcurrentHashMap<String, Boolean>()
    private val LOGICAL = "4"; private val L = "0"; private val R = "2"

    private data class Img(val stream: String, val ts: Long, val arrival: Long, val bytes: Int, val w: Int, val h: Int)
    private data class Phys(val ts: Long, val exp: Long, val frame: Long, val skew: Long, val crop: String, val pixelMode: Int)
    private data class Res(val tag: Any?, val ts: Long, val arrival: Long, val phys: Map<String, Phys>, val fps: String)

    private val ht = HandlerThread("s0-mode").apply { start() }
    private val handler = Handler(ht.looper)
    private val exec = Executor { handler.post(it) }
    private val images = ConcurrentLinkedQueue<Img>()
    private val results = ConcurrentLinkedQueue<Res>()
    @Volatile private var failures = 0
    @Volatile private var error: String? = null
    private fun now() = SystemClock.elapsedRealtimeNanos()

    private fun reader(name: String, w: Int, h: Int, fmt: Int, max: Int): ImageReader {
        val r = ImageReader.newInstance(w, h, fmt, max)
        r.setOnImageAvailableListener({ rd ->
            val img = runCatching { rd.acquireNextImage() }.getOrNull() ?: return@setOnImageAvailableListener
            val t = now()
            var bytes = -1; var iw = img.width; var ih = img.height
            if (fmt == ImageFormat.JPEG) {
                val b = img.planes[0].buffer; bytes = b.remaining()
                val a = ByteArray(bytes); b.get(a)
                val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(a, 0, a.size, o)
                iw = o.outWidth; ih = o.outHeight
            }
            if (fmt != ImageFormat.JPEG && outDir != null && dumpWanted.remove(name) != null) {
                runCatching {
                    val pl = img.planes[0]; val b = pl.buffer; val row = ByteArray(iw)
                    java.io.File(outDir, "y_${this.name}_$name.pgm").outputStream().buffered().use { os ->
                        os.write("P5\n$iw $ih\n255\n".toByteArray())
                        for (y in 0 until ih) { b.position(y * pl.rowStride); b.get(row, 0, iw); os.write(row) }
                    }
                }.onFailure { Log.w(TAG, "dump failed: $it") }
            }
            images.add(Img(name, img.timestamp, t, bytes, iw, ih))
            img.close()
        }, handler)
        return r
    }

    private val cb = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(s: CameraCaptureSession, req: CaptureRequest, r: TotalCaptureResult) {
            val t = now()
            val phys = runCatching { r.physicalCameraTotalResults }.getOrNull()?.mapValues { (_, p) ->
                Phys(
                    p.get(CaptureResult.SENSOR_TIMESTAMP) ?: -1L,
                    p.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: -1L,
                    p.get(CaptureResult.SENSOR_FRAME_DURATION) ?: -1L,
                    p.get(CaptureResult.SENSOR_ROLLING_SHUTTER_SKEW) ?: -1L,
                    p.get(CaptureResult.SCALER_CROP_REGION)?.let { "${it.left},${it.top} ${it.width()}x${it.height()}" } ?: "none",
                    runCatching { p.get(CaptureResult.SENSOR_PIXEL_MODE) }.getOrNull() ?: -1,
                )
            } ?: emptyMap()
            results.add(Res(req.tag, r.get(CaptureResult.SENSOR_TIMESTAMP) ?: -1L, t, phys,
                r.get(CaptureResult.CONTROL_AE_TARGET_FPS_RANGE)?.toString() ?: "none"))
        }
        override fun onCaptureFailed(s: CameraCaptureSession, req: CaptureRequest, f: android.hardware.camera2.CaptureFailure) { failures++ }
    }

    private class Out(val reader: ImageReader, val phys: String)

    private fun request(dev: CameraDevice, targets: List<Out>, fps: Int, vkeys: Map<String, Int>, template: Int, tag: String?) =
        dev.createCaptureRequest(template).apply {
            targets.forEach { addTarget(it.reader.surface) }
            set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO)
            set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
            set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(fps, fps))
            set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
            set(CaptureRequest.LENS_FOCUS_DISTANCE, 0.5f)
            if (torch) set(CaptureRequest.FLASH_MODE, CameraMetadata.FLASH_MODE_TORCH)
            set(CaptureRequest.JPEG_ORIENTATION, 0)
            set(CaptureRequest.JPEG_QUALITY, 95.toByte())
            for ((k, v) in vkeys) {
                runCatching { set(CaptureRequest.Key(k, Int::class.javaObjectType), v) }
                    .onFailure { Log.w(TAG, "vendor key $k not settable: $it") }
            }
            if (tag != null) setTag(tag)
        }

    private fun configure(dev: CameraDevice, outs: List<Out>, params: CaptureRequest?): CameraCaptureSession? {
        val l = CountDownLatch(1)
        var out: CameraCaptureSession? = null
        val cfg = SessionConfiguration(SessionConfiguration.SESSION_REGULAR,
            outs.map { o -> OutputConfiguration(o.reader.surface).apply { setPhysicalCameraId(o.phys) } }, exec,
            object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) { out = s; l.countDown() }
                override fun onConfigureFailed(s: CameraCaptureSession) { error = "configure failed"; l.countDown() }
            })
        if (params != null) cfg.sessionParameters = params
        runCatching { dev.createCaptureSession(cfg) }.onFailure { error = "createCaptureSession: $it"; l.countDown() }
        if (!l.await(10, TimeUnit.SECONDS)) error = "configure timeout"
        return out
    }

    private fun med(v: List<Double>) = Stats.r(Stats.pct(v, 0.5), 2)

    /** The sensor timing the stream results in [res] report, per lens. */
    private fun timing(res: List<Res>, imgs: List<Img>): JSONObject {
        val o = JSONObject()
        for ((lens, name) in listOf(L to "L", R to "R")) {
            val p = res.mapNotNull { it.phys[lens] }
            val im = imgs.filter { it.stream == name }
            o.put(name, JSONObject().apply {
                put("results", p.size)
                put("skew_ms", med(p.map { it.skew / 1e6 }))
                put("skew_ms_distinct", JSONArray(p.map { Math.round(it.skew / 1e5) / 10.0 }.distinct().take(6)))
                put("frame_ms", med(p.map { it.frame / 1e6 }))
                put("exposure_ms", med(p.map { it.exp / 1e6 }))
                put("crop", JSONArray(p.map { it.crop }.distinct().take(4)))
                put("pixel_mode", JSONArray(p.map { it.pixelMode }.distinct()))
                put("images", im.size)
                if (im.size > 1) put("fps", Stats.r((im.size - 1) * 1e9 / (im.maxOf { it.ts } - im.minOf { it.ts }), 2))
                put("arrive_ms", Stats.summary(im.map { (it.arrival - it.ts) / 1e6 }, 1))
            })
        }
        val both = res.filter { (it.phys[L]?.ts ?: -1L) > 0 && (it.phys[R]?.ts ?: -1L) > 0 }
        o.put("phys_R_minus_L_ms", med(both.map { (it.phys[R]!!.ts - it.phys[L]!!.ts) / 1e6 }))
        o.put("result_fps_range", JSONArray(res.map { it.fps }.distinct().take(3)))
        return o
    }

    @android.annotation.SuppressLint("MissingPermission")
    fun run(w: Int, h: Int, jw: Int, jh: Int, fps: Int, secs: Int, stills: Int, shot: String, vkeyStr: String,
            sessionParams: Boolean, stillTemplate: Int): JSONObject {
        val o = JSONObject().put("test", "mode").put("yuv", "${w}x$h").put("jpeg", if (jw > 0) "${jw}x$jh" else "none")
            .put("fps", fps).put("shot", shot).put("vkeys", vkeyStr).put("session_params", sessionParams)
        if (stillTemplate == CameraDevice.TEMPLATE_STILL_CAPTURE && fps > 30) {
            return o.put("ok", false).put("error", "REFUSED: TEMPLATE_STILL_CAPTURE above 30 fps hangs the camera HAL on the NP02J")
        }
        val vkeys = vkeyStr.split(',').filter { it.contains('=') }.associate { it.substringBefore('=') to it.substringAfter('=').toInt() }
        RearOnly.check(cm, LOGICAL)
        var dev: CameraDevice? = null
        try {
            val l = CountDownLatch(1)
            cm.openCamera(LOGICAL, exec, object : CameraDevice.StateCallback() {
                override fun onOpened(c: CameraDevice) { dev = c; l.countDown() }
                override fun onDisconnected(c: CameraDevice) { error = "disconnected"; c.close(); l.countDown() }
                override fun onError(c: CameraDevice, e: Int) { error = "device error $e"; c.close(); l.countDown() }
            })
            l.await(10, TimeUnit.SECONDS)
            val d = dev ?: return o.put("ok", false).put("error", error ?: "open timeout")
            val yl = Out(reader("L", w, h, ImageFormat.YUV_420_888, 6), L); val yr = Out(reader("R", w, h, ImageFormat.YUV_420_888, 6), R)
            val jl = if (jw > 0) Out(reader("JL", jw, jh, ImageFormat.JPEG, 2), L) else null
            val jr = if (jw > 0) Out(reader("JR", jw, jh, ImageFormat.JPEG, 2), R) else null
            val yuv = listOf(yl, yr)
            val inSession = shot == "session" && jl != null
            val streamOuts = if (inSession) listOf(yl, yr, jl!!, jr!!) else yuv
            val stillOuts = when {
                jl == null -> emptyList()
                shot == "reconfig_jpeg" -> listOf(jl, jr!!)
                else -> listOf(yl, yr, jl, jr!!)
            }
            fun streamReq() = request(d, yuv, fps, vkeys, CameraDevice.TEMPLATE_PREVIEW, null).build()
            val t0 = now()
            var s = configure(d, streamOuts, if (sessionParams) streamReq() else null)
                ?: return o.put("ok", false).put("error", error)
            o.put("configure_ms", Stats.r((now() - t0) / 1e6, 1))
            s.setRepeatingRequest(streamReq(), cb, handler)
            Thread.sleep(1500)
            images.clear(); results.clear()
            Thread.sleep(secs * 1000L)
            dumpWanted["L"] = true; dumpWanted["R"] = true
            Thread.sleep(300)
            run {
                val ts = images.filter { it.stream == "L" }.map { it.ts }.sorted()
                val iv = ts.zipWithNext { a, b -> Math.round((b - a) / 1e5) / 10.0 }
                o.put("L_interval_ms_histogram", JSONObject(iv.groupingBy { it.toString() }.eachCount().toSortedMap() as Map<*, *>))
            }
            o.put("stream", timing(results.toList(), images.toList()))
            Log.w(TAG, "S0MODE stream ${o.get("stream")}")

            val arr = JSONArray()
            for (k in 0 until (if (stillOuts.isEmpty()) 0 else stills)) {
                val rep = JSONObject()
                val tShot = now()
                val lastBefore = images.filter { it.stream == "L" }.maxOfOrNull { it.arrival } ?: tShot
                if (!inSession) {
                    s = configure(d, stillOuts, if (sessionParams) request(d, stillOuts.filter { it === yl || it === yr }.ifEmpty { stillOuts }, 30, vkeys, CameraDevice.TEMPLATE_PREVIEW, null).build() else null)
                        ?: return o.put("ok", false).put("error", "still session: $error").put("stills", arr)
                    rep.put("still_configure_ms", Stats.r((now() - tShot) / 1e6, 1))
                    if (shot == "reconfig") s.setRepeatingRequest(request(d, yuv, 30, vkeys, CameraDevice.TEMPLATE_PREVIEW, null).build(), cb, handler)
                }
                val tReq = now()
                s.capture(request(d, stillOuts, if (inSession) (if (stillFps > 0) stillFps else fps) else 30, vkeys, stillTemplate, "still$k").build(), cb, handler)
                val dl = now() + 8_000_000_000L
                while (images.count { (it.stream == "JL" || it.stream == "JR") && it.arrival > tReq } < 2 && now() < dl) Thread.sleep(3)
                val tJ = now()
                val js = images.filter { (it.stream == "JL" || it.stream == "JR") && it.arrival > tReq }
                rep.put("request_to_both_jpegs_ms", if (js.size >= 2) Stats.r((js.maxOf { it.arrival } - tReq) / 1e6, 1) else JSONObject.NULL)
                rep.put("shot_to_both_jpegs_ms", if (js.size >= 2) Stats.r((js.maxOf { it.arrival } - tShot) / 1e6, 1) else JSONObject.NULL)
                rep.put("jpegs", JSONArray(js.map { "${it.stream} ${it.w}x${it.h} ${it.bytes}B" }))
                if (js.size >= 2) rep.put("jpeg_L_minus_R_ts_ms", (js.first { it.stream == "JL" }.ts - js.first { it.stream == "JR" }.ts) / 1e6)
                if (!inSession) {
                    val tBack = now()
                    s = configure(d, streamOuts, if (sessionParams) streamReq() else null)
                        ?: return o.put("ok", false).put("error", "back to stream: $error").put("stills", arr)
                    s.setRepeatingRequest(streamReq(), cb, handler)
                    rep.put("stream_configure_ms", Stats.r((now() - tBack) / 1e6, 1))
                }
                val dl2 = now() + 5_000_000_000L
                while (images.none { it.stream == "L" && it.arrival > tJ && it.ts > tJ } && now() < dl2) Thread.sleep(2)
                Thread.sleep(1500)
                val all = images.toList()
                val r = results.lastOrNull { it.tag == "still$k" }
                r?.let { rr ->
                    val pl = rr.phys[L]; val pr = rr.phys[R]
                    if (pl != null && pr != null) rep.put("still_phys_R_minus_L_ms", (pr.ts - pl.ts) / 1e6)
                    rep.put("still_result", JSONObject().apply {
                        for ((lens, name) in listOf(L to "L", R to "R")) rr.phys[lens]?.let { p ->
                            put(name, "skew ${p.skew / 1e6} ms, frame ${p.frame / 1e6} ms, exposure ${p.exp / 1e6} ms, crop ${p.crop}, pixel mode ${p.pixelMode}")
                        }
                    })
                }
                // viewfinder gap: longest interval between stream arrivals from the shot on (L lens)
                val arrL = all.filter { it.stream == "L" && it.arrival >= lastBefore }.map { it.arrival }.sorted()
                rep.put("viewfinder_gap_ms", Stats.r(arrL.zipWithNext { a, b -> (b - a) / 1e6 }.maxOrNull() ?: Double.NaN, 1))
                // the stream's sensor timing after the still (did the mode come back?)
                val after = results.filter { it.tag == null && it.arrival > now() - 1_000_000_000L }
                rep.put("stream_after", timing(after, all.filter { it.arrival > now() - 1_000_000_000L }))
                Log.w(TAG, "S0MODE still$k $rep")
                arr.put(rep)
                Thread.sleep(700)
            }
            runCatching { s.stopRepeating() }
            o.put("stills", arr)
            o.put("ok", true).put("capture_failures", failures).put("device_error", error)
        } catch (e: Throwable) {
            o.put("ok", false).put("exception", e.toString())
        } finally {
            val l2 = CountDownLatch(1)
            handler.post { runCatching { dev?.close() }; l2.countDown() }
            l2.await(5, TimeUnit.SECONDS)
            Thread.sleep(300)
            ht.quitSafely()
        }
        return o
    }
}
