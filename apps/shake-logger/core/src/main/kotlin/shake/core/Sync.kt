package shake.core

import kotlinx.serialization.Serializable
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.sqrt

/** One exchange with the box: sent t1, received there t2, answered t3, back t4. The phone's in ns, the box's in us. */
@Serializable data class Exchange(val boot: Long, val t1: Long, val t2: Long, val t3: Long, val t4: Long) {
    /** Box less phone, microseconds. */
    val offsetUs get() = ((t2 - t1 / 1000.0) + (t3 - t4 / 1000.0)) / 2
    val tripUs get() = (t4 - t1) / 1000.0 - (t3 - t2)
}

/** Phone time and box time, one from the other. */
class ClockMap(val boot: Long, private val a: Double, private val drift: Double, private val at: Long, val worstMs: Double, val kind: String, val used: Set<Int> = emptySet(), val fromNs: Long = Long.MIN_VALUE, val toNs: Long = Long.MAX_VALUE) {
    /** [a]: box less phone at [at], in us; [drift]: how it moves, us per us. */
    fun toBox(ns: Long): Double = ns / 1000.0 + a + drift * ((ns - at) / 1000.0)
    fun toPhone(us: Double): Long {
        val p = (us - a + drift * (at / 1000.0)) / (1 + drift)
        return Math.round(p * 1000)
    }
    val driftPpm get() = drift * 1e6

    companion object {
        /** The phone's own clock, where there is no box. */
        val PHONE = ClockMap(0, 0.0, 0.0, 0, 0.0, "phone")
        /** How well the last match() fitted, for the log: 1 is perfect. */
        var lastScore = 0.0; private set

        /**
         * A line through the exchanges with the shortest round trips. Every boot of the box is a clock of its own.
         * Worst error: half the best round trip and how far the points lie from the line.
         */
        fun fit(all: List<Exchange>, keep: Double): List<ClockMap> = all.withIndex().groupBy { it.value.boot }.map { (boot, list) ->
            val good = list.filter { it.value.tripUs >= 0 }
            if (good.isEmpty()) return@map null
            val limit = Stats.percentile(good.map { it.value.tripUs }.toDoubleArray(), 100 * keep)
            var kept = good.filter { it.value.tripUs <= limit }
            // A line wants some length: from the start and the end alike, or the drift is anybody's guess.
            val n = good.size
            if (n >= 8) {
                val third = good.sortedBy { it.value.t1 }.chunked((n + 2) / 3)
                kept = (kept + third.flatMap { c -> c.sortedBy { it.value.tripUs }.take(max(1, (c.size * keep).toInt())) }).distinct()
            }
            val at = kept.minOf { it.value.t1 }
            val x = kept.map { (it.value.t1 - at) / 1000.0 }.toDoubleArray()
            val y = kept.map { it.value.offsetUs }.toDoubleArray()
            val span = x.maxOrNull()!! - x.minOrNull()!!
            val (a, b) = if (kept.size >= 4 && span > 20e6) Stats.line(x, y) else Stats.median(y) to 0.0
            val scatter = sqrt(x.indices.sumOf { val e = y[it] - a - b * x[it]; e * e } / x.size)
            val worst = kept.minOf { it.value.tripUs } / 2 + scatter
            ClockMap(boot, a, b, at, worst / 1000, "measured", kept.map { it.index }.toSet(), list.minOf { it.value.t1 }, list.maxOf { it.value.t4 })
        }.filterNotNull()

        /**
         * Without the box's clock: slide the car's engine speed along the phone's shake until the firing frequency
         * it gives is where the shake is. Blips make it certain: only one place fits a quick rise and fall. Good
         * for comparing at a given speed, not for telling cylinders apart.
         * @param from, to the stretch of the phone's data to use: the blips and some seconds around them.
         * @return null when no place fits clearly better than the others.
         */
        fun match(a: Axes, from: Int, to: Int, car: Track, cylinders: Int): ClockMap? {
            lastScore = 0.0
            val n = to - from
            if (n < 500 || car.n < 200) return null
            val rate = (n - 1) * 1e9 / (a.t[to - 1] - a.t[from])
            val fire = cylinders / 2.0 / 60
            val win = (0.4 * rate).toInt()
            val pad = Fft.pow2(win * 2)
            val hop = 0.05
            val frames = ((n - win) / rate / hop).toInt()
            if (frames < 60) return null
            // How far each frequency stands out, 20 times a second.
            val shown = Array(frames) { f ->
                val i0 = from + (f * hop * rate).toInt()
                val s = DoubleArray(pad / 2)
                for (k in 0..2) { val x = a.axis(k); val sp = Fft.spectrum(DoubleArray(win) { x[i0 + it].toDouble() }, pad); for (i in s.indices) s[i] += sp[i] * sp[i] }
                for (i in s.indices) s[i] = sqrt(s[i])
                val m = Stats.median(s) + 1e-9
                FloatArray(s.size) { kotlin.math.ln(1 + s[it] / m).toFloat() }
            }
            val bin = rate / pad
            val stepUs = (hop * 1e6).toLong()
            val len = ((car.t[car.n - 1] - car.t[0]) / stepUs).toInt()
            val rpm = DoubleArray(len) { car.at(car.t[0] + it * stepUs, 500_000) }
            fun score(shift: Int): Double {
                var s = 0.0
                var m = 0
                for (f in 0 until frames) {
                    val r = rpm.getOrElse(f + shift) { Double.NaN }
                    if (r.isNaN() || r < 400) continue
                    val x = r * fire / bin
                    val i = x.toInt()
                    if (i + 1 >= shown[f].size) continue
                    s += shown[f][i] * (1 - (x - i)) + shown[f][i + 1] * (x - i)
                    m++
                }
                return if (m < 0.8 * frames) -1.0 else s / m
            }
            val all = DoubleArray(maxOf(0, len - (0.8 * frames).toInt())) { score(it) }
            if (all.isEmpty()) return null
            val best = all.indices.maxByOrNull { all[it] }!!
            val rest = all.filterIndexed { i, v -> abs(i - best) > 40 && v >= 0 }
            val rivals = if (rest.isEmpty()) 0.0 else rest.max()
            val usual = if (rest.size < 50) all[best] * 0.8 else Stats.median(rest.toDoubleArray())
            lastScore = (all[best] - rivals) / (all[best] - usual + 1e-9)
            if (all[best] < 1 || lastScore < 0.15) return null
            // Finely, with the crank's own angle: where the firing order adds up best over short windows.
            val t = DoubleArray(n) { (a.t[from + it] - a.t[from]) / 1000.0 }
            val mean = DoubleArray(3) { k -> var q = 0.0; for (i in from until to) q += a.axis(k)[i]; q / n }
            val base = car.t[0] + best * stepUs + win / rate / 2 * 1e6
            val th = DoubleArray(car.n)
            for (i in 1 until car.n) th[i] = th[i - 1] + car.v[i - 1] * 2 * Math.PI / 60 * (car.t[i] - car.t[i - 1]) / 1e6
            fun fine(us: Double): Double {
                var sum = 0.0
                var c = maxOf(0, car.before(us.toLong()))
                val ang = DoubleArray(n)
                for (i in 0 until n) { val x = us + t[i]; while (c + 2 < car.n && car.t[c + 1] <= x) c++; ang[i] = th[c] + car.v[c] * 2 * Math.PI / 60 * (x - car.t[c]) / 1e6 }
                var w = 0
                while (w + win <= n) {
                    var p = 0.0
                    for (k in 0..2) { val x = a.axis(k); val v = DoubleArray(win) { x[from + w + it] - mean[k] }; val q = Crank.amplitude(DoubleArray(win) { ang[w + it] }, v, 0, win, cylinders / 2.0); p += q * q }
                    sum += sqrt(p)
                    w += win / 2
                }
                return sum
            }
            // The middle of a window is what a frame of the first search stands for.
            var at = base - win / rate / 2 * 1e6
            for (step in listOf(10_000.0, 2_000.0)) { val c = at; at = (-15..15).map { c + it * step }.maxByOrNull { fine(it + 0.0) }!! }
            return ClockMap(0, at - a.t[from] / 1000.0, 0.0, 0, 50.0, "estimated")
        }
    }
}
