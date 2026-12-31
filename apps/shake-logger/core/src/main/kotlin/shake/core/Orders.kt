package shake.core

import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * The crank's angle over time, on an even grid.
 *
 * THE WINDOW RULE. Engine speed is held at its last value on a grid of [AnalysisConfig.gridMs] (10 ms: the
 * car sends it that often), and so is every other value. The angle is the running sum of speed on that grid.
 * A window is a whole number of grid steps; the search starts at the first step and moves on by
 * [AnalysisConfig.windowStepS] until the state holds in at least [AnalysisConfig.windowFraction] of the window's
 * steps, takes it, and goes on right behind it, so no two overlap.
 */
class Crank(rpm: Track, val t0: Long, end: Long, private val cfg: AnalysisConfig) {
    val step = cfg.gridMs * 1000
    val n = max(0, ((end - t0) / step).toInt())
    val rpm = DoubleArray(n)
    val theta = DoubleArray(n)
    /** Known: the last value is no older than the limit. */
    val known = BooleanArray(n)
    /** Engine speed less its mean over one engine cycle, two full turns centred on each step. */
    val ripple: DoubleArray

    init {
        var i = -1
        val w = 2 * PI / 60 * step / 1e6
        for (k in 0 until n) {
            val t = t0 + (k * step).toLong()
            while (i + 1 < rpm.n && rpm.t[i + 1] <= t) i++
            if (i >= 0) { this.rpm[k] = rpm.v[i].toDouble(); known[k] = t - rpm.t[i] <= cfg.holdMs * 1000 }
            if (k > 0) theta[k] = theta[k - 1] + this.rpm[k - 1] * w
        }
        ripple = lessCycleMean(theta, this.rpm, n)
    }
    fun time(k: Int) = t0 + (k * step).toLong()
    fun index(t: Double) = ((t - t0) / step).toInt()
    fun angle(t: Double): Double {
        val x = (t - t0) / step
        val k = x.toInt()
        if (x < 0) return 0.0
        if (k + 1 >= n) return if (n == 0) 0.0 else theta[n - 1]
        return theta[k] + (theta[k + 1] - theta[k]) * (x - k)
    }
    fun meanRpm(k0: Int, k1: Int): Double { var s = 0.0; for (k in k0 until k1) s += rpm[k]; return s / (k1 - k0) }

    companion object {
        fun lessCycleMean(theta: DoubleArray, v: DoubleArray, n: Int): DoubleArray {
            val sum = DoubleArray(n + 1)
            for (i in 0 until n) sum[i + 1] = sum[i] + v[i]
            var lo = 0
            var hi = 0
            return DoubleArray(n) { i ->
                while (lo < n && theta[lo] < theta[i] - 2 * PI) lo++
                while (hi < n && theta[hi] <= theta[i] + 2 * PI) hi++
                // Standing still the angle does not move: an average over everything would be none.
                if (hi - lo < 1) 0.0 else v[i] - (sum[hi] - sum[lo]) / (hi - lo)
            }
        }
        /** A_n = | 2/N * sum x e^(-j n theta) | over samples from..to. */
        fun amplitude(theta: DoubleArray, x: DoubleArray, from: Int, to: Int, order: Double): Double {
            var re = 0.0
            var im = 0.0
            for (i in from until to) { val a = order * theta[i]; re += x[i] * cos(a); im -= x[i] * sin(a) }
            return 2 * sqrt(re * re + im * im) / (to - from)
        }
    }
}

/** The body's shake along the car's axes, each sample with its crank angle and less its mean over an engine cycle. */
class Shake(private val a: Axes, private val rot: Rotation, val map: ClockMap, crank: Crank, val from: Int = 0, to: Int = a.n) {
    val n = to - from
    val t = DoubleArray(n) { map.toBox(a.t[from + it]) }
    private val theta = DoubleArray(n) { crank.angle(t[it]) }
    /** Along X, Y or Z of the car as it was felt, with gravity in it. */
    fun raw(axis: Int, i: Int): Double { val k = from + i; return when (axis) { 0 -> rot.x(a.x[k], a.y[k], a.z[k]); 1 -> rot.y(a.x[k], a.y[k], a.z[k]); else -> rot.z(a.x[k], a.y[k], a.z[k]) } }
    /** Less the mean over an engine cycle. An hour of three axes: held small. */
    val axes: Array<FloatArray> = Array(3) { q -> FloatArray(n).also { out ->
        var lo = 0; var hi = 0; var sum = 0.0
        for (i in 0 until n) {
            while (hi < n && theta[hi] <= theta[i] + 2 * PI) sum += raw(q, hi++)
            while (lo < n && theta[lo] < theta[i] - 2 * PI) sum -= raw(q, lo++)
            out[i] = (raw(q, i) - sum / (hi - lo)).toFloat()
        }
    } }
    fun first(at: Double): Int { var lo = 0; var hi = n; while (lo < hi) { val m = lo + hi ushr 1; if (t[m] < at) lo = m + 1 else hi = m }; return lo }
    fun size(axis: Int, from: Int, to: Int, order: Double): Double {
        val x = axes[axis]
        var re = 0.0; var im = 0.0
        for (i in from until to) { val w = order * theta[i]; re += x[i] * cos(w); im -= x[i] * sin(w) }
        return 2 * sqrt(re * re + im * im) / (to - from)
    }
    /** All three axes together. */
    fun size(from: Int, to: Int, order: Double): Double { var s = 0.0; for (k in 0..2) { val a = size(k, from, to, order); s += a * a }; return sqrt(s) }
    /** ...at a frequency instead of an order: for the wheels. */
    fun atHz(from: Int, to: Int, hz: (Double) -> Double): Double {
        // The angle of something else that turns, summed over the window.
        val ang = DoubleArray(to - from)
        for (i in 1 until ang.size) ang[i] = ang[i - 1] + 2 * PI * hz(t[from + i]) * (t[from + i] - t[from + i - 1]) / 1e6
        var s = 0.0
        for (k in 0..2) { val x = DoubleArray(ang.size) { raw(k, from + it) }; val m = x.average(); for (i in x.indices) x[i] -= m; val a = Crank.amplitude(ang, x, 0, x.size, 1.0); s += a * a }
        return sqrt(s)
    }
}

object Windows {
    /** The window rule above. @return the grid step each window begins at. */
    fun find(ok: BooleanArray, length: Int, fraction: Double, step: Int): IntArray {
        val sum = IntArray(ok.size + 1)
        for (i in ok.indices) sum[i + 1] = sum[i] + if (ok[i]) 1 else 0
        val out = ArrayList<Int>()
        var k = 0
        while (k + length <= ok.size) if (sum[k + length] - sum[k] >= fraction * length) { out += k; k += length } else k += step
        return out.toIntArray()
    }
}
