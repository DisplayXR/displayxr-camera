package com.displayxr.camera.stage0

import org.json.JSONObject
import kotlin.math.abs
import kotlin.math.sqrt

/** Small summary statistics, all on Doubles. Empty input gives NaN. */
object Stats {
    fun pct(v: List<Double>, p: Double): Double {
        if (v.isEmpty()) return Double.NaN
        val s = v.sorted()
        val i = ((s.size - 1) * p).let { kotlin.math.round(it).toInt() }
        return s[i.coerceIn(0, s.size - 1)]
    }

    fun mean(v: List<Double>) = if (v.isEmpty()) Double.NaN else v.sum() / v.size
    fun std(v: List<Double>): Double {
        if (v.size < 2) return Double.NaN
        val m = mean(v)
        return sqrt(v.sumOf { (it - m) * (it - m) } / (v.size - 1))
    }

    /** median / p95 / max / n of [v] (already in the unit the caller wants). */
    fun summary(v: List<Double>, digits: Int = 3): JSONObject = JSONObject().apply {
        put("n", v.size)
        put("median", r(pct(v, 0.5), digits))
        put("p95", r(pct(v, 0.95), digits))
        put("max", r(v.maxOrNull() ?: Double.NaN, digits))
        put("min", r(v.minOrNull() ?: Double.NaN, digits))
        put("mean", r(mean(v), digits))
    }

    /**
     * Frame-interval statistics for one stream of timestamps (ns): delivered fps over the span,
     * interval mean/std, worst deviation from the mean, and intervals longer than 1.5x the nominal.
     */
    fun intervals(tsNs: List<Long>, nominalMs: Double = 1000.0 / 30.0): JSONObject {
        val ts = tsNs.sorted()
        val iv = ts.zipWithNext { a, b -> (b - a) / 1e6 }
        val o = JSONObject()
        o.put("frames", ts.size)
        if (ts.size >= 2) o.put("fps", r((ts.size - 1) * 1e9 / (ts.last() - ts.first()), 2))
        o.put("interval_ms_mean", r(mean(iv), 3))
        o.put("interval_ms_std", r(std(iv), 3))
        o.put("interval_ms_max", r(iv.maxOrNull() ?: Double.NaN, 3))
        o.put("interval_ms_min", r(iv.minOrNull() ?: Double.NaN, 3))
        o.put("interval_abs_dev_ms_p95", r(pct(iv.map { abs(it - nominalMs) }, 0.95), 3))
        o.put("long_intervals_gt_1_5x", iv.count { it > 1.5 * nominalMs })
        return o
    }

    fun r(x: Double, d: Int): Any {
        if (x.isNaN() || x.isInfinite()) return JSONObject.NULL
        var m = 1.0; repeat(d) { m *= 10 }
        return kotlin.math.round(x * m) / m
    }
}
