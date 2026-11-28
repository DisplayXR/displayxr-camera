// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// The pure client logic: kind gating and size limits, request building, response
// and error parsing, Retry-After, notices, origins. JVM (./gradlew :android:testDebugUnitTest).

package com.displayxr.camera.gallery

import com.displayxr.camera.gallery.GalleryProtocol.Gate
import com.displayxr.camera.gallery.GalleryProtocol.Kind
import com.displayxr.camera.gallery.GalleryProtocol.Parsed
import com.displayxr.camera.gallery.GalleryProtocol.Step
import com.displayxr.camera.gallery.GalleryProtocol.Why
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class GalleryProtocolTest {
    private val origin = "https://displayxr-gallery.vercel.app"
    private val sha = "a".repeat(64)

    @Test fun gatesKindsAndLimits() {
        assertEquals(Gate.Ok(Kind.STILL), GalleryProtocol.gate("image/jpeg", 1_000_000))
        assertEquals(Gate.Ok(Kind.STILL), GalleryProtocol.gate("IMAGE/JPEG", GalleryProtocol.STILL_MAX_BYTES))
        assertEquals(Gate.TooLarge(Kind.STILL), GalleryProtocol.gate("image/jpeg", GalleryProtocol.STILL_MAX_BYTES + 1))
        // v1: clips never post, whatever their size.
        assertEquals(Gate.VideoComing, GalleryProtocol.gate("video/mp4", 1000))
        assertEquals(Gate.VideoComing, GalleryProtocol.gate("video/mp4", 10L shl 30))
        // When video is switched on, its own limit applies.
        assertEquals(Gate.Ok(Kind.CLIP), GalleryProtocol.gate("video/mp4", GalleryProtocol.CLIP_MAX_BYTES, videoEnabled = true))
        assertEquals(Gate.TooLarge(Kind.CLIP), GalleryProtocol.gate("video/mp4", GalleryProtocol.CLIP_MAX_BYTES + 1, videoEnabled = true))
        assertEquals(Gate.Unsupported, GalleryProtocol.gate("image/png", 1000))
        assertEquals(Gate.Unsupported, GalleryProtocol.gate("image/jpeg", 0))
        assertEquals(41_943_040L, GalleryProtocol.STILL_MAX_BYTES)  // 40 MiB
        assertEquals(104_857_600L, GalleryProtocol.CLIP_MAX_BYTES)  // 100 MiB
        assertEquals(Gate.Ok(Kind.STILL), GalleryProtocol.gate("image/jpeg", 41_000_000)) // over 40 MB decimal, under 40 MiB
    }

    @Test fun clientHeader() {
        assertEquals("displayxr-camera/0.1.0 (android)", GalleryProtocol.clientHeader("v0.1.0"))
        assertEquals("displayxr-camera/0.0.0-41-g1a2b3c4d (android)", GalleryProtocol.clientHeader("v0.0.0-41-g1a2b3c4d"))
        assertEquals("displayxr-camera/1.2.3-4-gabc-dirty (android)", GalleryProtocol.clientHeader("v1.2.3-4-gabc-dirty"))
        assertEquals("displayxr-camera/0.0.0 (android)", GalleryProtocol.clientHeader(null))
        assertEquals("displayxr-camera/0.0.0 (android)", GalleryProtocol.clientHeader("garbage (x)"))
    }

    @Test fun origins() {
        assertEquals(origin, GalleryProtocol.normalizeOrigin("$origin/", false))
        assertEquals("https://example.org:8443", GalleryProtocol.normalizeOrigin("HTTPS://Example.org:8443", false))
        assertNull(GalleryProtocol.normalizeOrigin("http://localhost:3000", false)) // release: HTTPS only
        assertEquals("http://localhost:3000", GalleryProtocol.normalizeOrigin("http://localhost:3000", true))
        assertEquals("http://127.0.0.1:3000", GalleryProtocol.normalizeOrigin("http://127.0.0.1:3000/", true))
        assertNull(GalleryProtocol.normalizeOrigin("http://192.168.1.5:3000", true)) // cleartext only to loopback
        assertNull(GalleryProtocol.normalizeOrigin("https://x.org/api", true))      // an origin has no path
        assertNull(GalleryProtocol.normalizeOrigin("https://u:p@x.org", true))
        assertNull(GalleryProtocol.normalizeOrigin("ftp://x.org", true))
        assertNull(GalleryProtocol.normalizeOrigin("", true))
        assertTrue(GalleryProtocol.urlAllowed("https://abc.supabase.co/storage/v1/object/upload/sign/a/b?token=t", false))
        assertFalse(GalleryProtocol.urlAllowed("http://abc.supabase.co/x", true))
    }

    @Test fun requests() {
        assertEquals("$origin/api/camera-drafts", GalleryProtocol.draftsUrl(origin))
        val id = "0f8c6b1e-3a3d-4d7e-9b6c-2f5e1d0a9b8c"
        assertEquals("$origin/api/camera-drafts/$id/complete", GalleryProtocol.completeUrl(origin, id))
        assertThrows { GalleryProtocol.completeUrl(origin, "../x") }
        val body = Json.obj(GalleryProtocol.draftBody(Kind.STILL, 1234, sha, "DXR_20261125_101112.jpg"))!!
        assertEquals(mapOf("kind" to "still", "contentType" to "image/jpeg", "bytes" to 1234.0, "sha256" to sha,
            "fileName" to "DXR_20261125_101112.jpg"), body)
        // The file name is a base name, printable, quotes dropped.
        assertEquals("a\"b.jpg".replace("\"", ""), GalleryProtocol.safeFileName("/sdcard/DCIM/a\"b.jpg"))
        assertEquals("capture.jpg", GalleryProtocol.safeFileName("\u0001\u0002"))
        assertEquals(128, GalleryProtocol.safeFileName("x".repeat(300)).length)
        assertThrows { GalleryProtocol.draftBody(Kind.STILL, 1, "ABC", "x.jpg") }
    }

    private fun draftJson(claim: String = "$origin/upload?draft=ID#claim=secret", upload: String = "https://p.supabase.co/storage/v1/object/upload/sign/camera-drafts/ID/x.jpg?token=tok") =
        """{"draftId":"0f8c6b1e-3a3d-4d7e-9b6c-2f5e1d0a9b8c","uploadUrl":"$upload","uploadToken":"tok","claimUrl":"$claim","expiresAt":"2026-11-26T10:00:00Z"}"""

    @Test fun parsesTheDraft() {
        val p = GalleryProtocol.parseDraft(201, draftJson(), null, origin, false, 0)
        assertTrue(p is Parsed.Ok)
        val d = (p as Parsed.Ok).value
        assertEquals("0f8c6b1e-3a3d-4d7e-9b6c-2f5e1d0a9b8c", d.draftId)
        assertFalse("toString must not carry secrets", d.toString().contains("secret") || d.toString().contains("tok"))
        // A claim URL on another site, or an upload URL in cleartext: refused.
        val evil = GalleryProtocol.parseDraft(201, draftJson(claim = "https://evil.example/upload?draft=x"), null, origin, false, 0)
        assertEquals(Why.PROTOCOL, (evil as Parsed.Err).failure.why)
        val clear = GalleryProtocol.parseDraft(201, draftJson(upload = "http://p.supabase.co/x?token=t"), null, origin, false, 0)
        assertEquals("bad_uploadUrl", (clear as Parsed.Err).failure.code)
        val junk = GalleryProtocol.parseDraft(201, "<html>", null, origin, false, 0)
        assertEquals("bad_json", (junk as Parsed.Err).failure.code)
    }

    @Test fun errors() {
        fun f(st: Int, body: String?, ra: String? = null) =
            (GalleryProtocol.parseDraft(st, body, ra, origin, false, 0) as Parsed.Err).failure
        assertEquals(Why.PROTOCOL, f(400, """{"error":"bad_request","message":"fields"}""").why)
        assertEquals("rate_limited", f(429, """{"code":"rate_limited"}""").code) // the `code` fallback
        assertEquals(Why.TOO_LARGE, f(413, """{"error":"too_large"}""").why)
        assertEquals(Why.NOT_ACCEPTED, f(415, """{"error":"unsupported_kind"}""").why)
        val rl = f(429, """{"error":"rate_limited"}""", "120")
        assertEquals(Why.RATE_LIMITED, rl.why)
        assertEquals(120L, rl.retryAfterS)
        assertEquals(Why.UNAVAILABLE, f(503, """{"error":"disabled"}""").why)
        assertEquals(Why.UNAVAILABLE, f(502, "Bad gateway").why)
        assertEquals("rate_limited", f(429, """{"error":"rate_limited"}""").code)
        // complete: 422 not_ours / invalid with a reason
        val no = GalleryProtocol.parseComplete(422, """{"error":"not_ours"}""", null, 0)!!
        assertEquals(Why.NOT_ACCEPTED, no.why)
        assertEquals(Step.COMPLETE, no.step)
        val inv = GalleryProtocol.parseComplete(422, """{"error":"invalid","reason":"hash_mismatch","message":"x"}""", null, 0)!!
        assertEquals("hash_mismatch", inv.reason)
        assertEquals("The photo did not arrive intact. Try again.", GalleryProtocol.notice(inv))
        fun reason(r: String) = GalleryProtocol.notice(GalleryProtocol.parseComplete(422, "{\"error\":\"invalid\",\"reason\":\"$r\"}", null, 0)!!)
        assertEquals("The photo did not arrive intact. Try again.", reason("size_mismatch"))
        assertTrue(reason("unsupported_version").contains("Update the app"))
        assertEquals("This photo has too many pixels for the gallery.", reason("too_large_dims"))
        assertEquals("This photo's shape can't be posted yet.", reason("unsupported_aspect"))
        assertEquals("The gallery did not accept this photo.", reason("something_new"))
        // 409 not_uploaded: put again, then complete.
        val nu = GalleryProtocol.parseComplete(409, """{"error":"not_uploaded"}""", null, 0)!!
        assertTrue(GalleryProtocol.isNotUploaded(nu))
        assertFalse(GalleryProtocol.isNotUploaded(GalleryProtocol.failureFor(Step.UPLOAD, 409, """{"error":"not_uploaded"}""", null, 0)))
        // A wrong claim token or a gone draft: 404.
        assertEquals(Why.PROTOCOL, GalleryProtocol.parseComplete(404, """{"error":"not_found"}""", null, 0)!!.why)
        assertNull(GalleryProtocol.parseComplete(200, """{"draftId":"x","status":"ready","rig":{"baselineMm":24.9}}""", null, 0))
        assertEquals("not_ready", GalleryProtocol.parseComplete(200, """{"status":"pending"}""", null, 0)!!.code)
        // upload errors (Supabase): an expired token is a 400/403 -> try again
        assertEquals(Why.PROTOCOL, GalleryProtocol.failureFor(Step.UPLOAD, 403, """{"statusCode":"403","error":"invalid_signature"}""", null, 0).why)
    }

    @Test fun retryAfter() {
        assertEquals(30L, GalleryProtocol.parseRetryAfter(" 30 ", 0))
        assertEquals(0L, GalleryProtocol.parseRetryAfter("0", 0))
        assertNull(GalleryProtocol.parseRetryAfter("-5", 0))
        assertNull(GalleryProtocol.parseRetryAfter(null, 0))
        assertNull(GalleryProtocol.parseRetryAfter("soon", 0))
        // HTTP-date, 90 s after "now"
        val now = 1_764_064_800_000L // 2025-11-25T10:00:00Z
        assertEquals(90L, GalleryProtocol.parseRetryAfter("Tue, 25 Nov 2025 10:01:30 GMT", now))
        assertEquals(0L, GalleryProtocol.parseRetryAfter("Tue, 25 Nov 2025 09:00:00 GMT", now)) // in the past
        assertEquals("45 s", GalleryProtocol.formatWait(45))
        assertEquals("2 min", GalleryProtocol.formatWait(120))
        assertEquals("3 min", GalleryProtocol.formatWait(121))
        assertEquals("2 h", GalleryProtocol.formatWait(3601))
    }

    @Test fun notices() {
        fun n(w: Why, code: String = "", ra: Long? = null) = GalleryProtocol.notice(GalleryProtocol.Failure(w, code = code, retryAfterS = ra))
        assertEquals("No network. Connect and try again.", n(Why.NO_NETWORK))
        assertEquals("This photo is too large for the gallery (40 MB at most).", n(Why.TOO_LARGE))
        assertEquals("The gallery is busy. Try again in 2 min.", n(Why.RATE_LIMITED, ra = 120))
        assertEquals("The gallery is busy. Try again in a few minutes.", n(Why.RATE_LIMITED))
        assertEquals("The gallery is unavailable right now. Try again later.", n(Why.UNAVAILABLE))
        assertTrue(n(Why.NOT_ACCEPTED, "not_ours").startsWith("The gallery did not accept this photo"))
        assertEquals("Video posting is coming.", n(Why.VIDEO_COMING))
        for (w in Why.values()) {
            val t = n(w)
            assertTrue("one line: $t", !t.contains('\n') && t.length <= 90 && t.endsWith("."))
        }
    }

    @Test fun uploadRequest() {
        val d = GalleryProtocol.Draft("id", "https://p.supabase.co/storage/v1/object/upload/sign/b/p.jpg?token=tok", "tok", "c", "e")
        val u = GalleryProtocol.upload(d, Kind.STILL)
        assertEquals(d.uploadUrl, u.url) // the token is already in the signed URL
        assertTrue(u.headers.contains("x-upsert" to "false"))
        assertTrue(u.headers.contains("Content-Type" to "image/jpeg"))
        assertFalse(u.headers.any { it.first == "Authorization" })
        // A URL without the token: it is added as the `token` query, as storage-js does.
        val bare = GalleryProtocol.upload(d.copy(uploadUrl = "https://p.supabase.co/storage/v1/object/upload/sign/b/p.jpg", uploadToken = "a b"), Kind.STILL)
        assertEquals("https://p.supabase.co/storage/v1/object/upload/sign/b/p.jpg?token=a+b", bare.url)
        val bearer = GalleryProtocol.upload(d, Kind.STILL, GalleryProtocol.UploadAuth.URL_TOKEN_AND_BEARER)
        assertTrue(bearer.headers.contains("Authorization" to "Bearer tok"))
    }

    @Test fun uploadHeaders() {
        val body = """{"draftId":"0f8c6b1e-3a3d-4d7e-9b6c-2f5e1d0a9b8c","uploadUrl":"https://p.supabase.co/storage/v1/object/upload/sign/b/x.jpg?token=tok","uploadToken":"tok","claimUrl":"$origin/upload?draft=x#claim=c","expiresAt":"e","uploadHeaders":{"apikey":"anon-123","cache-control":"no-store"}}"""
        val d = (GalleryProtocol.parseDraft(201, body, null, origin, false, 0) as Parsed.Ok).value
        assertEquals(listOf("apikey" to "anon-123", "cache-control" to "no-store"), d.uploadHeaders)
        assertFalse("values never printed", d.toString().contains("anon-123"))
        val u = GalleryProtocol.upload(d, Kind.STILL)
        assertTrue(u.headers.contains("apikey" to "anon-123"))
        assertEquals(listOf("no-store"), u.headers.filter { it.first.equals("cache-control", true) }.map { it.second })
        assertTrue(u.headers.contains("x-upsert" to "false") && u.headers.contains("Content-Type" to "image/jpeg"))
        // Absent: none. Malformed, or one of the PUT's own headers, or a header injection: refused.
        assertEquals(emptyList<Pair<String, String>>(), (GalleryProtocol.parseDraft(201, draftJson(), null, origin, false, 0) as Parsed.Ok).value.uploadHeaders)
        for (bad in listOf("\"uploadHeaders\":[1]", "\"uploadHeaders\":{\"apikey\":5}", "\"uploadHeaders\":{\"x-upsert\":\"true\"}",
                "\"uploadHeaders\":{\"Content-Type\":\"text/html\"}", "\"uploadHeaders\":{\"a b\":\"x\"}", "\"uploadHeaders\":{\"k\":\"v\\r\\nX: y\"}")) {
            val j = draftJson().dropLast(1) + "," + bad + "}"
            val p = GalleryProtocol.parseDraft(201, j, null, origin, false, 0)
            assertEquals(bad, "bad_uploadHeaders", (p as Parsed.Err).failure.code)
        }
    }

    @Test fun progressAndRedaction() {
        assertEquals(0, GalleryProtocol.percent(0, 100))
        assertEquals(42, GalleryProtocol.percent(42, 100))
        assertEquals(100, GalleryProtocol.percent(200, 100))
        assertEquals(0, GalleryProtocol.percent(5, 0))
        assertEquals("Uploading… 42 %", GalleryProtocol.label(GalleryProtocol.Phase.UPLOADING, 42))
        assertEquals("https://g.app/upload", GalleryProtocol.redact("https://g.app/upload?draft=x#claim=secret"))
    }

    @Test fun json() {
        val o = Json.obj("""{"a":"x\"é\n","b":[1,2.5,true,null],"c":{"d":-1e3}}""")!!
        assertEquals("x\"é\n", o["a"])
        assertEquals(listOf(1.0, 2.5, true, null), o["b"])
        assertEquals(-1000.0, (o["c"] as Map<*, *>)["d"])
        assertNull(Json.obj("[1]"))
        assertNull(Json.obj("{\"a\":"))
        assertEquals("\"a\\\"b\\\\c\\n\\u0001\"", Json.quote("a\"b\\c\n\u0001"))
        assertEquals(mapOf("k" to "a\"b\\c"), Json.obj("{\"k\":${Json.quote("a\"b\\c")}}"))
    }

    private fun assertThrows(block: () -> Unit) {
        try {
            block()
        } catch (_: IllegalArgumentException) {
            return
        }
        throw AssertionError("expected IllegalArgumentException")
    }
}
