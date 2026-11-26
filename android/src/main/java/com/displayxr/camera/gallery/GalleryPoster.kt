// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// Post to Gallery on the device (docs/DESIGN.md "Gallery post"): one post at a time on
// its own thread, process-wide, so it keeps going when Review closes or the
// activity goes away; it dies with the process (nothing persists: the stripped
// copy in the cache is swept at the next start, and the gallery deletes an
// unclaimed draft after 24 h).
//
//   1. read the published still (MediaStore) and write the shareable copy without
//      dxr:Calibration (native: dxrmedia::strip_calibration, FORMAT.md 1.6);
//   2. GalleryClient: create the draft, PUT the bytes, complete;
//   3. open the claim URL in the DisplayXR Browser when installed, else the
//      default browser; if the app is not in front by then, when it next is.
//
// Progress and the outcome go to native (Review's button and notice) through
// [Native]. Never logs the claim URL or a token.

package com.displayxr.camera.gallery

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.util.Log
import com.displayxr.camera.BuildConfig
import com.displayxr.camera.gallery.GalleryProtocol.Failure
import com.displayxr.camera.gallery.GalleryProtocol.Gate
import com.displayxr.camera.gallery.GalleryProtocol.Why
import java.io.File
import java.lang.ref.WeakReference

object GalleryPoster {
    private const val TAG = "displayxr_camera"

    /**
     * The DisplayXR Browser (Android) is a Chromium build whose package name is the
     * unbranded `org.chromium.chrome`, which any Chromium build may use. It is told
     * apart by the manifest meta-data its build stamps (`com.displayxr.BROWSER_VERSION`,
     * displayxr-browser-pvt patch 0196 / docs/release-and-distribution.md), not by
     * its package name.
     */
    const val DXR_BROWSER_META = "com.displayxr.BROWSER_VERSION"

    /** debug builds only: `adb shell setprop debug.dxrcam.gallery_origin http://localhost:3000`. */
    const val ORIGIN_PROP = "debug.dxrcam.gallery_origin"

    /** What native gets: the busy button's label while active, the notice at the end. */
    interface Native {
        fun state(active: Boolean, label: String, notice: String)
        /** Write the shareable copy of the still open at [fd] to [dst]: "" on success, else why. */
        fun strip(fd: Int, dst: String): String
    }

    private lateinit var app: Context
    private var native: Native? = null
    private val main = Handler(Looper.getMainLooper())
    @Volatile private var running: GalleryClient.Cancel? = null
    @Volatile private var activity: WeakReference<Activity>? = null
    @Volatile private var resumed = false
    private var heldClaim: Pair<String, Long>? = null // main thread: (claim URL, held until)

    fun init(context: Context, n: Native) {
        app = context.applicationContext
        native = n
        if (running == null) {
            // A post cut short by the process dying left its copy behind.
            postDir().listFiles()?.forEach { it.delete() }
        }
    }

    private fun postDir() = File(app.cacheDir, "post").apply { mkdirs() }

    /** The gallery origin: the build's, or (debug) the run-time override. */
    fun origin(): String {
        val debug = BuildConfig.DEBUG
        if (debug) {
            val o = GalleryProtocol.normalizeOrigin(getprop(ORIGIN_PROP), allowLoopbackHttp = true)
            if (o != null) return o
        }
        return GalleryProtocol.normalizeOrigin(BuildConfig.GALLERY_ORIGIN, allowLoopbackHttp = false)
            ?: GalleryProtocol.DEFAULT_ORIGIN
    }

    private fun getprop(name: String): String? = try {
        val p = ProcessBuilder("/system/bin/getprop", name).redirectErrorStream(true).start()
        p.inputStream.bufferedReader().readText().trim().ifEmpty { null }.also { p.waitFor() }
    } catch (_: Throwable) {
        null
    }

    // ---- the activity: where the claim page opens from ----
    fun resumed(a: Activity) {
        activity = WeakReference(a)
        resumed = true
        heldClaim?.let { (url, until) ->
            heldClaim = null
            if (System.currentTimeMillis() < until) openClaim(url)
        }
    }

    fun paused() {
        resumed = false
    }

    // ---- native's requests (polled by the activity) ----
    fun start(uri: String, name: String, mime: String) {
        if (running != null) return // one at a time (Review says so before asking)
        val cancel = GalleryClient.Cancel()
        running = cancel
        Thread({ run(uri, name, mime, cancel) }, "dxrcam-gallery-post").apply { isDaemon = true }.start()
    }

    fun cancel() {
        running?.cancel()
    }

    private fun report(active: Boolean, label: String, notice: String) {
        try { native?.state(active, label, notice) } catch (_: Throwable) {}
    }

    private fun finish(notice: String) {
        running = null
        report(false, "", notice)
    }

    private fun run(uri: String, name: String, mime: String, cancel: GalleryClient.Cancel) {
        val t0 = System.currentTimeMillis()
        report(true, GalleryProtocol.label(GalleryProtocol.Phase.PREPARING, 0), "")
        val copy = File(postDir(), GalleryProtocol.safeFileName(name).replace(' ', '_'))
        try {
            // 1. Gate on what the gallery item is, then the shareable copy.
            val pfd = app.contentResolver.openFileDescriptor(Uri.parse(uri), "r")
                ?: return finish(GalleryProtocol.notice(Failure(Why.CANNOT_PREPARE)))
            pfd.use {
                when (val g = GalleryProtocol.gate(mime, it.statSize)) {
                    is Gate.Ok -> {}
                    is Gate.VideoComing -> return finish(GalleryProtocol.notice(Failure(Why.VIDEO_COMING)))
                    is Gate.TooLarge -> return finish(GalleryProtocol.notice(Failure(Why.TOO_LARGE)))
                    is Gate.Unsupported -> return finish(GalleryProtocol.notice(Failure(Why.CANNOT_PREPARE)))
                }
                val err = native?.strip(it.fd, copy.path) ?: "no native"
                if (err.isNotEmpty()) {
                    Log.w(TAG, "gallery post: $name: no shareable copy ($err)")
                    return finish(GalleryProtocol.notice(Failure(Why.CANNOT_PREPARE)))
                }
            }
            if (cancel.cancelled) return finish(GalleryProtocol.notice(Failure(Why.CANCELLED)))
            val kind = when (val g = GalleryProtocol.gate(mime, copy.length())) {
                is Gate.Ok -> g.kind
                else -> return finish(GalleryProtocol.notice(Failure(Why.TOO_LARGE)))
            }

            // 2. The protocol.
            val origin = origin()
            val client = GalleryClient(
                origin, GalleryProtocol.clientHeader(BuildConfig.VERSION_NAME), allowLoopbackHttp = BuildConfig.DEBUG,
                log = { Log.w(TAG, it) },
            )
            Log.w(TAG, "gallery post: $name (${copy.length()} B, calibration stripped) to $origin")
            var last = ""
            val out = client.post(copy, kind, name, cancel) { phase, pct ->
                val l = GalleryProtocol.label(phase, pct)
                if (l != last) {
                    last = l
                    report(true, l, "")
                }
            }
            when (out) {
                is GalleryClient.Outcome.Posted -> {
                    Log.w(TAG, "gallery post: $name posted in ${System.currentTimeMillis() - t0} ms")
                    val url = out.draft.claimUrl
                    val now = resumed
                    main.post {
                        if (resumed) openClaim(url) else heldClaim = url to (System.currentTimeMillis() + 23L * 3600_000)
                    }
                    finish(if (now) GalleryProtocol.DONE_NOTICE else GalleryProtocol.DONE_LATER_NOTICE)
                }
                is GalleryClient.Outcome.Failed -> finish(GalleryProtocol.notice(out.failure))
            }
        } catch (t: Throwable) {
            Log.w(TAG, "gallery post: $name failed: ${t.javaClass.simpleName}")
            finish(GalleryProtocol.notice(Failure(if (cancel.cancelled) Why.CANCELLED else Why.CANNOT_PREPARE)))
        } finally {
            copy.delete()
        }
    }

    // ---- the browser ----

    /** The installed DisplayXR Browser's package, or null. */
    fun displayXrBrowser(pm: PackageManager, probe: Intent): String? {
        val candidates = try { pm.queryIntentActivities(probe, PackageManager.MATCH_ALL) } catch (_: Throwable) { emptyList() }
        for (ri in candidates) {
            val pkg = ri.activityInfo?.packageName ?: continue
            val meta = try { pm.getApplicationInfo(pkg, PackageManager.GET_META_DATA).metaData } catch (_: Throwable) { null }
            if (meta?.containsKey(DXR_BROWSER_META) == true) return pkg
        }
        return null
    }

    private fun openClaim(url: String) {
        val a = activity?.get()
        val ctx: Context = a ?: app
        val intent = Intent(Intent.ACTION_VIEW, Uri.parse(url)).addCategory(Intent.CATEGORY_BROWSABLE)
        if (a == null) intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        val dxr = displayXrBrowser(ctx.packageManager, Intent(intent).setData(Uri.parse(GalleryProtocol.redact(url))))
        if (dxr != null) intent.setPackage(dxr)
        try {
            // Which app takes it (for the log: the default browser, or the chooser's "android").
            val who = dxr ?: try { intent.resolveActivity(ctx.packageManager)?.packageName } catch (_: Throwable) { null }
            ctx.startActivity(intent)
            Log.w(TAG, "gallery post: claim page opened in ${if (dxr != null) "the DisplayXR Browser" else "the default browser"} (package ${who ?: "?"})")
        } catch (t: Throwable) {
            if (dxr != null) {
                try {
                    ctx.startActivity(intent.setPackage(null))
                    Log.w(TAG, "gallery post: claim page opened in the default browser (the DisplayXR Browser refused)")
                    return
                } catch (_: Throwable) {}
            }
            Log.w(TAG, "gallery post: no browser opens the claim page")
            report(false, "", "No browser to finish the post. Install one and try again.")
        }
    }
}
