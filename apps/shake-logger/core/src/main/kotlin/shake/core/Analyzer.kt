package shake.core

import kotlinx.serialization.Serializable
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sqrt

/** All that was recorded in a session, as the analysis takes it. Any part may be missing. */
class Recorded(
    val cfg: Config, val accel: Axes? = null, val gyro: Axes? = null, val magnet: Axes? = null, val pressure: Track? = null, val gps: Track? = null,
    val car: CarData? = null, val clock: ClockMap? = null, val segments: List<Segment> = emptyList(), val markers: List<Marker> = emptyList(), val rotation: Rotation = Rotation.NONE,
    val placed: List<Placed> = emptyList(),
)

@Serializable data class OrderStat(val order: Double, val size: Double, val floor: Double, val lo: Double, val hi: Double, val real: Boolean)

/** One window that qualified, with everything measured in it. */
@Serializable class Win(val kind: String, val tUs: Long, val seconds: Double, val rpm: Double, val load: Double, val gear: String, val ac: Boolean, val place: String, val test: String,
                        /** Shake at each order, all axes together, m/s²; and the floor beside it. */
                        val shake: DoubleArray, val floor: DoubleArray, val axes: List<DoubleArray>, val ripple: Double, val rippleFloor: Double)

@Serializable data class GearRow(val gear: String, val ac: Boolean, val place: String, val rpm: Double, val windows: Int, val seconds: Double, val shake: List<OrderStat>, val engine: OrderStat?,
                                 /** The same for the windows whose speed another gear also reached (within matchRpm of P, or of the first gear there is). */
                                 val matched: Int = 0, val matchedShake: List<OrderStat> = emptyList(), val matchedEngine: OrderStat? = null,
                                 /** What the slow sweep in P shook at this gear's speed: a slower idle shakes differently by itself. */
                                 val sweepAtSameRpm: List<Double> = emptyList())
@Serializable data class CurvePoint(val rpm: Double, val windows: Int, val seconds: Double, val shake: List<OrderStat>, val engine: OrderStat?, val passThrough: Double, val passLo: Double, val passHi: Double)
@Serializable data class Curve(val kind: String, val points: List<CurvePoint>)
@Serializable class HeatMap(val rpmStep: Double, val rpms: List<Double>, val hzStep: Double, val hz: Int, val size: List<List<Double>>, val seconds: List<Double>, val wheelHz: List<Double>)
@Serializable data class Spike(val tNs: Long, val size: Double, val axis: String, val ms: Double)
@Serializable data class MarkerResult(val tNs: Long, val source: String, val said: String, val kind: String, val order: Double, val size: Double, val floor: Double, val spikes: List<Spike>, val rpm: Double, val speed: Double)
@Serializable data class WheelLine(val speed: Double, val windows: Int, val hz: Double, val turn: Double, val twice: Double, val beside: Double)
@Serializable data class Change(val what: String, val order: Double, val before: Double, val after: Double, val change: Double, val lo: Double, val hi: Double, val clear: Boolean, val windowsBefore: Int, val windowsAfter: Int)

/** The answers of one session. */
@Serializable data class Results(
    val sync: String, val syncWorstMs: Double, val rpmFrom: String, val idleSeconds: Double, val gears: List<GearRow>, val curves: List<Curve>,
    val heat: HeatMap?, val markers: List<MarkerResult>, val wheels: List<WheelLine>, val windows: List<Win>, val road: Double, val notes: List<String>,
)

class Analyzer(val r: Recorded) {
    private val c = r.cfg.analysis
    private val car = r.cfg.car
    private val hold = (c.holdMs * 1000).toLong()
    /** Engine speed from the car, or an estimate from the shake (then all times are the phone's). */
    val rpmFrom: String
    val clock: ClockMap
    val crank: Crank?
    private val data: CarData?
    private val cache = HashMap<String, FloatArray>()

    init {
        val measured = r.car?.tracks?.get("rpm")
        if (r.car != null && measured != null && measured.n > 10) {
            data = r.car
            rpmFrom = "car"
            clock = r.clock ?: ClockMap.PHONE
            crank = Crank(measured, measured.t[0], measured.t[measured.n - 1], c)
        } else {
            data = null
            clock = ClockMap.PHONE
            val found = r.accel?.let { RpmFinder.find(it, car.cylinders) }?.takeIf { it.sure > 0.6 }
            rpmFrom = if (found != null) "estimate" else "none"
            val step = (c.gridMs * 1000).toLong()
            // Straight lines between the estimates, on the grid.
            crank = found?.rpm?.let { e -> val fine = Track(); var t = e.t[0]; var i = 0
                while (t < e.t[e.n - 1]) { while (i + 2 < e.n && e.t[i + 1] <= t) i++; val f = (t - e.t[i]).toDouble() / (e.t[i + 1] - e.t[i]); fine.add(t, (e.v[i] + (e.v[i + 1] - e.v[i]) * f).toFloat()); t += step }
                Crank(fine, fine.t[0], fine.t[fine.n - 1], c) }
        }
    }

    val shake: Shake? by lazy {
        val a = r.accel ?: return@lazy null
        val k = crank ?: return@lazy null
        if (data != null && r.clock == null) return@lazy null
        val from = a.from(clock.toPhone(k.t0.toDouble()))
        val to = a.from(clock.toPhone(k.time(max(0, k.n - 1)).toDouble()))
        if (to - from < 50) null else Shake(a, r.rotation, clock, k, from, to)
    }

    /** A value of the car's on the grid; NaN where it is not known. */
    fun grid(key: String): FloatArray = cache.getOrPut(key) {
        val k = crank!!
        if (key == "rpm") return@getOrPut FloatArray(k.n) { if (k.known[it]) k.rpm[it].toFloat() else Float.NaN }
        val d = data ?: return@getOrPut FloatArray(k.n) { Float.NaN }
        car.ratios.firstOrNull { it.key == key }?.let { q -> val a = grid(q.over); val b = grid(q.under); return@getOrPut FloatArray(k.n) { if (b[it] > 0) a[it] / b[it] else Float.NaN } }
        val tr = d.tracks[key] ?: d.asked[key] ?: return@getOrPut FloatArray(k.n) { Float.NaN }
        val h = if (d.tracks[key] != null) hold else 12_000_000
        var i = -1
        FloatArray(k.n) { val t = k.time(it); while (i + 1 < tr.n && tr.t[i + 1] <= t) i++; if (i >= 0 && t - tr.t[i] <= h) tr.v[i] else Float.NaN }
    }
    fun mask(conds: List<Cond>): BooleanArray {
        val g = conds.map { it to grid(it.signal) }
        return BooleanArray(crank!!.n) { k -> crank.known[k] && g.all { (cond, v) -> cond.holds(v[k].toDouble()) } }
    }
    fun find(ok: BooleanArray, seconds: Double): IntArray {
        val k = crank!!
        return Windows.find(ok, (seconds * 1e6 / k.step).roundToInt(), c.windowFraction, max(1, (c.windowStepS * 1e6 / k.step).roundToInt()))
    }

    /** The engine's own unevenness, order by order, over the windows where [conds] hold: engine speed alone, no phone needed. */
    fun engineRipple(conds: List<Cond>, seconds: Double, order: Double = 0.5): Pair<OrderStat, Int>? {
        val k = crank ?: return null
        val len = (seconds * 1e6 / k.step).roundToInt()
        val w = find(mask(conds), seconds)
        if (w.isEmpty()) return null
        return stat(order, w.map { Crank.amplitude(k.theta, k.ripple, it, it + len, order) }, w.map { s -> c.floorOffsets.map { o -> Crank.amplitude(k.theta, k.ripple, s, s + len, order + o) }.average() }) to w.size
    }

    private fun stat(order: Double, sizes: List<Double>, floors: List<Double>): OrderStat {
        val v = sizes.toDoubleArray()
        val m = Stats.median(v)
        val f = Stats.median(floors.toDoubleArray())
        val (lo, hi) = if (v.size >= 2) Stats.medianRange(v, c.rangePercent, c.resamples) else m to m
        return OrderStat(order, m, f, lo, hi, m >= c.realTimesFloor * f && v.size >= c.minWindows)
    }

    val lockedCond get() = Cond("lock", "=", car.lockLocked.toDouble())
    fun idleConds(lever: Int) = listOf(Cond("speed", "<", c.idleSpeedMax), Cond("coolant", ">=", c.warmC), Cond("rpm", "in", c.idleRpmLo, c.idleRpmHi), Cond("fuel", ">", c.fuelMin), Cond("lever", "=", lever.toDouble()))
    fun pullConds(lo: Double, hi: Double) = listOf(lockedCond, Cond("load", "in", c.pullLoadLo, c.pullLoadHi), Cond("rpm", "in", lo, hi))
    fun lightConds(lo: Double, hi: Double) = listOf(lockedCond, Cond("load", "in", c.lightLoadLo, c.lightLoadHi), Cond("fuel", ">", c.fuelMin), Cond("rpm", "in", lo, hi))
    val gears = listOf("P" to car.leverP, "R" to car.leverR, "N" to car.leverN, "D" to car.leverD)

    private fun segmentAt(us: Double): Segment? { val ns = clock.toPhone(us); return r.segments.lastOrNull { ns in it.startNs..it.endNs } }

    private fun placeAt(us: Double): String { val ns = clock.toPhone(us); return r.placed.lastOrNull { it.tNs <= ns }?.place.orEmpty() }

    private fun window(kind: String, k0: Int, len: Int, gear: String?): Win? {
        val k = crank!!
        val sh = shake
        val t0 = k.time(k0)
        val s = sh?.first(t0.toDouble()) ?: 0
        val e = sh?.first(t0 + len * k.step) ?: 0
        val orders = c.orders
        val enough = sh != null && e - s > 0.8 * len * k.step / 1e6 * (r.accel?.rate ?: 0.0) && e - s > 40
        val axes = if (enough) (0..2).map { a -> DoubleArray(orders.size) { sh.size(a, s, e, orders[it]) } } else emptyList()
        val sizes = if (enough) DoubleArray(orders.size) { o -> sqrt(axes.sumOf { it[o] * it[o] }) } else DoubleArray(0)
        val floors = if (enough) DoubleArray(orders.size) { o -> c.floorOffsets.map { d -> sh.size(s, e, orders[o] + d) }.average() } else DoubleArray(0)
        val seg = segmentAt(t0 + len * k.step / 2)
        val ripple = if (rpmFrom == "car") Crank.amplitude(k.theta, k.ripple, k0, k0 + len, 0.5) else Double.NaN
        val rf = if (rpmFrom == "car") c.floorOffsets.map { Crank.amplitude(k.theta, k.ripple, k0, k0 + len, 0.5 + it) }.average() else Double.NaN
        val load = grid("load").let { g -> var q = 0.0; var m = 0; for (i in k0 until k0 + len) if (!g[i].isNaN()) { q += g[i]; m++ }; if (m > 0) q / m else Double.NaN }
        val ac = grid("ac").let { g -> var m = 0; for (i in k0 until k0 + len) if (g[i] > 0) m++; m > len / 2 }
        return Win(kind, t0, len * k.step / 1e6, k.meanRpm(k0, k0 + len), load, gear ?: seg?.label.orEmpty(), if (data != null) ac else seg?.test == "P5", seg?.place?.ifEmpty { null } ?: placeAt(t0 + len * k.step / 2), seg?.test.orEmpty(), sizes, floors, axes, ripple, rf)
    }

    /** Every window that is good for something. */
    val windows: List<Win> by lazy {
        val k = crank ?: return@lazy emptyList()
        val out = ArrayList<Win>()
        fun add(kind: String, ok: BooleanArray, seconds: Double, gear: String?) { val len = (seconds * 1e6 / k.step).roundToInt(); for (w in find(ok, seconds)) window(kind, w, len, gear)?.let { out += it } }
        if (data != null) {
            for ((g, code) in gears) add("idle", mask(idleConds(code)), c.idleWindowS, g)
            add("pull", mask(pullConds(900.0, 6000.0)), c.driveWindowS, "D")
            add("light", mask(lightConds(900.0, 6000.0)), c.driveWindowS, "D")
        }
        // By the test's own word: with no box, and for the sweep, whose speed is the point.
        for (s in r.segments) {
            val test = r.cfg.tests.firstOrNull { it.id == s.test } ?: continue
            val a = clock.toBox(s.startNs); val b = clock.toBox(s.endNs)
            val inside = BooleanArray(k.n) { val t = k.time(it).toDouble(); k.known[it] && t in a..b }
            when (test.analysis) {
                "idle" -> if (data == null) add("idle", inside, c.idleWindowS, s.label)
                "sweep" -> if (test.group == "parked" || data == null) add("sweep", inside, c.driveWindowS, if (test.group == "parked") "P" else "D")
            }
        }
        out.sortedBy { it.tUs }
    }

    private fun stats(w: List<Win>): List<OrderStat> { val v = w.filter { it.shake.isNotEmpty() }; return if (v.isEmpty()) emptyList() else c.orders.indices.map { o -> stat(c.orders[o], v.map { it.shake[o] }, v.map { it.floor[o] }) } }
    private fun engine(w: List<Win>): OrderStat? { val v = w.filter { !it.ripple.isNaN() }; return if (v.isEmpty()) null else stat(0.5, v.map { it.ripple }, v.map { it.rippleFloor }) }

    fun gearRows(): List<GearRow> {
        val idle = windows.filter { it.kind == "idle" }
        val sweep = windows.filter { it.kind == "sweep" && it.gear == "P" && it.shake.isNotEmpty() }
        return idle.groupBy { it.place to it.ac }.flatMap { (key, all) ->
            val by = all.groupBy { it.gear }
            val base = by["P"] ?: by.values.first()
            by.entries.sortedBy { "PRND".indexOf(it.key.take(1)) }.map { (gear, w) ->
                val near = w.filter { x -> base.any { abs(it.rpm - x.rpm) <= c.matchRpm } }
                // For the gear it is all measured against, the windows any other gear came near.
                val same = if (w === base) w.filter { x -> (all - base.toSet()).any { abs(it.rpm - x.rpm) <= c.matchRpm } } else near
                val rpm = Stats.median(w.map { it.rpm }.toDoubleArray())
                val sw = sweep.filter { it.place == key.first && abs(it.rpm - rpm) <= c.rpmStep }
                GearRow(gear, key.second, key.first, rpm, w.size, w.sumOf { it.seconds }, stats(w), engine(w), same.size, if (same.size >= c.minWindows) stats(same) else emptyList(), if (same.size >= c.minWindows) engine(same) else null,
                    if (sw.size >= 2) c.orders.indices.map { o -> Stats.median(sw.map { it.shake[o] }.toDoubleArray()) } else emptyList())
            }
        }
    }

    fun curves(): List<Curve> = listOf("pull", "light", "sweep").mapNotNull { kind ->
        val pts = windows.filter { it.kind == kind }.groupBy { (it.rpm / c.rpmStep).roundToInt() }.toSortedMap().map { (b, w) ->
            val both = w.filter { it.shake.isNotEmpty() && it.ripple > 0 }.map { it.shake[c.orders.indexOf(0.5).coerceAtLeast(0)] / it.ripple }.toDoubleArray()
            val (lo, hi) = if (both.size >= 2) Stats.medianRange(both, c.rangePercent, c.resamples) else Double.NaN to Double.NaN
            CurvePoint(b * c.rpmStep, w.size, w.sumOf { it.seconds }, stats(w), engine(w), Stats.median(both), lo, hi)
        }
        if (pts.isEmpty()) null else Curve(kind, pts)
    }

    fun heat(): HeatMap? {
        val sh = shake ?: return null
        val k = crank!!
        val rate = r.accel!!.rate
        val n = Integer.highestOneBit((c.heatWindowS * rate).toInt().coerceAtLeast(16))
        val bin = rate / n
        val hz = min(n / 2, (c.heatHzMax / bin).toInt())
        val sums = sortedMapOf<Int, DoubleArray>()
        val count = HashMap<Int, Int>()
        val wheel = HashMap<Int, Double>()
        val speed = if (data != null) grid("speed") else null
        var i = 0
        while (i + n < sh.n) {
            val k0 = k.index(sh.t[i])
            val k1 = k.index(sh.t[i + n - 1])
            if (k0 >= 0 && k1 < k.n && k.known[k0] && k.known[k1] && abs(k.rpm[k0] - k.rpm[k1]) < 2 * c.rpmStep && k.rpm[k0] > 400 && sh.t[i + n - 1] - sh.t[i] < 1.1e6 * n / rate) {
                val b = (k.meanRpm(k0, k1 + 1) / c.rpmStep).roundToInt()
                val s = sums.getOrPut(b) { DoubleArray(hz) }
                for (a in 0..2) { val sp = Fft.spectrum(DoubleArray(n) { sh.raw(a, i + it) }); for (q in 0 until hz) s[q] += sp[q] * sp[q] }
                count.merge(b, 1, Int::plus)
                speed?.let { v -> if (!v[k0].isNaN()) wheel.merge(b, v[k0] / 3.6 / car.rollMetres, Double::plus) }
            }
            i += n / 2
        }
        if (sums.isEmpty()) return null
        return HeatMap(c.rpmStep, sums.keys.map { it * c.rpmStep }, bin, hz, sums.map { (b, s) -> s.map { sqrt(it / count.getValue(b)) } }, sums.keys.map { count.getValue(it) * n / rate / 2 }, sums.keys.map { (wheel[it] ?: 0.0) / count.getValue(it) })
    }

    /** Single jolts in a stretch: what stands out of the shake around it, and is over quickly. */
    fun spikes(a: Axes, from: Int, to: Int): List<Spike> {
        val n = to - from
        if (n < 60) return emptyList()
        val rate = (n - 1) * 1e9 / (a.t[to - 1] - a.t[from])
        val w = max(2, (0.12 * rate).toInt())
        val v = Array(3) { q -> val x = a.axis(q); val s = DoubleArray(n + 1); for (i in 0 until n) s[i + 1] = s[i] + x[from + i]; DoubleArray(n) { i -> val p = max(0, i - w); val e = min(n, i + w + 1); x[from + i] - (s[e] - s[p]) / (e - p) } }
        val m = DoubleArray(n) { sqrt(v[0][it] * v[0][it] + v[1][it] * v[1][it] + v[2][it] * v[2][it]) }
        // Its strength, 10 ms at a time: a steady flutter must not look like a row of knocks.
        val h = max(1, (0.02 * rate).toInt())
        val env = DoubleArray(n) { i -> var q = 0.0; for (j in max(0, i - h)..min(n - 1, i + h)) q = max(q, m[j]); q }
        val limit = max(c.spikeTimes * Stats.median(m), 0.15)
        val out = ArrayList<Spike>()
        var i = 0
        while (i < n) {
            if (env[i] > limit) {
                var j = i
                while (j < n && env[j] > limit) j++
                val secs = (j - i) / rate
                if (secs <= c.spikeWidthS) {
                    val top = (i until j).maxByOrNull { m[it] }!!
                    val ax = (0..2).maxByOrNull { abs(v[it][top]) }!!
                    out += Spike(a.t[from + top], m[top], "xyz"[ax].toString(), secs * 1000)
                }
                i = j
            }
            i++
        }
        return out
    }

    fun markerResults(): List<MarkerResult> = r.markers.mapNotNull { mk ->
        val a = r.accel ?: return@mapNotNull null
        val from = a.from(mk.tNs - (c.markerBeforeS * 1e9).toLong())
        val to = a.from(mk.tNs + (c.markerAfterS * 1e9).toLong())
        val knocks = spikes(a, from, to)
        var best = 0.0; var size = 0.0; var floor = 0.0
        var rpm = Double.NaN; var speed = Double.NaN
        val sh = shake
        val k = crank
        if (k != null) { val i = k.index(clock.toBox(mk.tNs)); if (i in 0 until k.n && k.known[i]) { rpm = k.rpm[i]; speed = grid("speed")[i].toDouble() } }
        if (sh != null && k != null) {
            val len = c.driveWindowS * 1e6
            val t0 = clock.toBox(mk.tNs - (c.markerBeforeS * 1e9).toLong())
            val t1 = clock.toBox(mk.tNs + (c.markerAfterS * 1e9).toLong())
            for (o in c.orders.filter { it == 0.5 || it == 1.0 || it == 2.0 }) {
                val hits = ArrayList<Triple<Double, Double, Boolean>>()
                var t = t0
                while (t + len <= t1) {
                    val s = sh.first(t); val e = sh.first(t + len)
                    if (e - s > 60) { val x = sh.size(s, e, o); val f = c.floorOffsets.map { sh.size(s, e, o + it) }.average(); hits += Triple(x, f, x >= c.realTimesFloor * f) }
                    t += len / 2
                }
                // A steady line is there in several windows in a row.
                var run = 0; var longest = 0
                for (q in hits) { run = if (q.third) run + 1 else 0; longest = max(longest, run) }
                if (longest >= 4) { val real = hits.filter { it.third }; val x = Stats.median(real.map { it.first }.toDoubleArray()); if (x > size) { size = x; best = o; floor = Stats.median(real.map { it.second }.toDoubleArray()) } }
            }
        }
        val kind = when { best > 0 && knocks.isNotEmpty() -> "both"; best > 0 -> "steady"; knocks.isNotEmpty() -> "knock"; else -> "unclear" }
        MarkerResult(mk.tNs, mk.source, mk.type, kind, best, size, floor, knocks, rpm, speed)
    }

    /** Lines that turn with the wheels, not the engine. */
    fun wheelLines(): List<WheelLine> {
        val sh = shake ?: return emptyList()
        val k = crank!!
        if (data == null) return emptyList()
        val sp = grid("speed")
        val ok = BooleanArray(k.n) { sp[it] > 25 }
        val len = 3.0
        val g = (len * 1e6 / k.step).roundToInt()
        fun hz(t: Double) = sp[k.index(t).coerceIn(0, k.n - 1)].toDouble().let { if (it.isNaN()) 0.0 else it / 3.6 / car.rollMetres }
        data class One(val speed: Double, val turn: Double, val twice: Double, val beside: Double)
        return find(ok, len).toList().mapNotNull { w ->
            val s = sh.first(k.time(w).toDouble()); val e = sh.first(k.time(w) + len * 1e6)
            if (e - s < 100) null else One((w until w + g).map { sp[it].toDouble() }.filter { !it.isNaN() }.average(), sh.atHz(s, e, ::hz), sh.atHz(s, e) { 2 * hz(it) }, listOf(0.8, 1.2, 1.7, 2.3).map { f -> sh.atHz(s, e) { f * hz(it) } }.average())
        }.groupBy { (it.speed / 10).roundToInt() * 10 }.toSortedMap().map { (v, w) -> WheelLine(v.toDouble(), w.size, v / 3.6 / car.rollMetres, Stats.median(w.map { it.turn }.toDoubleArray()), Stats.median(w.map { it.twice }.toDoubleArray()), Stats.median(w.map { it.beside }.toDoubleArray())) }
    }

    /** How rough the road was: the up-and-down shake while moving, m/s² rms. NaN standing. */
    fun road(): Double {
        val sh = shake ?: return Double.NaN
        val k = crank!!
        val sp = grid("speed")
        var s = 0.0; var n = 0
        for (i in 0 until sh.n step 3) { val q = k.index(sh.t[i]); if (q in 0 until k.n && sp[q] > 20) { val z = sh.axes[2][i]; s += z * z; n++ } }
        return if (n > 500) sqrt(s / n) else Double.NaN
    }

    fun results(): Results {
        val notes = ArrayList<String>()
        if (r.accel == null) notes += "no phone data: engine figures only"
        if (rpmFrom == "estimate") notes += "engine speed is an estimate from the shake: needs car data"
        if (rpmFrom == "none" && r.accel != null) notes += "engine speed unknown: needs car data"
        if (data != null && r.accel != null && r.clock == null) notes += "phone and box clocks not matched"
        val road = if (crank != null) road() else Double.NaN
        if (road > c.roughRoad) notes += "rough road"
        return Results(if (data == null) "phone" else r.clock?.kind ?: "none", r.clock?.worstMs ?: Double.NaN, rpmFrom, windows.filter { it.kind == "idle" }.sumOf { it.seconds }, gearRows(), curves(), heat(), markerResults(), wheelLines(), windows, road, notes)
    }

    companion object {
        /** Two sessions, window against window: the same state in both, or it is not compared. */
        fun compare(before: Results, after: Results, c: AnalysisConfig): List<Change> {
            fun key(w: Win) = listOf(w.kind, w.gear, if (w.kind == "idle") "" else "${(w.rpm / (2 * c.rpmStep)).roundToInt() * 2 * c.rpmStep.toInt()} rpm", if (w.ac) "A/C on" else "", w.place).filter { it.isNotEmpty() }.joinToString(", ")
            val a = before.windows.groupBy(::key)
            val b = after.windows.groupBy(::key)
            return a.keys.intersect(b.keys).sorted().flatMap { k ->
                var x = a.getValue(k); var y = b.getValue(k)
                if (k.startsWith("idle")) { val x0 = x; x = x.filter { p -> y.any { abs(it.rpm - p.rpm) <= c.matchRpm } }; y = y.filter { p -> x0.any { abs(it.rpm - p.rpm) <= c.matchRpm } } }
                fun one(what: String, order: Double, p: List<Double>, q: List<Double>): Change? {
                    if (p.size < c.minWindows || q.size < c.minWindows) return null
                    val u = p.toDoubleArray(); val v = q.toDoubleArray()
                    val (lo, hi) = Stats.changeRange(u, v, c.rangePercent, c.resamples)
                    return Change("$k: $what", order, Stats.median(u), Stats.median(v), Stats.median(v) - Stats.median(u), lo, hi, lo > 0 || hi < 0, u.size, v.size)
                }
                c.orders.indices.mapNotNull { o -> one("body", c.orders[o], x.filter { it.shake.isNotEmpty() }.map { it.shake[o] }, y.filter { it.shake.isNotEmpty() }.map { it.shake[o] }) } +
                    listOfNotNull(one("engine", 0.5, x.map { it.ripple }.filter { !it.isNaN() }, y.map { it.ripple }.filter { !it.isNaN() }))
            }
        }
    }
}
