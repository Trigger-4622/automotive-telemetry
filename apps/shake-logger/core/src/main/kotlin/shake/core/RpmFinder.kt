package shake.core

import kotlin.math.abs
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.sqrt

/**
 * The engine's speed from the shake alone, for when there is no box: every cylinder that fires pushes, so the
 * firing frequency and its neighbours stand out together. Always labelled an estimate.
 */
object RpmFinder {
    class Result(val rpm: Track, val sure: Double)

    /** @param cylinders four-stroke: cylinders / 2 firings a turn. @return rpm over phone time in us. */
    fun find(a: Axes, cylinders: Int, from: Int = 0, to: Int = a.n, lo: Double = 500.0, hi: Double = 3600.0, hop: Double = 0.25, length: Double = 2.0): Result? {
        if (to - from < 200) return null
        val t0 = a.t[from]
        val span = (a.t[to - 1] - t0) / 1e9
        val rate = (to - from - 1) / span
        if (span < length || rate < 60) return null
        val n = Fft.pow2((length * rate).toInt())
        val win = (length * rate).toInt()
        val pad = n * 2
        val bin = rate / pad
        val fire = cylinders / 2.0
        val top = minOf(hi, rate / 2 / fire * 60 * 0.95)
        val rpms = DoubleArray(((top - lo) / 10).toInt() + 1) { lo + it * 10 }
        val frames = ((span - length) / hop).toInt() + 1
        val times = DoubleArray(to - from) { (a.t[from + it] - t0) / 1e9 }
        val even = Array(3) { k -> evenly(times, DoubleArray(to - from) { a.axis(k)[from + it].toDouble() }, 0.0, 1 / rate, (span * rate).toInt()) }
        val score = Array(frames) { f ->
            val s = DoubleArray(pad / 2)
            val i0 = (f * hop * rate).toInt()
            for (k in 0..2) { val sp = Fft.spectrum(DoubleArray(win) { even[k].getOrElse(i0 + it) { even[k].last() } }, pad); for (i in s.indices) s[i] += sp[i] * sp[i] }
            // Against its own surroundings: a road or a soft panel lifts whole bands.
            val base = DoubleArray(s.size)
            val w = max(3, (6.0 / bin).toInt())
            val c = DoubleArray(s.size + 1)
            for (i in s.indices) c[i + 1] = c[i] + sqrt(s[i])
            for (i in s.indices) { val x = max(0, i - w); val y = minOf(s.size, i + w + 1); base[i] = (c[y] - c[x]) / (y - x) }
            fun line(hz: Double): Double { val i = (hz / bin).toInt(); if (i < 1 || i + 2 >= s.size) return 0.0; val m = maxOf(s[i - 1], s[i], maxOf(s[i + 1], s[i + 2])); return ln(1 + sqrt(m) / (base[i] + 1e-9)) }
            DoubleArray(rpms.size) { r ->
                val f1 = rpms[r] / 60
                // The firing line and its double, half a turn's and the turn's; and nothing should stand between them.
                2.0 * line(f1 * fire) + 0.7 * line(f1 * fire * 2) + 0.5 * line(f1) + 0.5 * line(f1 / 2) + 0.3 * line(f1 * 1.5) - 0.7 * line(f1 * fire * 0.75) - 0.4 * line(f1 * fire * 1.25)
            }
        }
        // The likeliest way through: an engine does not jump.
        val cost = Array(frames) { DoubleArray(rpms.size) }
        val back = Array(frames) { IntArray(rpms.size) }
        cost[0] = score[0].copyOf()
        val reach = max(6, (400 * hop).toInt())                    // 4,000 rpm a second, a blip's rise
        for (f in 1 until frames) for (r in rpms.indices) {
            var best = -1e9
            var at = r
            for (q in max(0, r - reach)..minOf(rpms.size - 1, r + reach)) { val v = cost[f - 1][q] - 0.02 * abs(q - r); if (v > best) { best = v; at = q } }
            cost[f][r] = best + score[f][r]
            back[f][r] = at
        }
        val path = IntArray(frames)
        path[frames - 1] = cost[frames - 1].indices.maxByOrNull { cost[frames - 1][it] }!!
        for (f in frames - 1 downTo 1) path[f - 1] = back[f][path[f]]
        val out = Track(frames)
        var sure = 0.0
        for (f in 0 until frames) {
            out.add(t0 / 1000 + ((f * hop + length / 2) * 1e6).toLong(), rpms[path[f]].toFloat())
            val m = Stats.median(score[f])
            sure += (score[f][path[f]] - m) / (abs(m) + 1)
        }
        return Result(out, sure / frames)
    }
}
