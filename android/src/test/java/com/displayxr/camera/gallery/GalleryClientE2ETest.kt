// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// The real client (GalleryClient, HttpURLConnection) against the mock gallery
// (tools/mock_gallery_server.py, started here on a free port): the whole
// create -> signed PUT -> complete flow, and each error the contract names.
// Needs python3 on the PATH; skipped (assumption) without it.

package com.displayxr.camera.gallery

import com.displayxr.camera.gallery.GalleryClient.Outcome
import com.displayxr.camera.gallery.GalleryProtocol.Kind
import com.displayxr.camera.gallery.GalleryProtocol.Phase
import com.displayxr.camera.gallery.GalleryProtocol.Why
import org.junit.AfterClass
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.BeforeClass
import org.junit.Test
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.TimeUnit

class GalleryClientE2ETest {
    companion object {
        private var proc: Process? = null
        private var origin = ""

        @BeforeClass @JvmStatic fun start() {
            val root = File(System.getProperty("dxrcam.repoRoot") ?: "..")
            val script = File(root, "tools/mock_gallery_server.py")
            assumeTrue("mock server script at $script", script.isFile)
            val p = try {
                ProcessBuilder("python3", script.path, "--port", "0").redirectErrorStream(true).start()
            } catch (_: Exception) {
                null
            }
            assumeTrue("python3 available", p != null)
            proc = p
            val line = p!!.inputStream.bufferedReader().readLine() ?: ""
            val m = Regex("listening on (http://\\S+)").find(line)
            assumeTrue("mock server started: $line", m != null)
            origin = m!!.groupValues[1]
            // Keep draining its log so it never blocks on a full pipe.
            Thread { try { p.inputStream.copyTo(java.io.OutputStream.nullOutputStream()) } catch (_: Exception) {} }
                .apply { isDaemon = true }.start()
        }

        @AfterClass @JvmStatic fun stop() {
            proc?.destroy()
            proc?.waitFor(5, TimeUnit.SECONDS)
        }
    }

    private fun mode(m: String) {
        val c = URL("$origin/__mock").openConnection() as HttpURLConnection
        c.requestMethod = "POST"
        c.doOutput = true
        c.outputStream.use { it.write("{\"mode\":\"$m\"}".toByteArray()) }
        assertEquals(200, c.responseCode)
        c.disconnect()
    }

    private fun state(): Map<String, Any?> {
        val c = URL("$origin/__state").openConnection() as HttpURLConnection
        @Suppress("UNCHECKED_CAST")
        return Json.parse(c.inputStream.bufferedReader().readText()) as Map<String, Any?>
    }

    @Before fun normal() = mode("normal")

    private val client get() = GalleryClient(origin, GalleryProtocol.clientHeader("v0.0.0-1-gabc"), allowLoopbackHttp = true)

    // A stand-in for the shareable copy: a JPEG with an XMP dxr:Version and no Calibration.
    private fun still(size: Int = 300_000, calibration: Boolean = false, ours: Boolean = true): File {
        val xmp = "http://ns.adobe.com/xap/1.0/\u0000<x:xmpmeta><rdf:Description " +
            (if (ours) "xmlns:dxr='http://ns.displayxr.org/stereo/1.0/' dxr:Version='1' dxr:BaselineMm='24.97'" else "") +
            (if (calibration) " dxr:Calibration='{}'" else "") + "/></x:xmpmeta>"
        val seg = xmp.toByteArray(Charsets.ISO_8859_1)
        val b = java.io.ByteArrayOutputStream()
        b.write(byteArrayOf(0xFF.toByte(), 0xD8.toByte(), 0xFF.toByte(), 0xE1.toByte(), ((seg.size + 2) shr 8).toByte(), (seg.size + 2).toByte()))
        b.write(seg)
        val rnd = java.util.Random(7)
        while (b.size() < size - 2) b.write(rnd.nextInt(255))
        b.write(byteArrayOf(0xFF.toByte(), 0xD9.toByte()))
        return File.createTempFile("dxr_post", ".jpg").apply { writeBytes(b.toByteArray()); deleteOnExit() }
    }

    @Test fun postsAStill() {
        val f = still()
        val phases = ArrayList<Pair<Phase, Int>>()
        val out = client.post(f, Kind.STILL, "DXR_20261125_101112.jpg", GalleryClient.Cancel()) { ph, p -> phases += ph to p }
        assertTrue("posted: $out", out is Outcome.Posted)
        val d = (out as Outcome.Posted).draft
        assertTrue(d.claimUrl.startsWith("$origin/upload?draft=${d.draftId}#claim="))
        @Suppress("UNCHECKED_CAST")
        val s = state()[d.draftId] as Map<String, Any?>
        assertEquals("ready", s["status"])
        assertEquals(f.length().toDouble(), s["received"])
        assertEquals(GalleryClient.sha256(f), s["sha256"])
        assertEquals("displayxr-camera/0.0.0-1-gabc (android)", s["client"])
        // Progress: the phases in order, upload percent monotonic up to 100.
        assertEquals(listOf(Phase.PREPARING, Phase.CREATING, Phase.UPLOADING, Phase.COMPLETING), phases.map { it.first }.distinct())
        val up = phases.filter { it.first == Phase.UPLOADING }.map { it.second }
        assertEquals(up.sorted(), up)
        assertEquals(100, up.last())
    }

    @Test fun rateLimitedCarriesRetryAfter() {
        mode("rate_limited")
        val out = client.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        val f = (out as Outcome.Failed).failure
        assertEquals(Why.RATE_LIMITED, f.why)
        assertEquals(120L, f.retryAfterS)
        assertEquals("The gallery is busy. Try again in 2 min.", GalleryProtocol.notice(f))
    }

    @Test fun disabledIsUnavailable() {
        mode("disabled")
        val out = client.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertEquals(Why.UNAVAILABLE, (out as Outcome.Failed).failure.why)
    }

    @Test fun serverRejectsWhatIsNotOurs() {
        val out = client.post(still(ours = false), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        val f = (out as Outcome.Failed).failure
        assertEquals(Why.NOT_ACCEPTED, f.why)
        assertEquals("not_ours", f.code)
    }

    @Test fun calibrationNeverPasses() {
        // The mock enforces FORMAT.md 1.6 the way the real gallery should: a file with dxr:Calibration is refused.
        val out = client.post(still(calibration = true), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        val f = (out as Outcome.Failed).failure
        assertEquals("invalid", f.code)
        assertEquals("calibration_present", f.reason)
    }

    @Test fun tooLargeAtTheServer() {
        // A client that skipped its own gate still gets a plain answer (the draft request says 40 MiB + 1).
        val big = File.createTempFile("dxr_big", ".jpg").apply { deleteOnExit() }
        java.io.RandomAccessFile(big, "rw").use { it.setLength(GalleryProtocol.STILL_MAX_BYTES + 1) }
        val out = client.post(big, Kind.STILL, "big.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertEquals(Why.TOO_LARGE, (out as Outcome.Failed).failure.why)
    }

    @Test fun cancelsMidUpload() {
        mode("slow_upload")
        val cancel = GalleryClient.Cancel()
        var sawUpload = false
        val out = client.post(still(size = 2_000_000), Kind.STILL, "a.jpg", cancel) { ph, p ->
            if (ph == Phase.UPLOADING && p >= 5 && !sawUpload) {
                sawUpload = true
                Thread { cancel.cancel() }.start()
            }
        }
        assertTrue(sawUpload)
        assertEquals(Why.CANCELLED, (out as Outcome.Failed).failure.why)
    }

    @Test fun portraitRefusalIsAPlainNotice() {
        mode("portrait_refused")
        val out = client.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        val f = (out as Outcome.Failed).failure
        assertEquals(Why.NOT_ACCEPTED, f.why)
        assertEquals("This photo's shape can't be posted yet.", GalleryProtocol.notice(f))
    }

    @Test fun notUploadedPutsAgainThenCompletes() {
        mode("drop_first_upload")
        val out = client.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertTrue("posted after one more PUT: $out", out is Outcome.Posted)
        @Suppress("UNCHECKED_CAST")
        val s = state()[(out as Outcome.Posted).draft.draftId] as Map<String, Any?>
        assertEquals("ready", s["status"])
        assertEquals(2.0, s["completes"])
    }

    @Test fun sendsTheUploadHeadersItIsGiven() {
        mode("upload_header")
        val logs = ArrayList<String>()
        val c = GalleryClient(origin, GalleryProtocol.clientHeader("v0.0.0-1-gabc"), allowLoopbackHttp = true, log = { logs += it })
        val out = c.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertTrue("posted with the apikey header: $out", out is Outcome.Posted)
        @Suppress("UNCHECKED_CAST")
        val s = state()[(out as Outcome.Posted).draft.draftId] as Map<String, Any?>
        assertEquals(true, s["apikeyChecked"])
        assertTrue(logs.any { it.contains("upload headers: apikey") })
        assertTrue("header values are never logged", logs.none { it.contains("mock-anon-") })
        // And the mock really refuses a PUT without it (so the test above means something).
        val bare = java.net.URL(out.draft.uploadUrl).openConnection() as HttpURLConnection
        bare.requestMethod = "PUT"
        bare.doOutput = true
        bare.setRequestProperty("Content-Type", "image/jpeg")
        bare.setRequestProperty("x-upsert", "false")
        bare.outputStream.use { it.write(ByteArray(1)) }
        assertEquals(401, bare.responseCode)
    }

    @Test fun cancelsWhileTheServerIsStillReceiving() {
        // The device case: a small still is all in the socket buffers at once (100 %), and the
        // server is still taking it in; a cancel then drops the connection while the client
        // waits for the answer. It must come back CANCELLED, promptly, not posted.
        mode("slow_upload")
        val cancel = GalleryClient.Cancel()
        val logs = java.util.Collections.synchronizedList(ArrayList<String>())
        val c = GalleryClient(origin, GalleryProtocol.clientHeader("v0.0.0-1-gabc"), allowLoopbackHttp = true, log = { logs += it })
        val t = Thread {
            while (logs.none { it.startsWith("gallery post: uploading") }) Thread.sleep(20)
            Thread.sleep(1500) // well inside the mock's 20 s trickle
            cancel.cancel()
        }.apply { start() }
        val t0 = System.nanoTime()
        val out = c.post(still(size = 300_000), Kind.STILL, "cancelled.jpg", cancel) { _, _ -> }
        val s = (System.nanoTime() - t0) / 1e9
        t.join()
        assertEquals(Why.CANCELLED, (out as Outcome.Failed).failure.why)
        assertTrue("cancelled promptly ($s s)", s < 10)
        // The server never got the whole body: that draft was not uploaded, let alone completed.
        val mine = state().values.map { it as Map<*, *> }.filter { it["fileName"] == "cancelled.jpg" }
        assertEquals(1, mine.size)
        assertEquals("created", mine[0]["status"])
    }

    @Test fun noServerIsNoNetwork() {
        val dead = GalleryClient("http://127.0.0.1:1", GalleryProtocol.clientHeader("v1.0.0"), allowLoopbackHttp = true)
        val out = dead.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertEquals(Why.NO_NETWORK, (out as Outcome.Failed).failure.why)
    }

    @Test fun refusesCleartextOutsideDebug() {
        val strict = GalleryClient(origin, GalleryProtocol.clientHeader("v1.0.0"), allowLoopbackHttp = false)
        val out = strict.post(still(), Kind.STILL, "a.jpg", GalleryClient.Cancel()) { _, _ -> }
        assertEquals("insecure_url", (out as Outcome.Failed).failure.code)
    }
}
