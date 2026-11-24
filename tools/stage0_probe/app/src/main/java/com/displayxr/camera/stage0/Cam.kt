package com.displayxr.camera.stage0

import android.annotation.SuppressLint
import android.hardware.HardwareBuffer
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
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
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executor
import java.util.concurrent.TimeUnit

const val TAG = "S0"

/**
 * THE GUARD. This probe may open only the rear stereo pair. The display's eye tracker uses a
 * front lens; opening any front camera evicts it. Front ids on the NP02J are 1, 3, 5: refused by
 * id, and any id whose LENS_FACING (or any of whose physical lenses' facing) is FRONT is refused too.
 */
object RearOnly {
    private val FRONT_IDS = setOf("1", "3", "5")

    fun check(cm: CameraManager, id: String) {
        require(id !in FRONT_IDS) { "REFUSED: camera $id is a front camera (hard-coded list)" }
        val ch = cm.getCameraCharacteristics(id)
        require(ch.get(CameraCharacteristics.LENS_FACING) != CameraCharacteristics.LENS_FACING_FRONT) {
            "REFUSED: camera $id reports LENS_FACING_FRONT"
        }
        for (p in ch.physicalCameraIds) {
            require(p !in FRONT_IDS) { "REFUSED: camera $id has front physical lens $p" }
            require(cm.getCameraCharacteristics(p).get(CameraCharacteristics.LENS_FACING) != CameraCharacteristics.LENS_FACING_FRONT) {
                "REFUSED: physical lens $p of $id reports LENS_FACING_FRONT"
            }
        }
    }
}

/** One image arrival: which stream, the image timestamp, and when the app saw it (elapsedRealtimeNanos). */
data class ImgRec(val stream: String, val ts: Long, val arrivalNs: Long, val bytes: Int = -1)

/** One physical lens's part of a capture result. */
data class PhysRec(
    val ts: Long, val exposureNs: Long, val frameDurNs: Long, val iso: Int,
    val focusDist: Float, val lensState: Int, val afState: Int,
)

/** One capture result (logical) plus each physical lens's own result. */
data class ResRec(
    val frame: Long, val tag: Any?, val ts: Long, val arrivalNs: Long,
    val afState: Int, val focusDist: Float, val lensState: Int,
    val reqFocus: Float?, val phys: Map<String, PhysRec>,
)

class Stream(val name: String, val physId: String?, val reader: ImageReader)

/** A camera device + sessions, with every image and result recorded. Blocking API for a test thread. */
class Cam(private val cm: CameraManager) {
    private val ht = HandlerThread("s0-cam").apply { start() }
    val handler = Handler(ht.looper)
    private val exec = Executor { handler.post(it) }

    var device: CameraDevice? = null; private set
    var session: CameraCaptureSession? = null; private set
    @Volatile var error: String? = null
    val images = ConcurrentLinkedQueue<ImgRec>()
    val results = ConcurrentLinkedQueue<ResRec>()
    @Volatile var failures = 0

    fun now() = SystemClock.elapsedRealtimeNanos()

    @SuppressLint("MissingPermission")
    fun open(id: String, timeoutS: Long = 10): Boolean {
        RearOnly.check(cm, id)
        val l = CountDownLatch(1)
        cm.openCamera(id, exec, object : CameraDevice.StateCallback() {
            override fun onOpened(c: CameraDevice) { device = c; l.countDown() }
            override fun onDisconnected(c: CameraDevice) { error = "disconnected"; Log.w(TAG, "camera $id disconnected"); c.close(); l.countDown() }
            override fun onError(c: CameraDevice, e: Int) { error = "device error $e"; Log.w(TAG, "camera $id error $e"); c.close(); l.countDown() }
        })
        l.await(timeoutS, TimeUnit.SECONDS)
        return device != null && error == null
    }

    /** New reader recording each arrival; the image is closed at once (no copy) unless [keep]. */
    fun reader(name: String, physId: String?, w: Int, h: Int, fmt: Int, maxImages: Int = 6, usage: Long = -1,
               keep: ((android.media.Image) -> Unit)? = null): Stream {
        val r = if (usage >= 0) ImageReader.newInstance(w, h, fmt, maxImages, usage) else ImageReader.newInstance(w, h, fmt, maxImages)
        r.setOnImageAvailableListener({ rd ->
            val img = runCatching { rd.acquireNextImage() }.getOrNull() ?: return@setOnImageAvailableListener
            val t = now()
            val bytes = if (fmt == android.graphics.ImageFormat.JPEG) img.planes[0].buffer.remaining() else -1
            images.add(ImgRec(name, img.timestamp, t, bytes))
            keep?.invoke(img)
            img.close()
        }, handler)
        return Stream(name, physId, r)
    }

    fun outputs(streams: List<Stream>) = streams.map { s ->
        OutputConfiguration(s.reader.surface).apply { s.physId?.let { setPhysicalCameraId(it) } }
    }

    fun sessionConfig(streams: List<Stream>, cb: CameraCaptureSession.StateCallback) =
        SessionConfiguration(SessionConfiguration.SESSION_REGULAR, outputs(streams), exec, cb)

    /** isSessionConfigurationSupported: a query, not a configure. null when the HAL will not answer. */
    fun supported(streams: List<Stream>): Boolean? = runCatching {
        device!!.isSessionConfigurationSupported(sessionConfig(streams, object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(s: CameraCaptureSession) {}
            override fun onConfigureFailed(s: CameraCaptureSession) {}
        }))
    }.onFailure { Log.w(TAG, "isSessionConfigurationSupported threw: $it") }.getOrNull()

    /** Configures a session over [streams]; null on configure failure / timeout. */
    fun configure(streams: List<Stream>, timeoutS: Long = 10): CameraCaptureSession? {
        val l = CountDownLatch(1)
        var out: CameraCaptureSession? = null
        val cfg = sessionConfig(streams, object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(s: CameraCaptureSession) { out = s; l.countDown() }
            override fun onConfigureFailed(s: CameraCaptureSession) { error = "configure failed"; l.countDown() }
        })
        runCatching { device!!.createCaptureSession(cfg) }.onFailure { error = "createCaptureSession: $it"; l.countDown() }
        if (!l.await(timeoutS, TimeUnit.SECONDS)) error = "configure timeout"
        session = out
        return out
    }

    val resultCb = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(s: CameraCaptureSession, req: CaptureRequest, r: TotalCaptureResult) {
            val t = now()
            val phys = runCatching { r.physicalCameraTotalResults }.getOrNull()?.mapValues { (_, p) ->
                PhysRec(
                    p.get(CaptureResult.SENSOR_TIMESTAMP) ?: -1L,
                    p.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: -1L,
                    p.get(CaptureResult.SENSOR_FRAME_DURATION) ?: -1L,
                    p.get(CaptureResult.SENSOR_SENSITIVITY) ?: -1,
                    p.get(CaptureResult.LENS_FOCUS_DISTANCE) ?: Float.NaN,
                    p.get(CaptureResult.LENS_STATE) ?: -1,
                    p.get(CaptureResult.CONTROL_AF_STATE) ?: -1,
                )
            } ?: emptyMap()
            results.add(ResRec(
                r.frameNumber, req.tag, r.get(CaptureResult.SENSOR_TIMESTAMP) ?: -1L, t,
                r.get(CaptureResult.CONTROL_AF_STATE) ?: -1,
                r.get(CaptureResult.LENS_FOCUS_DISTANCE) ?: Float.NaN,
                r.get(CaptureResult.LENS_STATE) ?: -1,
                req.get(CaptureRequest.LENS_FOCUS_DISTANCE), phys,
            ))
        }
        override fun onCaptureFailed(s: CameraCaptureSession, req: CaptureRequest, f: android.hardware.camera2.CaptureFailure) {
            failures++
        }
    }

    fun clear() { images.clear(); results.clear(); failures = 0 }

    fun close() {
        runCatching { session?.close() }
        val l = CountDownLatch(1)
        val d = device
        if (d != null) {
            handler.post { runCatching { d.close() }; l.countDown() }
            l.await(5, TimeUnit.SECONDS)
        }
        device = null; session = null
        Thread.sleep(300)
        ht.quitSafely()
    }
}
