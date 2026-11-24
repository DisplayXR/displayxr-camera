package com.displayxr.camera.stage0

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLExt
import android.opengl.GLES20
import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ConcurrentHashMap

/**
 * Test 3: HEVC encode from a Surface. A GL shader draws a synthetic frame (moving gradients +
 * per-frame hash noise, so the encoder has real work) into the codec's input Surface.
 * paced = frames submitted on a 30 fps clock (real-time question); unpaced = as fast as
 * eglSwapBuffers lets us (encoder throughput / headroom).
 */
class EncoderProbe {
    fun listHevc(w: Int, h: Int): JSONArray {
        val a = JSONArray()
        for (ci in MediaCodecList(MediaCodecList.ALL_CODECS).codecInfos) {
            if (!ci.isEncoder || "video/hevc" !in ci.supportedTypes.map { it.lowercase() }) continue
            val caps = ci.getCapabilitiesForType("video/hevc"); val vc = caps.videoCapabilities
            a.put(JSONObject().apply {
                put("name", ci.name); put("hw", ci.isHardwareAccelerated); put("vendor", ci.isVendor)
                put("size_supported", vc.isSizeSupported(w, h))
                put("size_rate_30_supported", runCatching { vc.areSizeAndRateSupported(w, h, 30.0) }.getOrNull())
                put("fps_range_for_size", runCatching { vc.getSupportedFrameRatesFor(w, h).toString() }.getOrNull())
                put("achievable_fps_for_size", runCatching { vc.getAchievableFrameRatesFor(w, h)?.toString() }.getOrNull())
                put("widths", vc.supportedWidths.toString()); put("heights", vc.supportedHeights.toString())
                put("bitrate_range", vc.bitrateRange.toString())
                put("max_instances", caps.maxSupportedInstances)
            })
        }
        return a
    }

    fun run(w: Int, h: Int, bitrate: Int, frames: Int, paced: Boolean, codecName: String?): JSONObject {
        val o = JSONObject().put("test", "encode").put("w", w).put("h", h).put("bitrate", bitrate).put("frames", frames).put("paced", paced)
        o.put("hevc_encoders", listHevc(w, h))
        val fmt = MediaFormat.createVideoFormat("video/hevc", w, h).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, 30)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)
            setInteger(MediaFormat.KEY_PRIORITY, 0) // real-time
            if (!paced) setInteger(MediaFormat.KEY_OPERATING_RATE, 240)
        }
        val codec = try {
            if (codecName != null) MediaCodec.createByCodecName(codecName)
            else MediaCodec.createByCodecName(MediaCodecList(MediaCodecList.REGULAR_CODECS).findEncoderForFormat(fmt) ?: return o.put("ok", false).put("error", "no encoder for format"))
        } catch (e: Throwable) { return o.put("ok", false).put("error", e.toString()) }
        o.put("encoder", codec.name)
        try {
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        } catch (e: Throwable) { codec.release(); return o.put("ok", false).put("error", "configure: $e") }
        val surface = codec.createInputSurface()
        codec.start()
        o.put("output_format_initial", runCatching { codec.outputFormat.toString() }.getOrNull())

        // drain thread
        val submit = ConcurrentHashMap<Long, Long>() // pts us -> submit time ns
        val outLat = ArrayList<Double>(); val outArrive = ArrayList<Long>(); var outBytes = 0L; var outFrames = 0
        val done = java.util.concurrent.atomic.AtomicBoolean(false)
        val drain = Thread {
            val info = MediaCodec.BufferInfo()
            while (!done.get()) {
                val i = codec.dequeueOutputBuffer(info, 10_000)
                if (i >= 0) {
                    val t = SystemClock.elapsedRealtimeNanos()
                    if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                        outFrames++; outBytes += info.size; outArrive.add(t)
                        submit[info.presentationTimeUs]?.let { outLat.add((t - it) / 1e6) }
                    }
                    codec.releaseOutputBuffer(i, false)
                    if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) done.set(true)
                }
            }
        }.apply { start() }

        val egl = Egl(surface)
        val gl = Painter()
        val period = 1_000_000_000L / 30
        val t0 = SystemClock.elapsedRealtimeNanos()
        val swapMs = ArrayList<Double>()
        for (i in 0 until frames) {
            if (paced) {
                val due = t0 + i * period
                val now = SystemClock.elapsedRealtimeNanos()
                if (due > now) Thread.sleep((due - now) / 1_000_000, ((due - now) % 1_000_000).toInt())
            }
            gl.draw(w, h, i)
            val pts = i * period
            EGLExt.eglPresentationTimeANDROID(egl.dpy, egl.surf, pts)
            val ts = SystemClock.elapsedRealtimeNanos()
            submit[pts / 1000] = ts
            EGL14.eglSwapBuffers(egl.dpy, egl.surf)
            swapMs.add((SystemClock.elapsedRealtimeNanos() - ts) / 1e6)
        }
        val tSubmitted = SystemClock.elapsedRealtimeNanos()
        codec.signalEndOfInputStream()
        val dl = SystemClock.elapsedRealtimeNanos() + 10_000_000_000L
        while (!done.get() && SystemClock.elapsedRealtimeNanos() < dl) Thread.sleep(5)
        done.set(true); drain.join(1000)
        egl.release(); runCatching { codec.stop() }; codec.release(); surface.release()

        val inFps = frames * 1e9 / (tSubmitted - t0)
        o.put("ok", true)
        o.put("input_fps", Stats.r(inFps, 2))
        o.put("output_frames", outFrames)
        o.put("output_fps_over_run", if (outArrive.size > 1) Stats.r((outArrive.size - 1) * 1e9 / (outArrive.last() - outArrive.first()), 2) else JSONObject.NULL)
        o.put("encode_latency_ms", Stats.summary(outLat, 2))
        o.put("swap_ms", Stats.summary(swapMs, 2))
        o.put("output_intervals", Stats.intervals(outArrive))
        o.put("achieved_bitrate_mbps", Stats.r(outBytes * 8.0 / (frames / 30.0) / 1e6, 2))
        o.put("dropped_frames", frames - outFrames)
        return o
    }

    /** EGL window surface on the codec's input Surface (RECORDABLE config). */
    private class Egl(surface: android.view.Surface) {
        val dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val ctx: android.opengl.EGLContext
        val surf: android.opengl.EGLSurface
        init {
            val v = IntArray(2); EGL14.eglInitialize(dpy, v, 0, v, 1)
            val attr = intArrayOf(EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGLExt.EGL_RECORDABLE_ANDROID, 1, EGL14.EGL_NONE)
            val cfgs = arrayOfNulls<EGLConfig>(1); val n = IntArray(1)
            EGL14.eglChooseConfig(dpy, attr, 0, cfgs, 0, 1, n, 0)
            ctx = EGL14.eglCreateContext(dpy, cfgs[0], EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
            surf = EGL14.eglCreateWindowSurface(dpy, cfgs[0], surface, intArrayOf(EGL14.EGL_NONE), 0)
            EGL14.eglMakeCurrent(dpy, surf, surf, ctx)
        }
        fun release() {
            EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
            EGL14.eglDestroySurface(dpy, surf); EGL14.eglDestroyContext(dpy, ctx); EGL14.eglTerminate(dpy)
        }
    }

    /** Full-screen quad, fragment shader = moving gradient + hash noise. */
    private class Painter {
        private val prog: Int
        private val vb: ByteBuffer = ByteBuffer.allocateDirect(8 * 4).order(ByteOrder.nativeOrder()).apply {
            asFloatBuffer().put(floatArrayOf(-1f, -1f, 1f, -1f, -1f, 1f, 1f, 1f))
        }
        init {
            val vs = """attribute vec2 p; varying vec2 uv; void main(){ uv = p*0.5+0.5; gl_Position = vec4(p,0.,1.); }"""
            val fs = """precision highp float; varying vec2 uv; uniform float t;
                float hash(vec2 q){ return fract(sin(dot(q, vec2(12.9898,78.233)) + t) * 43758.5453); }
                void main(){
                  vec3 g = 0.5 + 0.5*cos(6.2831*(uv.xyx*vec3(1.,2.,3.) + t*0.05 + vec3(0.,0.33,0.67)));
                  float n = hash(floor(gl_FragCoord.xy));
                  gl_FragColor = vec4(mix(g, vec3(n), 0.25), 1.);
                }"""
            prog = GLES20.glCreateProgram()
            for ((type, src) in listOf(GLES20.GL_VERTEX_SHADER to vs, GLES20.GL_FRAGMENT_SHADER to fs)) {
                val s = GLES20.glCreateShader(type); GLES20.glShaderSource(s, src); GLES20.glCompileShader(s); GLES20.glAttachShader(prog, s)
            }
            GLES20.glBindAttribLocation(prog, 0, "p")
            GLES20.glLinkProgram(prog)
        }
        fun draw(w: Int, h: Int, i: Int) {
            GLES20.glViewport(0, 0, w, h)
            GLES20.glUseProgram(prog)
            GLES20.glUniform1f(GLES20.glGetUniformLocation(prog, "t"), i.toFloat())
            vb.position(0)
            GLES20.glVertexAttribPointer(0, 2, GLES20.GL_FLOAT, false, 0, vb)
            GLES20.glEnableVertexAttribArray(0)
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4)
        }
    }
}
