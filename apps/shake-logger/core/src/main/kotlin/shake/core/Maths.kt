package shake.core

import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.sqrt

object Stats {
    fun median(v: DoubleArray): Double = percentile(v, 50.0)
    fun percentile(v: DoubleArray, p: Double): Double {
        if (v.isEmpty()) return Double.NaN
        val s = v.sortedArray()
        val x = (s.size - 1) * p / 100
        val i = x.toInt()
        return if (i + 1 < s.size) s[i] + (s[i + 1] - s[i]) * (x - i) else s[i]
    }
    fun mean(v: DoubleArray) = if (v.isEmpty()) Double.NaN else v.sum() / v.size
    fun sd(v: DoubleArray): Double { val m = mean(v); return sqrt(v.sumOf { (it - m) * (it - m) } / v.size) }

    /** The range the median falls in when whole windows are drawn again and again. Always the same draws. */
    fun medianRange(v: DoubleArray, percent: Double, times: Int): Pair<Double, Double> = spread(percent, times) { r -> median(DoubleArray(v.size) { v[r.nextInt(v.size)] }) }
    /** The same for the change from [a] to [b]. */
    fun changeRange(a: DoubleArray, b: DoubleArray, percent: Double, times: Int): Pair<Double, Double> =
        spread(percent, times) { r -> median(DoubleArray(b.size) { b[r.nextInt(b.size)] }) - median(DoubleArray(a.size) { a[r.nextInt(a.size)] }) }
    private fun spread(percent: Double, times: Int, draw: (java.util.Random) -> Double): Pair<Double, Double> {
        val r = java.util.Random(20261231)
        val d = DoubleArray(times) { draw(r) }
        return percentile(d, (100 - percent) / 2) to percentile(d, 100 - (100 - percent) / 2)
    }
    /** Straight line through the points: y = first + second * x. */
    fun line(x: DoubleArray, y: DoubleArray): Pair<Double, Double> {
        val mx = mean(x)
        val my = mean(y)
        var a = 0.0
        var b = 0.0
        for (i in x.indices) { a += (x[i] - mx) * (y[i] - my); b += (x[i] - mx) * (x[i] - mx) }
        val k = if (b > 0) a / b else 0.0
        return my - k * mx to k
    }
    fun correlation(x: DoubleArray, y: DoubleArray): Double {
        val mx = mean(x); val my = mean(y)
        var a = 0.0; var b = 0.0; var c = 0.0
        for (i in x.indices) { val p = x[i] - mx; val q = y[i] - my; a += p * q; b += p * p; c += q * q }
        return if (b > 0 && c > 0) a / sqrt(b * c) else 0.0
    }
}

object Fft {
    /** In place, a power of two long. */
    fun transform(re: DoubleArray, im: DoubleArray) {
        val n = re.size
        require(n > 0 && n and (n - 1) == 0)
        var j = 0
        for (i in 1 until n) {
            var bit = n shr 1
            while (j and bit != 0) { j = j xor bit; bit = bit shr 1 }
            j = j xor bit
            if (i < j) { val a = re[i]; re[i] = re[j]; re[j] = a; val b = im[i]; im[i] = im[j]; im[j] = b }
        }
        var len = 2
        while (len <= n) {
            val ang = -2 * PI / len
            val h = len / 2
            val c = DoubleArray(h) { cos(ang * it) }
            val s = DoubleArray(h) { sin(ang * it) }
            var i = 0
            while (i < n) {
                for (k in 0 until h) {
                    val a = i + k
                    val b = a + h
                    val x = re[b] * c[k] - im[b] * s[k]
                    val y = re[b] * s[k] + im[b] * c[k]
                    re[b] = re[a] - x; im[b] = im[a] - y; re[a] += x; im[a] += y
                }
                i += len
            }
            len = len shl 1
        }
    }
    fun pow2(atLeast: Int): Int { var n = 1; while (n < atLeast) n = n shl 1; return n }

    /**
     * The size of each frequency's swing in evenly sampled values (Hann window, average removed).
     * @return sizes at k * rate / n, n the padded length, up to half the rate.
     */
    fun spectrum(v: DoubleArray, pad: Int = pow2(v.size)): DoubleArray {
        val n = v.size
        val m = v.sum() / n
        val re = DoubleArray(pad)
        val im = DoubleArray(pad)
        var w = 0.0
        for (i in 0 until n) { val h = 0.5 - 0.5 * cos(2 * PI * i / (n - 1)); re[i] = (v[i] - m) * h; w += h }
        transform(re, im)
        return DoubleArray(pad / 2) { 2 * sqrt(re[it] * re[it] + im[it] * im[it]) / w }
    }
    data class Peak(val hz: Double, val size: Double)
    /** The highest peaks, each at least [apart] Hz from a higher one; the place between bins from its neighbours. */
    fun peaks(s: DoubleArray, binHz: Double, count: Int, fromHz: Double = 0.0, toHz: Double = Double.MAX_VALUE, apart: Double = binHz * 3): List<Peak> {
        val out = ArrayList<Peak>()
        val order = (1 until s.size - 1).filter { s[it] >= s[it - 1] && s[it] > s[it + 1] && it * binHz in fromHz..toHz }.sortedByDescending { s[it] }
        for (i in order) {
            val d = s[i - 1] - 2 * s[i] + s[i + 1]
            val f = (i + if (d != 0.0) 0.5 * (s[i - 1] - s[i + 1]) / d else 0.0) * binHz
            if (out.none { kotlin.math.abs(it.hz - f) < apart }) out += Peak(f, s[i])
            if (out.size == count) break
        }
        return out
    }
}

/** Straight-line values between uneven samples, at even times. */
fun evenly(t: DoubleArray, v: DoubleArray, from: Double, step: Double, n: Int): DoubleArray {
    var i = 0
    return DoubleArray(n) { k ->
        val x = from + k * step
        while (i + 2 < t.size && t[i + 1] < x) i++
        if (t.size < 2) v.firstOrNull() ?: 0.0 else { val f = ((x - t[i]) / (t[i + 1] - t[i])).coerceIn(0.0, 1.0); v[i] + (v[i + 1] - v[i]) * f }
    }
}

/** How the phone lay: turns phone axes into car axes (X forward, Y left, Z up). Rows are the car's axes. */
class Rotation(val m: DoubleArray) {
    fun x(a: Float, b: Float, c: Float) = m[0] * a + m[1] * b + m[2] * c
    fun y(a: Float, b: Float, c: Float) = m[3] * a + m[4] * b + m[5] * c
    fun z(a: Float, b: Float, c: Float) = m[6] * a + m[7] * b + m[8] * c

    companion object {
        val NONE = Rotation(doubleArrayOf(0.0, 1.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0))
        /** From gravity as the phone felt it at rest, the phone's top pointing at the front of the car. */
        fun fromGravity(gx: Double, gy: Double, gz: Double): Rotation {
            val g = sqrt(gx * gx + gy * gy + gz * gz)
            if (g < 1) return NONE
            val u = doubleArrayOf(gx / g, gy / g, gz / g)
            // The phone's top (its Y), made level. Standing upright the top is up: then its back shows forward.
            var f = doubleArrayOf(-u[1] * u[0], 1 - u[1] * u[1], -u[1] * u[2])
            var l = sqrt(f.sumOf { it * it })
            if (l < 0.35) { f = doubleArrayOf(u[2] * u[0], u[2] * u[1], u[2] * u[2] - 1); l = sqrt(f.sumOf { it * it }) }
            for (i in 0..2) f[i] /= l
            val y = doubleArrayOf(u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0])
            return Rotation(f + y + u)
        }
        fun angle(a: DoubleArray, b: DoubleArray): Double {
            val d = a.indices.sumOf { a[it] * b[it] } / sqrt(a.sumOf { it * it } * b.sumOf { it * it })
            return Math.toDegrees(kotlin.math.acos(d.coerceIn(-1.0, 1.0)))
        }
    }
}
