// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// The camera-drafts client: create the draft, PUT the bytes to the signed
// upload URL, complete it. java.net only (HttpURLConnection), so the JVM host
// test runs it end to end against tools/mock_gallery_server.py. Blocking; call
// it off the main and render threads. Never logs the upload token or the claim URL.

package com.displayxr.camera.gallery

import com.displayxr.camera.gallery.GalleryProtocol.Failure
import com.displayxr.camera.gallery.GalleryProtocol.Kind
import com.displayxr.camera.gallery.GalleryProtocol.Phase
import com.displayxr.camera.gallery.GalleryProtocol.Step
import com.displayxr.camera.gallery.GalleryProtocol.Why
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

class GalleryClient(
    private val origin: String,
    private val clientHeader: String,
    private val allowLoopbackHttp: Boolean,
    private val uploadAuth: GalleryProtocol.UploadAuth = GalleryProtocol.UploadAuth.URL_TOKEN,
    private val log: (String) -> Unit = {},
    private val now: () -> Long = System::currentTimeMillis,
) {
    /** Cancels a post from another thread: the open connection is dropped at once. */
    class Cancel {
        @Volatile var cancelled = false
            private set
        @Volatile private var conn: HttpURLConnection? = null

        fun cancel() {
            cancelled = true
            try { conn?.disconnect() } catch (_: Throwable) {}
        }

        internal fun attach(c: HttpURLConnection?) {
            conn = c
            if (cancelled) try { c?.disconnect() } catch (_: Throwable) {}
        }
    }

    sealed class Outcome {
        data class Posted(val draft: GalleryProtocol.Draft) : Outcome()
        data class Failed(val failure: Failure) : Outcome()
    }

    private class Reply(val status: Int, val body: String?, val retryAfter: String?)

    /** Post [file] (already the shareable copy) as [kind]. [progress] gets every phase and upload percent change. */
    fun post(file: File, kind: Kind, fileName: String, cancel: Cancel, progress: (Phase, Int) -> Unit): Outcome {
        val bytes = file.length()
        progress(Phase.PREPARING, 0)
        val sha = try { sha256(file, cancel) } catch (e: IOException) {
            return Outcome.Failed(Failure(if (cancel.cancelled) Why.CANCELLED else Why.CANNOT_PREPARE))
        }
        if (cancel.cancelled) return Outcome.Failed(Failure(Why.CANCELLED))

        // 1. The draft.
        progress(Phase.CREATING, 0)
        val created = request("POST", GalleryProtocol.draftsUrl(origin), cancel, Step.CREATE,
            listOf("Content-Type" to "application/json"), GalleryProtocol.draftBody(kind, bytes, sha, fileName).toByteArray())
        val r = when (created) { is Req.Err -> return created.out; is Req.Ok -> created.reply }
        val draft = when (val p = GalleryProtocol.parseDraft(r.status, r.body, r.retryAfter, origin, allowLoopbackHttp, now())) {
            is GalleryProtocol.Parsed.Ok -> p.value
            is GalleryProtocol.Parsed.Err -> return fail(p.failure)
        }
        log("gallery post: draft ${draft.draftId} created (expires ${draft.expiresAt}), ${bytes} B to upload" +
            if (draft.uploadHeaders.isEmpty()) "" else ", upload headers: ${draft.uploadHeaders.joinToString { it.first }}")

        // 2. The bytes, to the signed upload URL. 3. Complete. complete is idempotent
        // (a ready draft answers 200 again), so a dropped answer is asked once more; a
        // 409 not_uploaded means the object is not there: PUT once more, then complete.
        val up = GalleryProtocol.upload(draft, kind, uploadAuth)
        for (attempt in 0..1) {
            progress(Phase.UPLOADING, 0)
            log("gallery post: uploading $bytes B") // tools/device_post_check.sh waits for this before it cancels
            val put = request("PUT", up.url, cancel, Step.UPLOAD, up.headers, null, file) { sent ->
                progress(Phase.UPLOADING, GalleryProtocol.percent(sent, bytes))
            }
            val pr = when (put) { is Req.Err -> return put.out; is Req.Ok -> put.reply }
            if (pr.status !in 200..299) return fail(GalleryProtocol.failureFor(Step.UPLOAD, pr.status, pr.body, pr.retryAfter, now()))
            log("gallery post: uploaded to ${GalleryProtocol.redact(up.url)}")

            progress(Phase.COMPLETING, 100)
            var done = request("POST", GalleryProtocol.completeUrl(origin, draft.draftId), cancel, Step.COMPLETE, emptyList(), ByteArray(0))
            if (done is Req.Err && done.out.failure.why == Why.NO_NETWORK) {
                log("gallery post: complete: no answer, asking again (idempotent)")
                done = request("POST", GalleryProtocol.completeUrl(origin, draft.draftId), cancel, Step.COMPLETE, emptyList(), ByteArray(0))
            }
            val cr = when (done) { is Req.Err -> return done.out; is Req.Ok -> done.reply }
            val f = GalleryProtocol.parseComplete(cr.status, cr.body, cr.retryAfter, now())
            if (f != null && GalleryProtocol.isNotUploaded(f) && attempt == 0) {
                log("gallery post: complete says not_uploaded: uploading again")
                continue
            }
            if (f != null) return fail(f)
            break
        }
        log("gallery post: draft ${draft.draftId} ready")
        return Outcome.Posted(draft)
    }

    private fun fail(f: Failure): Outcome.Failed {
        log("gallery post: ${f.step ?: "-"} failed: HTTP ${f.status} ${f.code} ${f.reason} -> ${f.why}")
        return Outcome.Failed(f)
    }

    private sealed class Req {
        class Ok(val reply: Reply) : Req()
        class Err(val out: Outcome.Failed) : Req()
    }

    private fun request(
        method: String, url: String, cancel: Cancel, step: Step, headers: List<Pair<String, String>>,
        body: ByteArray?, file: File? = null, sent: (Long) -> Unit = {},
    ): Req {
        if (cancel.cancelled) return Req.Err(Outcome.Failed(Failure(Why.CANCELLED, step)))
        if (!GalleryProtocol.urlAllowed(url, allowLoopbackHttp)) return Req.Err(fail(Failure(Why.PROTOCOL, step, 0, "insecure_url")))
        var c: HttpURLConnection? = null
        try {
            c = URL(url).openConnection() as HttpURLConnection
            cancel.attach(c)
            c.requestMethod = method
            c.instanceFollowRedirects = false // a redirect would carry the bytes somewhere unchecked
            c.connectTimeout = 15_000
            c.readTimeout = 60_000
            c.useCaches = false
            c.setRequestProperty("X-DXR-Client", clientHeader)
            for ((k, v) in headers) c.setRequestProperty(k, v)
            if (file != null) {
                val total = file.length()
                c.doOutput = true
                c.setFixedLengthStreamingMode(total)
                file.inputStream().use { input ->
                    c.outputStream.use { out ->
                        val buf = ByteArray(64 * 1024)
                        var n = 0L
                        while (true) {
                            if (cancel.cancelled) return Req.Err(Outcome.Failed(Failure(Why.CANCELLED, step)))
                            val k = input.read(buf)
                            if (k < 0) break
                            out.write(buf, 0, k)
                            n += k
                            sent(n)
                        }
                    }
                }
            } else if (body != null) {
                c.doOutput = true
                c.setFixedLengthStreamingMode(body.size)
                c.outputStream.use { it.write(body) }
            }
            val status = c.responseCode
            val text = readAll(if (status >= 400) c.errorStream else c.inputStream)
            return Req.Ok(Reply(status, text, c.getHeaderField("Retry-After")))
        } catch (e: IOException) {
            if (cancel.cancelled) return Req.Err(Outcome.Failed(Failure(Why.CANCELLED, step)))
            log("gallery post: $step: ${e.javaClass.simpleName}")
            return Req.Err(Outcome.Failed(Failure(Why.NO_NETWORK, step)))
        } finally {
            cancel.attach(null)
            try { c?.disconnect() } catch (_: Throwable) {}
        }
    }

    private fun readAll(s: InputStream?): String? = s?.use { input ->
        val b = input.readBytes()
        if (b.size > 256 * 1024) null else String(b, Charsets.UTF_8)
    }

    companion object {
        fun sha256(file: File, cancel: Cancel? = null): String {
            val md = MessageDigest.getInstance("SHA-256")
            file.inputStream().use { input ->
                val buf = ByteArray(256 * 1024)
                while (true) {
                    if (cancel?.cancelled == true) throw IOException("cancelled")
                    val k = input.read(buf)
                    if (k < 0) break
                    md.update(buf, 0, k)
                }
            }
            return md.digest().joinToString("") { "%02x".format(it) }
        }
    }
}
