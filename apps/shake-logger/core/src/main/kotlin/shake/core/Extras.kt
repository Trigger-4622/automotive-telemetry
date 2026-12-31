package shake.core

import kotlinx.serialization.Serializable
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

/** What the phone's sensors can tell beyond the orders. Each says what it measured, never what is broken. */
object Extras {
    /* ───── the mount check ───── */
    @Serializable data class Ring(val hz: Double, val knocks: Int, val each: List<Double>, val enough: Boolean)
    /** The frequency the phone's mount rings at after a knock beside it. */
    fun ring(an: Analyzer, a: Axes, from: Int, to: Int, wanted: Int): Ring {
        val rate = a.rate
        val hits = an.spikes(a, from, to).sortedByDescending { it.size }.take(max(wanted, 1) + 3).filter { it.size > 0.6 }
        val each = hits.mapNotNull { h ->
            val i0 = a.from(h.tNs) + max(1, (0.003 * rate).toInt())
            val n = (0.2 * rate).toInt()
            if (i0 + n >= a.n) return@mapNotNull null
            val pad = Fft.pow2(n) * 8
            val sum = DoubleArray(pad / 2)
            // From the knock on, dying away: no window, or the ringing's first and strongest part is lost.
            for (k in 0..2) {
                val x = a.axis(k)
                val m = (i0 until i0 + n).sumOf { x[it].toDouble() } / n
                val re = DoubleArray(pad); val im = DoubleArray(pad)
                for (i in 0 until n) re[i] = x[i0 + i] - m
                Fft.transform(re, im)
                for (i in sum.indices) sum[i] += re[i] * re[i] + im[i] * im[i]
            }
            Fft.peaks(sum, rate / pad, 1, 15.0, rate / 2 * 0.95).firstOrNull()?.hz
        }
        return Ring(Stats.median(each.toDoubleArray()), each.size, each, each.size >= max(1, wanted - 2))
    }

    /* ───── cranking ───── */
    @Serializable data class Crank(val seconds: Double, val rpm: Double, val compressions: Int, /** Size of each place in the firing order against the average, percent. */ val places: List<Double>,
                                   /** Named only when cylinder 1's spark was seen. */ val cylinders: List<Int>, val lowest: Double)
    /**
     * Every compression slows the starter and draws more current: battery voltage dips, and the field around its
     * cable swells. A cylinder that seals badly makes the smaller one.
     * @param dips +1 when a compression lowers the signal (voltage), -1 when it raises it, 0 to find out.
     * @param spark1 times of cylinder 1's sparks, s; empty when there is no pickup: then no cylinder is named.
     */
    fun cranking(t: DoubleArray, v: DoubleArray, cylinders: Int, order: List<Int>, dips: Int = 1, spark1: List<Double> = emptyList()): Crank? {
        if (t.size < 60) return null
        val rate = (t.size - 1) / (t.last() - t.first())
        if (rate < 40) return null
        val n = t.size
        fun smooth(x: DoubleArray, s: Double): DoubleArray { val w = max(0, (s * rate / 2).toInt()); val c = DoubleArray(n + 1); for (i in 0 until n) c[i + 1] = c[i] + x[i]; return DoubleArray(n) { val a = max(0, it - w); val b = min(n, it + w + 1); (c[b] - c[a]) / (b - a) } }
        val e = evenly(t, v, t[0], 1 / rate, n)
        val slow = smooth(e, 0.5)
        val fast = smooth(e, 0.02)
        val x = DoubleArray(n) { fast[it] - slow[it] }
        // Where it cranks: the strongest second of a swing between 3 and 15 a second. Weighed by its pace, or the
        // fall when the starter comes in, slow and large, would win.
        val w = min(n, Fft.pow2(rate.toInt()))
        var best = 0.0; var hz = 0.0
        var i = 0
        while (i + w <= n) { val bin = rate / (w * 4); val sp = Fft.spectrum(x.copyOfRange(i, i + w), w * 4); for (q in sp.indices) sp[q] *= q * bin; val p = Fft.peaks(sp, bin, 1, 3.0, 15.0).firstOrNull(); if (p != null && p.size > best) { best = p.size; hz = p.hz }; i += w / 4 }
        if (hz == 0.0) return null
        // How strongly it swings at that pace, moment by moment, over two swings: the voltage's fall when the
        // starter comes in is no swing, whatever its size. Then the longest stretch of it.
        val two = (2 / hz * rate).toInt()
        val cr = DoubleArray(n + 1); val ci = DoubleArray(n + 1)
        for (k in 0 until n) { val w0 = 2 * PI * hz * k / rate; cr[k + 1] = cr[k] + x[k] * kotlin.math.cos(w0); ci[k + 1] = ci[k] + x[k] * kotlin.math.sin(w0) }
        val env = DoubleArray(n) { k -> val p = max(0, k - two / 2); val q = min(n, k + two / 2 + 1); val r0 = (cr[q] - cr[p]) / (q - p); val i0 = (ci[q] - ci[p]) / (q - p); sqrt(r0 * r0 + i0 * i0) }
        val limit = 0.5 * Stats.median(env.filter { it > 0.3 * env.max() }.toDoubleArray())
        var a = 0; var b = -1; var open = -1
        for (k in 0..n) { val on = k < n && env[k] > limit; if (on && open < 0) open = k; if (!on && open >= 0) { if (k - open > b - a) { a = open; b = k - 1 }; open = -1 } }
        // Its pace again, from all of that stretch.
        if (b - a > rate / 2) Fft.peaks(Fft.spectrum(x.copyOfRange(a, b + 1), Fft.pow2(b - a) * 4), rate / (Fft.pow2(b - a) * 4), 1, 0.6 * hz, 1.6 * hz).firstOrNull()?.let { hz = it.hz }
        val sign = if (dips != 0) dips.toDouble() else 1.0
        val y = DoubleArray(n) { sign * x[it] }
        val apart = (0.6 / hz * rate).toInt()
        val lows = ArrayList<Int>()
        for (k in max(a, 1)..min(b, n - 2)) if (y[k] <= y[k - 1] && y[k] < y[k + 1] && y[k] < 0) {
            if (lows.isNotEmpty() && k - lows.last() < apart) { if (y[k] < y[lows.last()]) lows[lows.size - 1] = k } else lows += k
        }
        // A normal start is over in a second: every cylinder once is enough, and several starts are laid together.
        if (lows.size < cylinders + 2) return null
        // The size of each: from the highs either side down to it, in the signal itself.
        data class Dip(val at: Int, val place: Int, val size: Double)
        val out = ArrayList<Dip>()
        var place = 0
        for (k in 1 until lows.size - 1) {
            val gap = (lows[k] - lows[k - 1]) / rate * hz
            place += max(1, Math.round(gap).toInt())                  // one that was missed keeps its place
            val hiA = (lows[k - 1]..lows[k]).maxOf { sign * fast[it] }
            val hiB = (lows[k]..lows[k + 1]).maxOf { sign * fast[it] }
            out += Dip(lows[k], place, (hiA + hiB) / 2 - sign * fast[lows[k]])
        }
        val mean = out.map { it.size }.average()
        val by = (0 until cylinders).map { p -> Stats.median(out.filter { it.place % cylinders == p }.map { it.size }.toDoubleArray()) }
        val pct = by.map { 100 * (it / mean - 1) }
        var names = emptyList<Int>()
        if (spark1.isNotEmpty() && order.size == cylinders) {
            // Which place is cylinder 1's: where its sparks fall beside a dip, most of the time.
            val votes = IntArray(cylinders)
            for (s in spark1) { val at = ((s - t[0]) * rate); out.minByOrNull { abs(it.at - at) }?.let { if (abs(it.at - at) / rate * hz < 0.5) votes[it.place % cylinders]++ } }
            val one = votes.indices.maxByOrNull { votes[it] }!!
            if (votes[one] >= 2 && votes[one] > 0.7 * votes.sum()) names = (0 until cylinders).map { p -> order[Math.floorMod(p - one, cylinders)] }
        }
        val pace = if (place > 0) (place - (out.first().place)) / ((out.last().at - out.first().at) / rate) else hz
        return Crank((b - a) / rate, pace * 60 * 2 / cylinders, out.size, pct, names, pct.filter { !it.isNaN() }.minOrNull() ?: Double.NaN)
    }
    /** Several starts laid over each other, cylinder by cylinder; only starts whose cylinders are known. */
    fun manyStarts(all: List<Crank>): Map<Int, Double> = all.filter { it.cylinders.isNotEmpty() }.flatMap { c -> c.cylinders.zip(c.places) }.groupBy({ it.first }, { it.second }).mapValues { Stats.median(it.value.toDoubleArray()) }.toSortedMap()

    /** The phone's magnetometer beside the battery cable, as one signal: along the way it moved most. */
    fun field(m: Axes, from: Int, to: Int): Pair<DoubleArray, DoubleArray> {
        val n = to - from
        val mean = DoubleArray(3) { k -> (from until to).sumOf { m.axis(k)[it].toDouble() } / n }
        val s = Array(3) { i -> DoubleArray(3) { j -> (from until to).sumOf { (m.axis(i)[it] - mean[i]) * (m.axis(j)[it] - mean[j]) } } }
        var v = doubleArrayOf(1.0, 0.7, 0.4)
        repeat(60) { val w = DoubleArray(3) { i -> (0..2).sumOf { s[i][it] * v[it] } }; val l = sqrt(w.sumOf { it * it }); if (l > 0) v = DoubleArray(3) { w[it] / l } }
        return DoubleArray(n) { (m.t[from + it] - m.t[from]) / 1e9 } to DoubleArray(n) { i -> (0..2).sumOf { (m.axis(it)[from + i] - mean[it]) * v[it] } }
    }

    /* ───── bounce ───── */
    @Serializable data class Bounce(val corner: String, val hz: Double, val damping: Double, val swings: Int)
    /** How a corner comes to rest after it is pushed and let go: how often a second, and how much each swing loses. */
    fun bounce(a: Axes, rot: Rotation, from: Int, to: Int, corner: String): Bounce? {
        val n = to - from
        if (n < 200) return null
        val rate = (n - 1) * 1e9 / (a.t[to - 1] - a.t[from])
        val z = DoubleArray(n) { val i = from + it; rot.z(a.x[i], a.y[i], a.z[i]) }
        val m = z.average()
        val w = max(1, (0.08 * rate).toInt())
        val c = DoubleArray(n + 1); for (i in 0 until n) c[i + 1] = c[i] + z[i] - m
        val s = DoubleArray(n) { val p = max(0, it - w); val e = min(n, it + w + 1); (c[e] - c[p]) / (e - p) }
        val turns = ArrayList<Pair<Int, Double>>()
        for (i in 1 until n - 1) if ((s[i] >= s[i - 1] && s[i] > s[i + 1] || s[i] <= s[i - 1] && s[i] < s[i + 1])) {
            if (turns.isNotEmpty() && (s[i] > 0) == (turns.last().second > 0)) { if (abs(s[i]) > abs(turns.last().second)) turns[turns.size - 1] = i to s[i] } else turns += i to s[i]
        }
        if (turns.size < 3) return null
        val top = turns.maxOf { abs(it.second) }
        if (top < 0.15) return null
        // The last strong one is the letting go; what follows is the car's own.
        val go = turns.indexOfLast { abs(it.second) > 0.7 * top }
        val after = turns.drop(go).takeWhile { abs(it.second) > max(0.06 * top, 0.02) }
        if (after.size < 2) return Bounce(corner, Double.NaN, 1.0, 0)
        val half = (after.last().first - after.first().first) / rate / (after.size - 1)
        val d = ln(abs(after.first().second) / abs(after.last().second)) / (after.size - 1)             // per half swing
        return Bounce(corner, 0.5 / half, d / sqrt(PI * PI + d * d), after.size - 1)
    }

    /* ───── things that turn over at a moment ───── */
    @Serializable data class Engagement(val from: String, val to: String, val thump: Double, val settleS: Double, val turbineS: Double)
    /** Test E3: what follows each move of the lever while standing. */
    fun engagements(an: Analyzer): List<Engagement> {
        val car = an.r.car ?: return emptyList()
        val lever = car.tracks["lever"] ?: return emptyList()
        val names = an.gears.associate { it.second to it.first }
        val out = ArrayList<Engagement>()
        for (i in 1 until lever.n) if (lever.v[i] != lever.v[i - 1]) {
            val t = lever.t[i]
            if ((car.at("speed", t, 500_000)) > 0.5 || car.at("rpm", t, 500_000) < 400) continue
            var thump = Double.NaN; var settle = Double.NaN
            val a = an.r.accel; val clock = an.r.clock
            if (a != null && clock != null) {
                val f = a.from(clock.toPhone(t.toDouble())); val e = a.from(clock.toPhone(t + 2_500_000.0)); val b = a.from(clock.toPhone(t - 2_000_000.0))
                if (e - f > 100 && f - b > 100) {
                    fun level(p: Int, q: Int): Double { var s = 0.0; for (k in 0..2) { val x = a.axis(k); var m = 0.0; for (j in p until q) m += x[j]; m /= (q - p); for (j in p until q) s += (x[j] - m) * (x[j] - m) }; return sqrt(s / (q - p)) }
                    val before = level(b, f)
                    val m = DoubleArray(3) { k -> (b until f).sumOf { a.axis(k)[it].toDouble() } / (f - b) }
                    thump = (f until e).maxOf { j -> sqrt((0..2).sumOf { val d = a.axis(it)[j] - m[it]; d * d }) }
                    val w = (0.2 * a.rate).toInt()
                    var j = e - w; while (j > f && level(j, j + w) < 1.5 * before + 0.02) j -= w / 2
                    settle = max(0.0, (a.t[j + w / 2] - a.t[f]) / 1e9)
                }
            }
            val tr = car.tracks["turbine"]
            var turbine = Double.NaN
            if (tr != null) { val r0 = tr.at(t, 500_000); var j = tr.before(t); while (j in 0 until tr.n && tr.t[j] < t + 4_000_000) { if (r0 > 300 && tr.v[j] < 0.5 * r0) { turbine = (tr.t[j] - t) / 1e6; break }; j++ } }
            out += Engagement(names[lever.v[i - 1].toInt()] ?: "?", names[lever.v[i].toInt()] ?: "?", thump, settle, turbine)
        }
        return out
    }

    @Serializable data class LoadStep(val what: String, val on: Boolean, /** The furthest idle went in the first two seconds, rpm. */ val drop: Double, /** Until it stood at its new level. */ val recoverS: Double, val gear: String, /** The new level less the old one. */ val level: Double = Double.NaN)
    /** Test E4: what a consumer switched on or off does to the idle. */
    fun loadSteps(an: Analyzer): List<LoadStep> {
        val car = an.r.car ?: return emptyList()
        val names = an.gears.associate { it.second to it.first }
        val rpm = car.tracks["rpm"] ?: return emptyList()
        fun mean(a: Long, b: Long): Double { var s = 0.0; var m = 0; var i = max(0, rpm.before(a)); while (i < rpm.n && rpm.t[i] <= b) { s += rpm.v[i]; m++; i++ }; return if (m > 0) s / m else Double.NaN }
        val out = ArrayList<Pair<Long, LoadStep>>()
        for (key in listOf("lowBeam", "defogger", "blower", "ac", "compressor")) { val tr = car.tracks[key] ?: continue
            for (i in 1 until tr.n) if ((tr.v[i] > 0) != (tr.v[i - 1] > 0)) {
                val t = tr.t[i]
                if (car.at("speed", t, 500_000) > 0.5 || !(mean(t - 2_000_000, t) in 400.0..1200.0)) continue
                // Pulling away right after is no answer to the load.
                if ((1..12).any { !(car.at("speed", t + it * 500_000L, 500_000) < 0.5) || car.at("rpm", t + it * 500_000L, 500_000) !in 400.0..1200.0 }) continue
                val base = mean(t - 3_000_000, t - 100_000)
                val points = (0..58).map { mean(t + it * 100_000L, t + it * 100_000L + 200_000L) }
                val level = mean(t + 4_500_000, t + 6_000_000)
                val far = points.take(20).maxByOrNull { abs(it - base) } ?: continue
                val from = points.indexOf(far)
                val back = points.drop(from).indexOfFirst { abs(it - level) < 12 }
                out += t to LoadStep(key, tr.v[i] > 0, far - base, if (back >= 0) (from + back) * 0.1 else Double.NaN, names[car.at("lever", t, 500_000).let { if (it.isNaN()) -1 else it.toInt() }] ?: "?", level - base)
            }
        }
        return out.sortedBy { it.first }.map { it.second }
    }

    @Serializable data class Release(val speed: Double, val rpm: Double, val braking: Boolean)
    /** Where the converter lets go while slowing down. */
    fun releases(an: Analyzer): List<Release> {
        val car = an.r.car ?: return emptyList()
        val l = car.tracks["lock"] ?: return emptyList()
        val locked = an.r.cfg.car.lockLocked.toFloat()
        val out = ArrayList<Release>()
        for (i in 1 until l.n) if (l.v[i - 1] == locked && l.v[i] != locked) {
            val v = car.at("speed", l.t[i], 500_000)
            if (v < 60 && v < car.at("speed", l.t[i] - 2_000_000, 500_000)) out += Release(v, car.at("rpm", l.t[i], 500_000), car.at("brake", l.t[i], 500_000) == 1.0)
        }
        return out
    }

    @Serializable data class Start(val tUs: Long, val crankS: Double, val crankRpm: Double, val firstPeak: Double, val coolant: Double, val outside: Double, val rpmAfter10s: Double, val hoursSince: Double = Double.NaN)
    /** Test E1: every start in the recording. */
    fun starts(car: CarData): List<Start> {
        val r = car.tracks["rpm"] ?: return emptyList()
        val out = ArrayList<Start>()
        var i = 0
        while (i < r.n) {
            // From standing: the first turn of the starter, until it runs by itself or gives up.
            while (i < r.n && r.v[i] >= 30) i++
            while (i < r.n && r.v[i] < 30) i++
            if (i == 0 || i >= r.n) break
            val began = i
            while (i < r.n && r.v[i] >= 30 && r.v[i] < 500) i++
            if (i >= r.n || r.v[i] < 30 || r.v[began] > 450) continue
            val t0 = r.t[began]
            val t1 = r.t[i]
            val speeds = (began until i).map { r.v[it].toDouble() }.filter { it in 60.0..400.0 }
            var peak = 0.0
            var j = i
            while (j < r.n && r.t[j] < t1 + 5_000_000) { peak = max(peak, r.v[j].toDouble()); j++ }
            out += Start(t1, (t1 - t0) / 1e6, Stats.median(speeds.toDoubleArray()), peak, car.at("coolant", t1 + 1_000_000, 3_000_000), car.at("outside", t1 + 3_000_000, 5_000_000), r.at(t1 + 10_000_000, 1_000_000))
        }
        return out
    }

    /* ───── the wheels while braking ───── */
    @Serializable data class Judder(val speed: Double, val windows: Int, val turn: Double, val twice: Double, val beside: Double)
    fun judder(an: Analyzer): List<Judder> {
        val sh = an.shake ?: return emptyList()
        val k = an.crank!!
        val sp = an.grid("speed"); val br = an.grid("brake")
        val ok = BooleanArray(k.n) { sp[it] > 12 && br[it] == 1f }
        val len = 1.0
        val roll = an.r.cfg.car.rollMetres
        fun hz(t: Double) = sp[k.index(t).coerceIn(0, k.n - 1)].toDouble().let { if (it.isNaN()) 0.0 else it / 3.6 / roll }
        val g = Math.round(len * 1e6 / k.step).toInt()
        return an.find(ok, len).toList().mapNotNull { w ->
            val s = sh.first(k.time(w).toDouble()); val e = sh.first(k.time(w) + len * 1e6)
            if (e - s < 60) null else Judder((w until w + g).map { sp[it].toDouble() }.filter { !it.isNaN() }.average(), 1, sh.atHz(s, e, ::hz), sh.atHz(s, e) { 2 * hz(it) }, listOf(1.5, 2.5).map { f -> sh.atHz(s, e) { f * hz(it) } }.average())
        }.groupBy { (it.speed / 20).toInt() * 20 + 10 }.toSortedMap().map { (v, w) -> Judder(v.toDouble(), w.size, Stats.median(w.map { it.turn }.toDoubleArray()), Stats.median(w.map { it.twice }.toDoubleArray()), Stats.median(w.map { it.beside }.toDoubleArray())) }
    }

    /** Height over time from the barometer, metres; and the road's slope with the car's speed. */
    fun height(p: Track): Track { val out = Track(p.n + 1); if (p.n == 0) return out; val p0 = p.v[0].toDouble(); for (i in 0 until p.n) out.add(p.t[i], (44330 * (1 - Math.pow(p.v[i] / p0, 0.1903))).toFloat()); return out }
}
