package com.displayxr.camera.stage0

import android.app.Activity
import android.hardware.camera2.CameraManager
import android.os.Build
import android.os.Bundle
import android.util.Log
import android.view.WindowManager
import android.widget.TextView
import org.json.JSONObject
import java.io.File

/**
 * Runs ONE measurement per launch, writes result_<name>.json to the app's external files dir and
 * logs "S0DONE <name>". Driven by tools/stage0_probe/run.sh:
 *
 *   am start -n com.displayxr.camera.stage0/.ProbeActivity --es test pair --es fmt yuv --ei w 1920 --ei h 1440 --es name ...
 *
 * Tests: chars | pair | still_reconfig | still_combo | still_jpeg | focus | encode | mode.
 * mode (ModeTests): --ei w/h (YUV per lens) --ei jw/jh (JPEG per lens, 0 = none) --ei fps --ei secs
 *   --ei stills N --es shot session|reconfig|reconfig_jpeg --ei sfps (still request rate)
 *   --ez torch --es vkeys "name=int,..." --ez sp (rate as a session parameter, default true).
 * Camera tests open only the rear logical camera 4 (lenses 0 + 2); see RearOnly.
 */
class ProbeActivity : Activity() {
    @Volatile private var started = false

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        // Show over the keyguard and keep the screen on while measuring: camera access needs a
        // resumed foreground activity. No system setting is changed.
        setShowWhenLocked(true); setTurnScreenOn(true)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(TextView(this).apply { text = "DisplayXR Camera stage 0 probe"; textSize = 24f })
    }

    override fun onResume() {
        super.onResume()
        if (started) return
        started = true
        val i = intent
        val test = i.getStringExtra("test") ?: "chars"
        val name = i.getStringExtra("name") ?: test
        val w = i.getIntExtra("w", 1920); val h = i.getIntExtra("h", 1440)
        val secs = i.getIntExtra("secs", 10); val reps = i.getIntExtra("reps", 3)
        val fmt = i.getStringExtra("fmt") ?: "yuv"
        val still = i.getStringExtra("still") ?: "jpeg"
        val outDir = getExternalFilesDir(null)!!
        Thread {
            Log.w(TAG, "S0START $name test=$test ${Build.MODEL}")
            val cm = getSystemService(CameraManager::class.java)
            val ct = CameraTests(cm, outDir)
            val r: JSONObject = try {
                when (test) {
                    "chars" -> ct.characteristics()
                    "pair" -> ct.pair(fmt, w, h, secs, i.getLongExtra("exp_ns", 0), i.getIntExtra("iso", 0))
                    "still_reconfig" -> ct.stillReconfig(w, h, reps)
                    "still_combo" -> ct.stillCombo(fmt, w, h, still, reps, stillTemplate = i.getIntExtra("template", 2))
                    "still_jpeg" -> ct.stillJpegOnly(reps)
                    "focus" -> ct.focus(w, h)
                    "mode" -> ModeTests(cm, outDir, name).apply { torch = i.getBooleanExtra("torch", false); stillFps = i.getIntExtra("sfps", 0) }.run(w, h, i.getIntExtra("jw", 0), i.getIntExtra("jh", 0), i.getIntExtra("fps", 30), secs,
                        i.getIntExtra("stills", 0), i.getStringExtra("shot") ?: "session", i.getStringExtra("vkeys") ?: "",
                        i.getBooleanExtra("sp", true), i.getIntExtra("template", 1))
                    "encode" -> EncoderProbe().run(w, h, i.getIntExtra("bitrate", 40_000_000), i.getIntExtra("frames", 300),
                        i.getBooleanExtra("paced", true), i.getStringExtra("codec"))
                    else -> JSONObject().put("error", "unknown test $test")
                }
            } catch (e: Throwable) {
                JSONObject().put("ok", false).put("exception", e.toString())
            }
            File(outDir, "result_$name.json").writeText(r.toString(2))
            Log.w(TAG, "S0DONE $name ok=${r.opt("ok")}")
            runOnUiThread { finish() }
        }.start()
    }
}
