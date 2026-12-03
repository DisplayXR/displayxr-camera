// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// Thin NativeActivity wrapper for DXR Camera (viewfinder stage). Jobs:
//   1. The display rotation and the window's on-screen rect, pushed to native
//      (XR_DXR_android_surface_binding geometry; the frame orientation math),
//      and the screen orientation the open camera needs (the topology rule in
//      src/view_math.h: its stereo baseline horizontal on the screen), asked
//      for with the activity's own requested orientation, never a setting.
//   2. Touch: raw pointer events to native, where they go to the UI first
//      (src/touch.h); a tap on the picture converges there, a double tap goes
//      back to automatic convergence. No gesture logic here.
//   3. The CAMERA permission: the runtime only serves frames to an app that
//      holds it, even though the app never opens a camera.
//   4. In a debug build (-PdxrcamDebugHud=1) the readout's text is laid out here
//      and handed to native as an RGBA bitmap. The UI itself is camui, drawn natively.
//   5. Full screen, screen kept on.
//   6. Capture (stage 3): publishing finished files from app-private storage to
//      MediaStore (DCIM/DisplayXR) on a worker thread, the shutter's sound and
//      tap, and RECORD_AUDIO (asked on the first video start).
//   7. Review (stage 3): gallery items read and deleted through the
//      ContentResolver for native (openForRead / deleteUri), Open in Player
//      (ACTION_VIEW to the DisplayXR Media Player, hidden when it is not
//      installed), and the back key while Review is open.
//   8. Post to Gallery (stage 4): native's requests to gallery.GalleryPoster
//      (its own thread, process-wide), its progress back to native.
// The DisplayXR client library (androidx.startup) wakes the runtime; nothing
// to call from here.

package com.displayxr.camera

import android.Manifest
import android.app.AlertDialog
import android.app.NativeActivity
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Point
import android.graphics.RectF
import android.graphics.Typeface
import android.hardware.display.DisplayManager
import android.media.MediaActionSound
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.util.Log
import android.view.Choreographer
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import java.io.File

class MainActivity : NativeActivity() {

    companion object {
        private const val TAG = "displayxr_camera"
        private const val PREF_SCREEN_CLASS = "screen_class"
        private const val REQUEST_CAMERA = 7
        private const val REQUEST_AUDIO = 8
        private const val PREFS = "capture"
        private const val PREF_AUDIO_ASKED = "audio_asked"
        // The DisplayXR Media Player (displayxr-demo-mediaplayer, Android VK build).
        private const val PLAYER_PACKAGE = "com.displayxr.mediaplayer_vk_android"

        // The application context, for native's ContentResolver calls (Review).
        @Volatile private var appContext: Context? = null

        // Native (the Review loader thread): a readable fd of a gallery item, or -1.
        // The fd is detached: native owns and closes it.
        @JvmStatic
        fun openForRead(uri: String): Int = try {
            appContext?.contentResolver?.openFileDescriptor(android.net.Uri.parse(uri), "r")?.detachFd() ?: -1
        } catch (t: Throwable) {
            Log.w(TAG, "review: cannot open $uri", t)
            -1
        }

        // Native (Review, at start-up): the app's own captures in DCIM/DisplayXR,
        // newest first, one per line: "uri\tname\tmime\tdate_taken_ms". Only rows
        // this app owns (OWNER_PACKAGE_NAME) and that are complete (not pending).
        @JvmStatic
        fun listOwnCaptures(): String {
            val ctx = appContext ?: return ""
            val out = StringBuilder()
            val rows = ArrayList<Pair<Long, String>>()
            for (video in listOf(false, true)) {
                val collection = if (video) MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
                else MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
                val cols = arrayOf(
                    MediaStore.MediaColumns._ID, MediaStore.MediaColumns.DISPLAY_NAME, MediaStore.MediaColumns.MIME_TYPE,
                    MediaStore.MediaColumns.DATE_TAKEN, MediaStore.MediaColumns.DATE_ADDED,
                )
                val sel = "${MediaStore.MediaColumns.RELATIVE_PATH}=? AND ${MediaStore.MediaColumns.OWNER_PACKAGE_NAME}=?"
                val args = arrayOf(Environment.DIRECTORY_DCIM + "/DisplayXR/", ctx.packageName)
                try {
                    ctx.contentResolver.query(collection, cols, sel, args, null)?.use { c ->
                        while (c.moveToNext()) {
                            val id = c.getLong(0)
                            val taken = if (!c.isNull(3)) c.getLong(3) else c.getLong(4) * 1000
                            val uri = android.content.ContentUris.withAppendedId(collection, id)
                            rows.add(taken to "$uri\t${c.getString(1) ?: ""}\t${c.getString(2) ?: ""}\t$taken")
                        }
                    }
                } catch (t: Throwable) {
                    Log.w(TAG, "review: the gallery query failed", t)
                }
            }
            rows.sortByDescending { it.first }
            for (r in rows.take(1000)) out.append(r.second).append('\n')
            return out.toString()
        }

        // Native (Review): a gallery item's thumbnail, the LEFT eye about 256 wide, as
        // [w, h big-endian] + RGBA. MediaStore's own thumbnail (the primary image of a
        // still = the left eye; the side-by-side frame of a clip, of which the left half).
        @JvmStatic
        fun thumbnailFor(uri: String, video: Boolean): ByteArray? = try {
            val ctx = appContext!!
            var bmp = ctx.contentResolver.loadThumbnail(android.net.Uri.parse(uri), android.util.Size(512, 512), null)
            if (video && bmp.width >= 2) bmp = Bitmap.createBitmap(bmp, 0, 0, bmp.width / 2, bmp.height)
            val w = 256
            val h = maxOf(1, bmp.height * w / maxOf(1, bmp.width))
            val s = Bitmap.createScaledBitmap(bmp, w, h, true)
            val px = IntArray(w * h)
            s.getPixels(px, 0, w, 0, 0, w, h)
            val out = ByteArray(8 + w * h * 4)
            for (k in 0 until 4) {
                out[k] = (w ushr (24 - 8 * k)).toByte()
                out[4 + k] = (h ushr (24 - 8 * k)).toByte()
            }
            for (i in px.indices) {
                val p = px[i]
                out[8 + i * 4] = (p shr 16 and 0xff).toByte()
                out[8 + i * 4 + 1] = (p shr 8 and 0xff).toByte()
                out[8 + i * 4 + 2] = (p and 0xff).toByte()
                out[8 + i * 4 + 3] = 0xff.toByte()
            }
            out
        } catch (t: Throwable) {
            Log.w(TAG, "review: no thumbnail for $uri", t)
            null
        }

        // Native (Review's delete): remove a gallery item this app published (an
        // app may delete its own MediaStore rows without asking).
        @JvmStatic
        fun deleteUri(uri: String): Boolean = try {
            (appContext?.contentResolver?.delete(android.net.Uri.parse(uri), null, null) ?: 0) > 0
        } catch (t: Throwable) {
            Log.w(TAG, "review: cannot delete $uri", t)
            false
        }

        init {
            System.loadLibrary("displayxr_camera")
        }

        // ---- capture publishing (review #2): process-wide, independent of the activity ----
        @JvmStatic private external fun nativeTakePublishRequest(): String?
        @JvmStatic private external fun nativeOnPublished(path: String, name: String, uri: String, ok: Boolean)
        @JvmStatic private external fun nativeNameVariant(name: String, n: Int): String
        @JvmStatic private external fun nativeCopyFastStart(src: String, dstFd: Int): Boolean
        // ---- Post to Gallery (gallery/GalleryPoster.kt) ----
        @JvmStatic private external fun nativeStripForUpload(srcFd: Int, dstPath: String): String
        @JvmStatic private external fun nativeOnPostState(active: Boolean, label: String, notice: String)

        private val posterNative = object : com.displayxr.camera.gallery.GalleryPoster.Native {
            override fun state(active: Boolean, label: String, notice: String) = nativeOnPostState(active, label, notice)
            override fun strip(fd: Int, dst: String): String = nativeStripForUpload(fd, dst)
        }

        @Volatile private var publisherStarted = false

        // One thread for the process: finished files go to MediaStore whether the
        // activity is resumed, paused or gone (it polls the native queue; the
        // start-up sweep also feeds it).
        fun startPublisher(context: Context) {
            if (publisherStarted) return
            publisherStarted = true
            val app = context.applicationContext
            Thread({
                while (true) {
                    val req = try { nativeTakePublishRequest() } catch (_: Throwable) { null }
                    if (req == null) {
                        Thread.sleep(200)
                        continue
                    }
                    publish(app, req)
                }
            }, "dxrcam-publisher").apply { isDaemon = true }.start()
        }

        // Is `name` taken in `dir`, pending rows included (review 2 #9): an earlier
        // publish cut short leaves an IS_PENDING row the provider still counts, and a
        // query that misses it lets the insert be renamed "... (1)", breaking "_sbs.mp4".
        private fun nameTaken(
            resolver: android.content.ContentResolver, collection: android.net.Uri, dir: String, name: String,
        ): Boolean {
            val sel = "${MediaStore.MediaColumns.RELATIVE_PATH}=? AND ${MediaStore.MediaColumns.DISPLAY_NAME}=?"
            val args = arrayOf(dir, name)
            val cols = arrayOf(MediaStore.MediaColumns._ID)
            val c = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val q = Bundle().apply {
                    putString(android.content.ContentResolver.QUERY_ARG_SQL_SELECTION, sel)
                    putStringArray(android.content.ContentResolver.QUERY_ARG_SQL_SELECTION_ARGS, args)
                    putInt(MediaStore.QUERY_ARG_MATCH_PENDING, MediaStore.MATCH_INCLUDE)
                }
                resolver.query(collection, cols, q, null)
            } else {
                @Suppress("DEPRECATION")
                resolver.query(MediaStore.setIncludePending(collection), cols, sel, args, null)
            }
            return c?.use { it.count > 0 } ?: false
        }

        // "path\nname\nmime\nvideo\ndate_ms" from native. The file is complete and
        // finalised in app-private storage; it reaches the gallery only whole
        // (IS_PENDING until the copy is done), under a name not taken there (the
        // provider would otherwise rename it "... (1)", breaking "_sbs.mp4",
        // review #16), then the private copy goes.
        private fun publish(context: Context, req: String) {
            val p = req.split('\n')
            if (p.size < 5) return
            val path = p[0]
            val name0 = p[1]
            val mime = p[2]
            val video = p[3] == "1"
            val date = p[4].toLongOrNull() ?: System.currentTimeMillis()
            val resolver = context.contentResolver
            var uri: android.net.Uri? = null
            var ok = false
            var name = name0
            try {
                val collection = if (video) MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
                else MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
                val dir = Environment.DIRECTORY_DCIM + "/DisplayXR/"
                for (n in 0 until 1000) {
                    name = if (n == 0) name0 else nativeNameVariant(name0, n)
                    val taken = nameTaken(resolver, collection, dir, name)
                    if (!taken) break
                }
                val values = ContentValues().apply {
                    put(MediaStore.MediaColumns.DISPLAY_NAME, name)
                    put(MediaStore.MediaColumns.MIME_TYPE, mime)
                    put(MediaStore.MediaColumns.RELATIVE_PATH, dir)
                    put(MediaStore.MediaColumns.DATE_TAKEN, date)
                    put(MediaStore.MediaColumns.IS_PENDING, 1)
                }
                uri = resolver.insert(collection, values) ?: throw java.io.IOException("MediaStore insert refused")
                // A clip goes into the gallery fast start (moov first, FORMAT.md 3.2); the
                // private original stays as MediaMuxer wrote it. Any failure: the destination
                // is emptied and the plain byte copy below makes it whole.
                var copied = false
                if (video && name.endsWith("_sbs.mp4")) {
                    copied = try {
                        resolver.openFileDescriptor(uri, "rw")!!.use { pfd -> nativeCopyFastStart(path, pfd.fd) }
                    } catch (t: Throwable) {
                        Log.w(TAG, "fast-start copy of $name failed; a plain copy instead", t)
                        false
                    }
                }
                if (!copied) {
                    resolver.openOutputStream(uri, "wt")!!.use { out ->
                        File(path).inputStream().use { it.copyTo(out, 1 shl 20) }
                    }
                }
                values.clear()
                values.put(MediaStore.MediaColumns.IS_PENDING, 0)
                resolver.update(uri, values, null, null)
                ok = true
                File(path).delete()
                File("$path.xmp").delete() // a clip's sidecar, if still there
            } catch (t: Throwable) {
                Log.w(TAG, "publish $name failed; it stays in app storage (the start-up sweep retries)", t)
                try { uri?.let { resolver.delete(it, null, null) } } catch (_: Throwable) {}
                uri = null
            }
            try { nativeOnPublished(path, name, uri?.toString() ?: "", ok) } catch (_: Throwable) {}
        }
    }

    // ---- native (android/src/main/cpp/main.cpp) ----
    private external fun nativeSetRotation(rotation: Int, naturalPortrait: Boolean)
    private external fun nativeRequiredScreenClass(): Int
    private external fun nativeSetWindowRect(x: Int, y: Int, w: Int, h: Int, panelW: Int, panelH: Int, displayId: Int)
    private external fun nativeTouch(action: Int, pointerId: Int, x: Float, y: Float, timeNs: Long)
    private external fun nativeSetCameraPermission(granted: Boolean, permanentlyDenied: Boolean)
    private external fun nativeSetFacing(front: Boolean)
    private external fun nativeHudText(): String?
    private external fun nativeSetHudBitmap(rgba: ByteArray, w: Int, h: Int)
    private external fun nativeRuntimeUnavailable(): Boolean
    private external fun nativeXrReady(): Boolean
    private external fun nativeResetInput()
    private external fun nativeTakePermissionRequest(): Boolean
    private external fun nativeTakeSettingsRequest(): Boolean
    private external fun nativeSetDeviceInfo(make: String, model: String, version: String)
    private external fun nativeSetDebuggable(debuggable: Boolean)
    private external fun nativeTakeFeedback(): Int
    private external fun nativeTakeAudioPermissionRequest(): Boolean
    private external fun nativeSetAudioPermission(granted: Boolean, decided: Boolean)
    private external fun nativeReviewOpen(): Boolean
    private external fun nativeReviewBack()
    private external fun nativeTakePlayerRequest(): String?
    private external fun nativeSetPlayerAvailable(stills: Boolean, clips: Boolean)
    private external fun nativeTakePostRequest(): String?

    private val locationOnScreen = IntArray(2)
    private var lastRect = intArrayOf(Int.MIN_VALUE, Int.MIN_VALUE, -1, -1, -1, -1, -1)
    private var pollRunning = false
    private var lastHud: String? = null
    private var lastHudMs = 0L

    private val frameCallback = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!pollRunning) return
            sampleWindowRect()
            applyScreenClass()
            try {
                if (nativeTakePermissionRequest()) requestCameraPermission()
                if (nativeTakeSettingsRequest()) openAppSettings()
                if (nativeTakeAudioPermissionRequest()) requestAudioPermission()
                val fb = nativeTakeFeedback()
                if (fb != 0) shutterFeedback(fb)
                nativeTakePlayerRequest()?.let { openInPlayer(it) }
                nativeTakePostRequest()?.let { postRequest(it) }
            } catch (_: Throwable) {
            }
            val now = frameTimeNanos / 1_000_000
            if (now - lastHudMs >= 250) {
                lastHudMs = now
                updateHud()
            }
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    // The window's live on-screen rect (a pure move is reported to nobody else).
    private fun sampleWindowRect() {
        val view = window?.decorView ?: return
        val w = view.width
        val h = view.height
        if (w <= 0 || h <= 0) return
        view.getLocationOnScreen(locationOnScreen)
        val display = view.display ?: return
        val real = Point()
        @Suppress("DEPRECATION")
        display.getRealSize(real)
        val next = intArrayOf(locationOnScreen[0], locationOnScreen[1], w, h, real.x, real.y, display.displayId)
        if (next.contentEquals(lastRect)) return
        lastRect = next
        try {
            nativeSetWindowRect(next[0], next[1], next[2], next[3], next[4], next[5], next[6])
        } catch (_: Throwable) {
        }
    }

    // ---- HUD: text laid out with the platform font, drawn natively at zero disparity ----
    private val hudPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        typeface = Typeface.MONOSPACE
        textSize = 26f
    }
    private val hudBg = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(150, 0, 0, 0) }

    private fun updateHud() {
        val text = try { nativeHudText() } catch (_: Throwable) { null } ?: return
        if (text == lastHud) return
        lastHud = text
        val lines = text.split('\n')
        val lineH = (hudPaint.fontSpacing).toInt()
        val w = minOf(1024, lines.maxOf { hudPaint.measureText(it) }.toInt() + 28) // native HUD texture is 1024 wide
        val h = lineH * lines.size + 20
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        val c = Canvas(bmp)
        c.drawRoundRect(RectF(0f, 0f, w.toFloat(), h.toFloat()), 14f, 14f, hudBg)
        var y = 10f - hudPaint.ascent()
        for (line in lines) {
            c.drawText(line, 14f, y, hudPaint)
            y += lineH
        }
        val px = IntArray(w * h)
        bmp.getPixels(px, 0, w, 0, 0, w, h)
        bmp.recycle()
        val rgba = ByteArray(w * h * 4)
        for (i in px.indices) {
            val p = px[i]
            rgba[i * 4] = (p shr 16 and 0xff).toByte()
            rgba[i * 4 + 1] = (p shr 8 and 0xff).toByte()
            rgba[i * 4 + 2] = (p and 0xff).toByte()
            rgba[i * 4 + 3] = (p ushr 24).toByte()
        }
        try {
            nativeSetHudBitmap(rgba, w, h)
        } catch (_: Throwable) {
        }
    }

    // ---- touch: surface pixels + the event's uptime (CLOCK_MONOTONIC), queued natively ----
    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        val t = event.eventTime * 1_000_000L
        try {
            when (val a = event.actionMasked) {
                MotionEvent.ACTION_MOVE -> for (i in 0 until event.pointerCount) {
                    nativeTouch(a, event.getPointerId(i), event.getX(i), event.getY(i), t)
                }
                else -> {
                    val i = event.actionIndex
                    nativeTouch(a, event.getPointerId(i), event.getX(i), event.getY(i), t)
                }
            }
        } catch (_: Throwable) {
            // native lib not bound yet
        }
        return super.dispatchTouchEvent(event)
    }

    // ---- rotation ----
    private val displayListener = object : DisplayManager.DisplayListener {
        override fun onDisplayChanged(displayId: Int) = pushRotation()
        override fun onDisplayAdded(displayId: Int) {}
        override fun onDisplayRemoved(displayId: Int) {}
    }

    // The display this activity is on (not the default display: freeform / external).
    private fun activityDisplay(): android.view.Display? =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) display
        else @Suppress("DEPRECATION") windowManager.defaultDisplay

    private fun pushRotation() {
        val display = activityDisplay() ?: return
        val rotation = display.rotation
        val real = Point()
        @Suppress("DEPRECATION")
        display.getRealSize(real)
        // Natural orientation: the panel's shape at rotation 0.
        val swapped = rotation == 1 || rotation == 3
        val naturalPortrait = if (swapped) real.x > real.y else real.y > real.x
        try {
            nativeSetRotation(rotation, naturalPortrait)
        } catch (_: Throwable) {
        }
    }

    // ---- screen orientation: the class the open camera needs ----
    // 0 landscape, 1 portrait (native ScreenClass). Remembered, so the next
    // launch opens in the class the camera needed last time (no turn at start).
    private var requestedClass = -1

    private fun requestClass(cls: Int, why: String) {
        if (cls != 0 && cls != 1 || cls == requestedClass) return
        requestedClass = cls
        requestedOrientation = if (cls == 1) ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
                               else ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        Log.w(TAG, "screen orientation: ${if (cls == 1) "portrait" else "landscape"} ($why)")
        try {
            getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putInt(PREF_SCREEN_CLASS, cls).apply()
        } catch (_: Throwable) {}
    }

    private fun applyScreenClass() {
        val cls = try { nativeRequiredScreenClass() } catch (_: Throwable) { -1 }
        if (cls >= 0) requestClass(cls, "the camera's stereo baseline is horizontal in it")
    }

    // ---- permission ----
    // "Don't ask again": Android then refuses without asking; only the app's
    // settings page can grant it, which is what the camera card offers.
    private var permanentlyDenied = false

    private fun hasCamera() = checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED

    private fun pushPermission() {
        val granted = hasCamera()
        if (granted) permanentlyDenied = false
        try {
            nativeSetCameraPermission(granted, permanentlyDenied)
        } catch (_: Throwable) {
        }
    }

    private fun requestCameraPermission() {
        if (hasCamera()) {
            pushPermission()
            return
        }
        if (permanentlyDenied) openAppSettings() else requestPermissions(arrayOf(Manifest.permission.CAMERA), REQUEST_CAMERA)
    }

    private fun openAppSettings() {
        try {
            startActivity(
                Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS)
                    .setData(android.net.Uri.fromParts("package", packageName, null)),
            )
        } catch (t: Throwable) {
            Log.w(TAG, "cannot open the app's settings page", t)
        }
    }

    private fun checkCameraPermission() {
        pushPermission()
        if (!hasCamera()) requestCameraPermission()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == REQUEST_AUDIO) {
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(PREF_AUDIO_ASKED, true).apply()
            Log.w(TAG, "RECORD_AUDIO ${if (hasAudio()) "granted" else "refused: clips are recorded without sound"}")
            pushAudioPermission()
            return
        }
        if (requestCode == REQUEST_CAMERA) {
            val granted = grantResults.isNotEmpty() && grantResults[0] == PackageManager.PERMISSION_GRANTED
            // Refused, and Android will not show the rationale again: denied for good.
            permanentlyDenied = !granted && !shouldShowRequestPermissionRationale(Manifest.permission.CAMERA)
            Log.w(TAG, "CAMERA permission ${if (granted) "granted" else if (permanentlyDenied) "denied for good" else "refused"}")
            pushPermission()
        }
    }

    // ---- capture: feedback, microphone (publishing: the companion's thread) ----
    private val sound = MediaActionSound()

    // 1 still taken, 2 recording started, 3 recording stopped, 4 nothing saved.
    private fun shutterFeedback(kind: Int) {
        val view = window?.decorView ?: return
        when (kind) {
            1 -> sound.play(MediaActionSound.SHUTTER_CLICK)
            2 -> sound.play(MediaActionSound.START_VIDEO_RECORDING)
            3 -> sound.play(MediaActionSound.STOP_VIDEO_RECORDING)
        }
        view.performHapticFeedback(
            if (kind == 4) HapticFeedbackConstants.LONG_PRESS else HapticFeedbackConstants.VIRTUAL_KEY,
        )
    }

    private fun hasAudio() = checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED

    private fun pushAudioPermission() {
        val granted = hasAudio()
        val asked = getSharedPreferences(PREFS, MODE_PRIVATE).getBoolean(PREF_AUDIO_ASKED, false)
        try { nativeSetAudioPermission(granted, granted || asked) } catch (_: Throwable) {}
    }

    // Asked once, on the first video start; a refusal records silent clips.
    private fun requestAudioPermission() {
        if (hasAudio()) {
            pushAudioPermission()
            return
        }
        requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), REQUEST_AUDIO)
    }

    // ---- Review: the player hand-off and the back key ----

    // "uri\nmime": the published capture, read-only, to the DisplayXR Media Player.
    private fun openInPlayer(req: String) {
        val p = req.split('\n')
        if (p.size < 2) return
        val intent = Intent(Intent.ACTION_VIEW)
            .setDataAndType(android.net.Uri.parse(p[0]), p[1])
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            .setPackage(PLAYER_PACKAGE)
        try {
            startActivity(intent)
        } catch (t: Throwable) {
            Log.w(TAG, "review: the player does not open ${p[0]}", t)
            pushPlayerAvailable()
        }
    }

    // Does the player take stills / clips? Asked on every resume (it may have been
    // installed or removed meanwhile); "Open in Player" is hidden when not.
    private fun pushPlayerAvailable() {
        fun takes(mime: String): Boolean {
            val probe = Intent(Intent.ACTION_VIEW)
                .setDataAndType(android.net.Uri.parse("content://media/external/file/1"), mime)
                .setPackage(PLAYER_PACKAGE)
            return try { packageManager.resolveActivity(probe, 0) != null } catch (_: Throwable) { false }
        }
        try { nativeSetPlayerAvailable(takes("image/jpeg"), takes("video/mp4")) } catch (_: Throwable) {}
    }

    // "post\nuri\nname\nmime" or "cancel", from Review's Post to Gallery button.
    private fun postRequest(req: String) {
        val p = req.split('\n')
        when {
            p[0] == "cancel" -> com.displayxr.camera.gallery.GalleryPoster.cancel()
            p[0] == "post" && p.size >= 4 -> com.displayxr.camera.gallery.GalleryPoster.start(p[1], p[2], p[3])
        }
    }

    override fun dispatchKeyEvent(event: android.view.KeyEvent): Boolean {
        if (event.keyCode == android.view.KeyEvent.KEYCODE_BACK) {
            val review = try { nativeReviewOpen() } catch (_: Throwable) { false }
            if (review) {
                if (event.action == android.view.KeyEvent.ACTION_UP) {
                    try { nativeReviewBack() } catch (_: Throwable) {}
                }
                return true // Review closes; the activity stays
            }
        }
        return super.dispatchKeyEvent(event)
    }

    // ---- runtime missing ----
    private fun watchForRuntimeUnavailable() {
        val handler = Handler(Looper.getMainLooper())
        handler.postDelayed(object : Runnable {
            var tries = 0
            override fun run() {
                if (isFinishing) return
                val unavailable = try { nativeRuntimeUnavailable() } catch (_: Throwable) { false }
                if (unavailable) {
                    AlertDialog.Builder(this@MainActivity)
                        .setTitle("DisplayXR not running")
                        .setMessage("Couldn't reach the DisplayXR runtime. Open the DisplayXR app once, then reopen this app.")
                        .setCancelable(false)
                        .setPositiveButton("Close") { _, _ -> finish() }
                        .show()
                    return
                }
                val ready = try { nativeXrReady() } catch (_: Throwable) { false }
                if (!ready && tries++ < 15) handler.postDelayed(this, 1000)
            }
        }, 2000)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            @Suppress("DEPRECATION")
            window.setDecorFitsSystemWindows(false)
        }
        // Debug: `adb shell am start -n com.displayxr.camera/.MainActivity --es facing front`.
        intent?.getStringExtra("facing")?.let { f ->
            try { nativeSetFacing(f == "front") } catch (_: Throwable) {}
        }
        try {
            val version = packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
            nativeSetDeviceInfo(Build.MANUFACTURER ?: "", Build.MODEL ?: "", version)
            // The capture debug trigger (tools/device_capture_check.sh) works in debuggable builds only.
            nativeSetDebuggable((applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0)
        } catch (_: Throwable) {}
        sound.load(MediaActionSound.SHUTTER_CLICK)
        sound.load(MediaActionSound.START_VIDEO_RECORDING)
        sound.load(MediaActionSound.STOP_VIDEO_RECORDING)
        pushAudioPermission()
        appContext = applicationContext
        startPublisher(this)
        com.displayxr.camera.gallery.GalleryPoster.init(this, posterNative)
        // Before the first frame: the class the camera needed last time. On the
        // first launch nothing is remembered: ask for nothing (the screen stays
        // as the device is held) until the runtime lists its cameras, which is
        // before a camera opens (and before any consent dialog).
        val lastClass = try { getSharedPreferences(PREFS, Context.MODE_PRIVATE).getInt(PREF_SCREEN_CLASS, -1) } catch (_: Throwable) { -1 }
        if (lastClass >= 0) requestClass(lastClass, "start: last used")
        else Log.w(TAG, "screen orientation: none remembered; waiting for the runtime's cameras")
        pushRotation()
        (getSystemService(Context.DISPLAY_SERVICE) as DisplayManager).registerDisplayListener(displayListener, null)
        checkCameraPermission()
        watchForRuntimeUnavailable()
    }

    // Debug: `am start -n com.displayxr.camera/.MainActivity --ez debug_finish true` finishes
    // the activity while the process stays (the next start is a new run in the same process).
    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (intent.getBooleanExtra("debug_finish", false)) {
            Log.w(TAG, "debug_finish: finishing the activity (the process stays)")
            finish()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus) try { nativeResetInput() } catch (_: Throwable) {}
        if (hasFocus && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        }
    }

    override fun onConfigurationChanged(newConfig: android.content.res.Configuration) {
        super.onConfigurationChanged(newConfig)
        pushRotation()
    }

    override fun onResume() {
        super.onResume()
        pushRotation()
        pushPermission() // it may have changed in the settings while we were away
        pushAudioPermission()
        pushPlayerAvailable()
        com.displayxr.camera.gallery.GalleryPoster.resumed(this) // a claim page held while away opens now
        if (!pollRunning) {
            lastRect = intArrayOf(Int.MIN_VALUE, Int.MIN_VALUE, -1, -1, -1, -1, -1)
            lastHud = null
            pollRunning = true
            Choreographer.getInstance().postFrameCallback(frameCallback)
        }
    }

    override fun onPause() {
        try { nativeResetInput() } catch (_: Throwable) {}
        pollRunning = false
        com.displayxr.camera.gallery.GalleryPoster.paused()
        Choreographer.getInstance().removeFrameCallback(frameCallback)
        super.onPause()
    }

    override fun onDestroy() {
        try {
            (getSystemService(Context.DISPLAY_SERVICE) as DisplayManager).unregisterDisplayListener(displayListener)
        } catch (_: Throwable) {
        }
        super.onDestroy()
    }
}
