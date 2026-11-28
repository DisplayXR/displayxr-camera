// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// "Post to Gallery", the camera side of the camera-drafts contract with the
// DisplayXR Gallery (docs/DESIGN.md "Gallery post"), as pure logic: what may be posted,
// the requests, the answers and errors, Retry-After, and the one-line notices.
// No I/O and no android.*: host-tested (android/src/test). GalleryClient does
// the HTTP; GalleryPoster runs it on the device.

package com.displayxr.camera.gallery

import java.net.URI
import java.text.SimpleDateFormat
import java.util.Locale
import java.util.TimeZone

object GalleryProtocol {
    /** Production origin; a debug build may override it at run time (GalleryPoster). */
    const val DEFAULT_ORIGIN = "https://displayxr-gallery.vercel.app"

    // Limits of the contract, binary (the server is the authority: its 413 is
    // handled the same way). Clips get 415 while the gallery's video upload is off.
    const val STILL_MAX_BYTES = 40L * 1024 * 1024  // 41,943,040
    const val CLIP_MAX_BYTES = 100L * 1024 * 1024  // 104,857,600

    /** v1 posts stills only: the gallery's video upload is off. */
    const val VIDEO_ENABLED = false

    enum class Kind(val wire: String, val contentType: String, val maxBytes: Long) {
        STILL("still", "image/jpeg", STILL_MAX_BYTES),
        CLIP("clip", "video/mp4", CLIP_MAX_BYTES),
    }

    sealed class Gate {
        data class Ok(val kind: Kind) : Gate()
        object VideoComing : Gate()
        data class TooLarge(val kind: Kind) : Gate()
        object Unsupported : Gate()
    }

    /** May a capture of [mime] and [bytes] be posted? */
    fun gate(mime: String, bytes: Long, videoEnabled: Boolean = VIDEO_ENABLED): Gate {
        val kind = when (mime.lowercase(Locale.ROOT)) {
            "image/jpeg" -> Kind.STILL
            "video/mp4" -> Kind.CLIP
            else -> return Gate.Unsupported
        }
        if (kind == Kind.CLIP && !videoEnabled) return Gate.VideoComing
        if (bytes <= 0) return Gate.Unsupported
        if (bytes > kind.maxBytes) return Gate.TooLarge(kind)
        return Gate.Ok(kind)
    }

    /** X-DXR-Client: "displayxr-camera/<semver> (android)" from the APK's versionName ("v0.1.0-12-gabc"). */
    fun clientHeader(versionName: String?): String {
        var v = (versionName ?: "").trim().removePrefix("v")
        if (!Regex("^[0-9]+\\.[0-9]+\\.[0-9]+([-+][0-9A-Za-z.+-]*)?$").matches(v)) v = "0.0.0"
        return "displayxr-camera/$v (android)"
    }

    /**
     * An origin the client may talk to: "https://host[:port]" with no path, or,
     * only when [allowLoopbackHttp] (debug builds), "http://localhost|127.0.0.1[:port]".
     * Null for anything else.
     */
    fun normalizeOrigin(s: String?, allowLoopbackHttp: Boolean): String? {
        val t = (s ?: "").trim().trimEnd('/')
        val u = try { URI(t) } catch (_: Exception) { return null }
        val scheme = u.scheme?.lowercase(Locale.ROOT) ?: return null
        val host = u.host?.lowercase(Locale.ROOT) ?: return null
        if (!u.rawPath.isNullOrEmpty() || u.rawQuery != null || u.rawFragment != null || u.rawUserInfo != null) return null
        val ok = scheme == "https" || (scheme == "http" && allowLoopbackHttp && isLoopback(host))
        if (!ok) return null
        return "$scheme://$host" + if (u.port >= 0) ":${u.port}" else ""
    }

    fun isLoopback(host: String) = host == "localhost" || host == "127.0.0.1" || host == "[::1]" || host == "::1"

    /** Is [url] a URL the client may send bytes to (HTTPS, or loopback HTTP in debug)? */
    fun urlAllowed(url: String, allowLoopbackHttp: Boolean): Boolean {
        val u = try { URI(url) } catch (_: Exception) { return false }
        val scheme = u.scheme?.lowercase(Locale.ROOT) ?: return false
        val host = u.host?.lowercase(Locale.ROOT) ?: return false
        return scheme == "https" || (scheme == "http" && allowLoopbackHttp && isLoopback(host))
    }

    fun draftsUrl(origin: String) = "$origin/api/camera-drafts"

    private val ID = Regex("^[A-Za-z0-9-]{1,64}$")

    fun completeUrl(origin: String, draftId: String): String {
        require(ID.matches(draftId)) { "bad draft id" }
        return "$origin/api/camera-drafts/$draftId/complete"
    }

    /** The file name sent to the gallery: the base name, printable ASCII, at most 128 characters. */
    fun safeFileName(name: String): String {
        val base = name.substringAfterLast('/').substringAfterLast('\\')
        val clean = base.filter { it in ' '..'~' && it != '"' }.trim()
        return (if (clean.isEmpty()) "capture.jpg" else clean).take(128)
    }

    fun draftBody(kind: Kind, bytes: Long, sha256Hex: String, fileName: String): String {
        require(Regex("^[0-9a-f]{64}$").matches(sha256Hex)) { "sha256 must be 64 lowercase hex digits" }
        return "{\"kind\":${Json.quote(kind.wire)},\"contentType\":${Json.quote(kind.contentType)}," +
            "\"bytes\":$bytes,\"sha256\":${Json.quote(sha256Hex)},\"fileName\":${Json.quote(safeFileName(fileName))}}"
    }

    data class Draft(
        val draftId: String,
        val uploadUrl: String,
        val uploadToken: String,
        val claimUrl: String,
        val expiresAt: String,
        /** Optional extra headers for the PUT (create answer's `uploadHeaders`), e.g. a gateway's apikey. */
        val uploadHeaders: List<Pair<String, String>> = emptyList(),
    ) {
        // Never print the token or the claim URL (they are the draft's keys).
        override fun toString() = "Draft($draftId, expires $expiresAt)"
    }

    enum class Step { CREATE, UPLOAD, COMPLETE }

    enum class Why { NO_NETWORK, TOO_LARGE, RATE_LIMITED, UNAVAILABLE, NOT_ACCEPTED, PROTOCOL, CANCELLED, CANNOT_PREPARE, VIDEO_COMING }

    data class Failure(
        val why: Why,
        val step: Step? = null,
        val status: Int = 0,
        val code: String = "",        // the server's error code ("rate_limited", "not_ours", ...)
        val reason: String = "",      // its reason, when it gives one (422 invalid)
        val retryAfterS: Long? = null,
    )

    sealed class Parsed<out T> {
        data class Ok<T>(val value: T) : Parsed<T>()
        data class Err(val failure: Failure) : Parsed<Nothing>()
    }

    /** POST /api/camera-drafts answered [status] with [body]. */
    fun parseDraft(status: Int, body: String?, retryAfter: String?, origin: String, allowLoopbackHttp: Boolean,
                   nowMs: Long): Parsed<Draft> {
        if (status != 201) return Parsed.Err(failureFor(Step.CREATE, status, body, retryAfter, nowMs))
        val o = Json.obj(body) ?: return Parsed.Err(Failure(Why.PROTOCOL, Step.CREATE, status, "bad_json"))
        fun s(k: String) = o[k] as? String ?: ""
        val extra = ArrayList<Pair<String, String>>()
        when (val h = o["uploadHeaders"]) {
            null -> {}
            is Map<*, *> -> for ((k, v) in h) {
                if (k !is String || v !is String || !headerOk(k, v)) {
                    return Parsed.Err(Failure(Why.PROTOCOL, Step.CREATE, status, "bad_uploadHeaders"))
                }
                extra += k to v
            }
            else -> return Parsed.Err(Failure(Why.PROTOCOL, Step.CREATE, status, "bad_uploadHeaders"))
        }
        val d = Draft(s("draftId"), s("uploadUrl"), s("uploadToken"), s("claimUrl"), s("expiresAt"), extra)
        val bad = when {
            !ID.matches(d.draftId) -> "draftId"
            !urlAllowed(d.uploadUrl, allowLoopbackHttp) -> "uploadUrl"
            // The claim page must be the gallery's own: never open a URL the answer chose freely.
            !d.claimUrl.startsWith("$origin/upload?") -> "claimUrl"
            else -> null
        }
        if (bad != null) return Parsed.Err(Failure(Why.PROTOCOL, Step.CREATE, status, "bad_$bad"))
        return Parsed.Ok(d)
    }

    /** POST .../complete answered: null when the draft is ready. */
    fun parseComplete(status: Int, body: String?, retryAfter: String?, nowMs: Long): Failure? {
        if (status != 200) return failureFor(Step.COMPLETE, status, body, retryAfter, nowMs)
        val o = Json.obj(body) ?: return Failure(Why.PROTOCOL, Step.COMPLETE, status, "bad_json")
        if (o["status"] != "ready") return Failure(Why.PROTOCOL, Step.COMPLETE, status, "not_ready")
        return null
    }

    /** How the signed upload is authorised (Supabase Storage, docs/DESIGN.md "Gallery post"). */
    enum class UploadAuth {
        /** The token rides in the signed URL's `token` query (storage-js uploadToSignedUrl): the default. */
        URL_TOKEN,
        /** Also send `Authorization: Bearer <uploadToken>` (for a gateway that wants it). */
        URL_TOKEN_AND_BEARER,
    }

    data class Upload(val url: String, val headers: List<Pair<String, String>>)

    // The PUT's own headers: the answer may add others, never replace these.
    private val RESERVED = setOf("content-type", "x-upsert", "content-length", "host", "x-dxr-client", "transfer-encoding",
        "connection")
    private val TOKEN = Regex("^[!#$%&'*+.^_`|~0-9A-Za-z-]{1,64}$")

    /** An `uploadHeaders` entry the client will send: a valid name, not one it sets itself, a one-line value. */
    fun headerOk(name: String, value: String) = TOKEN.matches(name) && name.lowercase(Locale.ROOT) !in RESERVED &&
        value.length <= 4096 && value.none { it == '\r' || it == '\n' || it < ' ' && it != '\t' }

    fun upload(d: Draft, kind: Kind, auth: UploadAuth = UploadAuth.URL_TOKEN): Upload {
        var url = d.uploadUrl
        val hasToken = Regex("[?&]token=").containsMatchIn(url)
        if (!hasToken && d.uploadToken.isNotEmpty()) {
            url += (if (url.contains('?')) "&" else "?") + "token=" + java.net.URLEncoder.encode(d.uploadToken, "UTF-8")
        }
        val h = mutableListOf("Content-Type" to kind.contentType, "x-upsert" to "false", "cache-control" to "max-age=3600")
        if (auth == UploadAuth.URL_TOKEN_AND_BEARER && d.uploadToken.isNotEmpty()) h += "Authorization" to "Bearer ${d.uploadToken}"
        // The answer's uploadHeaders (e.g. {"apikey": ...}); a name it gives wins over our cache-control / Authorization.
        for ((k, v) in d.uploadHeaders) {
            h.removeAll { it.first.equals(k, ignoreCase = true) }
            h += k to v
        }
        return Upload(url, h)
    }

    /** An HTTP error of [step] as a Failure. The body is `{"error": code, "message": text, "reason"?: code}` (422 invalid); `code` is accepted too. */
    fun failureFor(step: Step, status: Int, body: String?, retryAfter: String?, nowMs: Long): Failure {
        val o = Json.obj(body)
        val code = (o?.get("error") as? String) ?: (o?.get("code") as? String) ?: ""
        val reason = (o?.get("reason") as? String) ?: "" // "message" (free text) is never shown: notices are ours
        val why = when {
            status == 413 || code == "too_large" -> Why.TOO_LARGE
            status == 429 || code == "rate_limited" -> Why.RATE_LIMITED
            status == 503 || code == "disabled" || status in 500..599 -> Why.UNAVAILABLE
            status == 415 || status == 422 -> Why.NOT_ACCEPTED
            else -> Why.PROTOCOL // 400 bad_request, 401/403 (an expired upload token), 404 (draft gone), 409, ...
        }
        return Failure(why, step, status, code, reason, if (why == Why.RATE_LIMITED) parseRetryAfter(retryAfter, nowMs) else null)
    }

    /** Retry-After: delta-seconds or an HTTP-date; seconds from [nowMs], null when absent or unreadable. */
    fun parseRetryAfter(h: String?, nowMs: Long): Long? {
        val t = h?.trim() ?: return null
        if (t.isEmpty()) return null
        t.toLongOrNull()?.let { return if (it >= 0) it else null }
        for (pattern in listOf("EEE, dd MMM yyyy HH:mm:ss zzz", "EEEE, dd-MMM-yy HH:mm:ss zzz", "EEE MMM d HH:mm:ss yyyy")) {
            try {
                val f = SimpleDateFormat(pattern, Locale.US)
                f.timeZone = TimeZone.getTimeZone("GMT")
                f.isLenient = false
                val at = f.parse(t)?.time ?: continue
                return maxOf(0L, (at - nowMs + 999) / 1000)
            } catch (_: Exception) {
            }
        }
        return null
    }

    fun formatWait(s: Long): String = when {
        s < 60 -> "$s s"
        s < 3600 -> "${(s + 59) / 60} min"
        else -> "${(s + 3599) / 3600} h"
    }

    /** The one-line notice for a failure: what happened and what to do. */
    fun notice(f: Failure): String = when (f.why) {
        Why.NO_NETWORK -> "No network. Connect and try again."
        Why.TOO_LARGE -> "This photo is too large for the gallery (${STILL_MAX_BYTES shr 20} MB at most)."
        Why.RATE_LIMITED -> if (f.retryAfterS != null && f.retryAfterS > 0)
            "The gallery is busy. Try again in ${formatWait(f.retryAfterS)}."
        else "The gallery is busy. Try again in a few minutes."
        Why.UNAVAILABLE -> "The gallery is unavailable right now. Try again later."
        Why.NOT_ACCEPTED -> when {
            f.code == "not_ours" -> "The gallery did not accept this photo: it is not a DisplayXR 3D photo."
            f.code == "unsupported_kind" -> "The gallery does not take this kind of capture yet."
            f.code != "invalid" -> "The gallery did not accept this photo."
            isShapeReason(f.reason) -> "This photo's shape can't be posted yet."
            f.reason == "hash_mismatch" || f.reason == "size_mismatch" ->
                "The photo did not arrive intact. Try again."
            f.reason == "unsupported_version" -> "The gallery does not read this photo's format yet. Update the app."
            f.reason == "too_large_dims" -> "This photo has too many pixels for the gallery."
            else -> "The gallery did not accept this photo."
        }
        Why.PROTOCOL -> "Posting failed. Try again, or update the app."
        Why.CANCELLED -> "Post cancelled."
        Why.CANNOT_PREPARE -> "This photo cannot be posted."
        Why.VIDEO_COMING -> "Video posting is coming."
    }

    /**
     * A refusal for the picture's shape. Photos with dxr metadata are exempt from the
     * gallery's 1.8 side-by-side aspect rule (floor 1.0, agreed 2026-11-25), so portrait
     * phone stills post; this only words a 422 that still names the shape. The client
     * never gates on aspect. No reason code is fixed for it, so any reason naming the
     * aspect or the shape counts.
     */
    fun isShapeReason(reason: String) = reason.contains("aspect", true) || reason.contains("shape", true) ||
        reason.contains("portrait", true)

    /** complete answered 409 not_uploaded: the object is not there yet; PUT again, then complete. */
    fun isNotUploaded(f: Failure) = f.step == Step.COMPLETE && f.status == 409 && f.code == "not_uploaded"

    const val DONE_NOTICE = "Posted. Finish in the browser."
    const val DONE_LATER_NOTICE = "Posted. The browser opens when you return to the app."

    enum class Phase { PREPARING, CREATING, UPLOADING, COMPLETING }

    /** The busy button's label. */
    fun label(phase: Phase, percent: Int): String = when (phase) {
        Phase.PREPARING, Phase.CREATING -> "Preparing…"
        Phase.UPLOADING -> "Uploading… ${percent.coerceIn(0, 100)} %"
        Phase.COMPLETING -> "Finishing…"
    }

    /** Upload percent, monotonic, 0..100, from bytes sent. */
    fun percent(sent: Long, total: Long): Int = if (total <= 0) 0 else ((sent * 100) / total).toInt().coerceIn(0, 100)

    /** A URL for a log line: scheme, host and path only (no token query, no claim fragment). */
    fun redact(url: String): String = url.substringBefore('#').substringBefore('?')
}
