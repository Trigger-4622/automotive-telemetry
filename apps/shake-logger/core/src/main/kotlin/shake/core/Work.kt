package shake.core

import kotlinx.serialization.Serializable
import java.io.File
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.sqrt

@Serializable data class SensorQuality(val key: String, val samples: Int, val hz: Double, val gaps: Int, val longestGapMs: Double, val unevenPercent: Double, val clipped: Int)
@Serializable data class Quality(val sensors: List<SensorQuality> = emptyList(), val flags: List<Flag> = emptyList(), val good: Boolean = false, val why: List<T2> = emptyList())
@Serializable data class NamedBounce(val round: Int, val b: Extras.Bounce)
@Serializable data class Corner(val test: String, val label: String, val round: Int, val spikes: List<Spike>)
@Serializable data class SoundResult(val test: String, val label: String, val bands: Sound.Bands, val ticking: Sound.Ticking?)
@Serializable data class Usage(val km: Double, val litres: Double, val kmFrom: Double, val kmTo: Double)
@Serializable data class CoastResult(val body: List<OrderStat>, val engine: OrderStat?, val windows: Int)

/** Everything worked out from one session; kept beside it, and worked out again whenever a setting changes. */
@Serializable data class Summary(
    val schema: Int = 1, val session: String = "", val results: Results, val quality: Quality = Quality(), val report: List<ReportLine> = emptyList(),
    val starts: List<Extras.Start> = emptyList(), val engagements: List<Extras.Engagement> = emptyList(), val loads: List<Extras.LoadStep> = emptyList(), val releases: List<Extras.Release> = emptyList(),
    val judder: List<Extras.Judder> = emptyList(), val bounces: List<NamedBounce> = emptyList(), val cranks: List<Extras.Crank> = emptyList(), val corners: List<Corner> = emptyList(), val sounds: List<SoundResult> = emptyList(),
    val coast: CoastResult? = null, val ring: Extras.Ring? = null, val usage: Usage? = null, val seconds: Double = 0.0,
    /** What the times in the results count in: the phone's boot clock, or the box's where there is no phone. */
    val clock: String = "phone",
)

object Work {
    /** Everything read off the flash. The car's times are turned into the phone's when the clocks are matched. */
    class Loaded(val info: SessionInfo, val rec: Recorded, val segments: List<Segment>, val clocks: List<ClockMap>)

    fun load(s: SessionDir, cfg: Config): Loaded {
        val info = s.info()
        val accel = s.reader("accel")?.axes()?.takeIf { it.n > 100 }
        val segs = s.segments()
        val exchanges = s.exchanges()
        val clocks = ClockMap.fit(exchanges, cfg.box.syncKeep).toMutableList()
        var clock: ClockMap? = null
        var car: CarData? = null
        for (f in info.cars) {
            val file = s.file(f.file)
            if (!file.exists() || file.length() < CanRec.HEADER + CanRec.PAGE) continue
            var m = clocks.firstOrNull { it.boot == f.boot && f.boot != 0L }
            if (m == null && accel != null) {
                // No clock of the box's: the revs have to say where the two meet.
                val own = CarData(cfg.car)
                file.inputStream().buffered(1 shl 16).use { CanRec.read(it, own) }
                val rpm = own.tracks["rpm"]
                if (rpm != null) for (g in matchPlaces(segs, accel)) { m = ClockMap.match(accel, accel.from(g.first), accel.from(g.second), rpm, cfg.car.cylinders); if (m != null) break }
                if (m == null) { if (car == null && info.cars.size == 1) car = own; continue }
                clocks += m
            }
            val into = car ?: CarData(cfg.car).also { car = it }
            val sink: CanRecSink = if (m == null) into else Retimed(into) { t -> m.toPhone(t.toDouble()) / 1000 }
            file.inputStream().buffered(1 shl 16).use { CanRec.read(it, sink) }
            if (m != null && (clock == null || m.worstMs > clock.worstMs || m.kind == "estimated")) clock = ClockMap(0, 0.0, 0.0, 0, m.worstMs, m.kind)
        }
        val last = info.placed.lastOrNull()
        val rot = last?.let { Rotation(it.matrix.toDoubleArray()) } ?: accel?.let { gravity(it, 0, minOf(it.n, 2000)) }?.let { Rotation.fromGravity(it[0], it[1], it[2]) } ?: Rotation.NONE
        return Loaded(info, Recorded(cfg, accel, s.reader("gyro")?.axes(), s.reader("magnet")?.axes(), s.reader("baro")?.track(), s.reader("gps")?.track(), car, clock, segs, s.markers(), rot, info.placed), segs, clocks)
    }
    /** Where to look for a match: the blips first, then the sweeps, then any free stretch. */
    private fun matchPlaces(segs: List<Segment>, a: Axes): List<Pair<Long, Long>> {
        val pad = 3_000_000_000L
        val out = listOf("P3", "E5", "P6").flatMap { id -> segs.filter { it.test == id }.map { it.startNs - pad to it.endNs + pad } }
        return out.ifEmpty { val step = 40_000_000_000L; (0 until ((a.t[a.n - 1] - a.t[0]) / step).toInt().coerceIn(1, 20)).map { a.t[0] + it * step to a.t[0] + (it + 1) * step } }
    }
    private class Retimed(private val to: CarData, private val time: (Long) -> Long) : CanRecSink {
        override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) = to.frame(time(t), id, flags, dlc, data, len)
        override fun session(t: Long, session: Int, reason: Int) = to.session(time(t), session, reason)
        override fun lost(t: Long, count: Int, why: Int) = to.lost(time(t), count, why)
        override fun event(t: Long, type: Int, a: Int, b: Int) = to.event(time(t), type, a, b)
        override fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) = to.errors(time(t), count, ecc, flags, tec, rec)
        override fun deaf(t: Long, times: Int) = to.deaf(time(t), times)
    }
    fun gravity(a: Axes, from: Int, to: Int): DoubleArray? { if (to - from < 10) return null; return DoubleArray(3) { k -> var s = 0.0; for (i in from until to) s += a.axis(k)[i]; s / (to - from) } }

    fun quality(s: SessionDir, info: SessionInfo, rec: Recorded): Quality {
        val c = rec.cfg.record
        val rows = ArrayList<SensorQuality>()
        val flags = ArrayList(s.flags())
        val why = ArrayList<T2>()
        for (key in listOf("accel", "gyro")) {
            val a = (if (key == "accel") rec.accel else rec.gyro) ?: continue
            val range = info.sensors.firstOrNull { it.key == key }?.range ?: 0.0
            val d = LongArray(a.n - 1) { a.t[it + 1] - a.t[it] }
            val mid = d.sortedArray()[d.size / 2].toDouble()
            var gaps = 0; var longest = 0L; var dev = 0.0; var clip = 0
            for (i in d.indices) {
                if (d[i] > (c.gapSamples + 0.5) * mid) { gaps++; if (gaps <= 50) flags += Flag("gap", a.t[i], "$key: ${"%.1f".format(java.util.Locale.ROOT, d[i] / 1e6)} ms without a sample", testAt(rec.segments, a.t[i])) } else dev += (d[i] - mid) * (d[i] - mid)
                longest = max(longest, d[i])
            }
            if (range > 0) for (i in 0 until a.n) if (abs(a.x[i]) > 0.985 * range || abs(a.y[i]) > 0.985 * range || abs(a.z[i]) > 0.985 * range) clip++
            val uneven = 100 * sqrt(dev / max(1, d.size - gaps)) / mid
            val hz = a.rate
            rows += SensorQuality(key, a.n, hz, gaps, longest / 1e6, uneven, clip)
            if (hz < c.lowRateHz) { flags += Flag("rate", a.t[0], "$key: ${"%.0f".format(java.util.Locale.ROOT, hz)} samples a second"); if (key == "accel") why += T2("only ${hz.toInt()} samples a second", "רק ${hz.toInt()} דגימות בשנייה") }
            if (uneven > 25) flags += Flag("uneven", a.t[0], "$key: samples ${"%.0f".format(java.util.Locale.ROOT, uneven)}% uneven")
            if (clip > 0) flags += Flag("clipped", a.t[0], "$key: $clip samples at the sensor's limit")
            if (key == "accel" && gaps > 0 && longest > 20_000_000) why += T2("a gap of ${longest / 1_000_000} ms", "פער של ${longest / 1_000_000} מ\"ש")
        }
        flags += moved(rec)
        if (flags.any { it.kind == "moved" }) why += T2("the phone moved", "הטלפון זז")
        info.placed.lastOrNull()?.let { if (it.ringHz.isNaN()) why += T2("the mount was not checked", "הקיבוע לא נבדק") else if (!it.ringOk) why += T2("the mount is too soft (${it.ringHz.toInt()} Hz)", "הקיבוע רך מדי (${it.ringHz.toInt()} הרץ)") }
            ?: run { if (rec.accel != null) why += T2("the mount was not checked", "הקיבוע לא נבדק") }
        if (rec.car != null && rec.accel != null) { val k = rec.clock; if (k == null) why += T2("the clocks were not matched", "השעונים לא סונכרנו") else if (k.kind == "measured" && k.worstMs > rec.cfg.box.syncMaxMs) why += T2("time error up to ${"%.1f".format(java.util.Locale.ROOT, k.worstMs)} ms", "שגיאת זמן עד ${"%.1f".format(java.util.Locale.ROOT, k.worstMs)} מ\"ש") }
        for ((k, t) in listOf("crash" to T2("cut off and recovered", "נקטע ושוחזר"), "call" to T2("a call came in", "נכנסה שיחה"), "hot" to T2("the phone got hot", "הטלפון התחמם"), "storage" to T2("storage ran low", "האחסון כמעט התמלא"))) if (flags.any { it.kind == k }) why += t
        return Quality(rows, flags.sortedBy { it.tNs }, rec.accel != null && why.isEmpty(), why)
    }
    private fun testAt(s: List<Segment>, t: Long) = s.firstOrNull { t in it.startNs..it.endNs }?.test.orEmpty()
    /** Within a parked test gravity has one direction; when it has another at the end, the phone moved. */
    private fun moved(rec: Recorded): List<Flag> {
        val a = rec.accel ?: return emptyList()
        val parked = rec.cfg.tests.filter { it.group == "parked" && it.analysis != "knocks" }.map { it.id }.toSet()
        val out = ArrayList<Flag>()
        var last: DoubleArray? = null
        var lastEnd = 0L
        for (s in rec.segments.filter { it.test in parked && it.endNs - it.startNs > 5_000_000_000 }.sortedBy { it.startNs }) {
            val w = 2_000_000_000L
            val g0 = gravity(a, a.from(s.startNs), a.from(s.startNs + w)) ?: continue
            val g1 = gravity(a, a.from(s.endNs - w), a.from(s.endNs)) ?: continue
            val inside = Rotation.angle(g0, g1)
            if (inside > rec.cfg.record.movedDegrees) out += Flag("moved", s.startNs, "gravity turned ${"%.1f".format(java.util.Locale.ROOT, inside)}° during ${s.test} ${s.label}", s.test)
            else last?.let { g -> val d = Rotation.angle(g, g0); if (d > rec.cfg.record.movedDegrees && s.startNs - lastEnd < 60_000_000_000 && !placedBetween(rec, lastEnd, s.startNs)) out += Flag("moved", s.startNs, "gravity turned ${"%.1f".format(java.util.Locale.ROOT, d)}° before ${s.test} ${s.label}", s.test) }
            last = g1; lastEnd = s.endNs
        }
        return out
    }
    private fun placedBetween(rec: Recorded, a: Long, b: Long): Boolean { val x = rec.segments.lastOrNull { it.endNs <= a + 1 }; val y = rec.segments.firstOrNull { it.startNs >= b - 1 }; return x != null && y != null && x.place != y.place }

    /** Runs all of it. [step] says what is being worked on. */
    fun run(s: SessionDir, cfg: Config, step: (T2) -> Unit = {}): Summary {
        step(T2("Reading the recording", "קורא את ההקלטה"))
        val l = load(s, cfg)
        val rec = l.rec
        step(T2("Working out the shake", "מחשב את הרעידות"))
        val an = Analyzer(rec)
        val results = an.results()
        step(T2("Checking the recording", "בודק את ההקלטה"))
        val q = quality(s, l.info, rec)
        val phone = rec.pressure?.takeIf { it.n > 0 }?.let { p -> Stats.median(DoubleArray(p.n) { p.v[it].toDouble() }) } ?: Double.NaN
        val report = rec.car?.let { step(T2("Drive report", "דוח נסיעה")); DriveReport.lines(it, cfg, phone) } ?: emptyList()
        fun part(ids: Set<String>) = l.segments.filter { g -> cfg.tests.firstOrNull { it.id == g.test }?.analysis in ids }
        val a = rec.accel
        step(T2("The extra checks", "הבדיקות הנוספות"))
        val bounces = if (a == null) emptyList() else part(setOf("bounce")).mapNotNull { g -> Extras.bounce(a, rec.rotation, a.from(g.startNs), a.from(g.endNs), g.label)?.let { NamedBounce(g.round, it) } }
        val m = rec.magnet
        val cranks = if (m == null) emptyList() else part(setOf("crank")).mapNotNull { g -> val i = m.from(g.startNs); val j = m.from(g.endNs); if (j - i < 60) null else { val (t, v) = Extras.field(m, i, j); Extras.cranking(t, v, cfg.car.cylinders, order(cfg.car.firingOrder), 0) } }
        val corners = if (a == null) emptyList() else part(setOf("spikes")).map { g -> Corner(g.test, g.label, g.round, an.spikes(a, a.from(g.startNs), a.from(g.endNs))) }
        val ring = if (a == null) null else part(setOf("knocks")).lastOrNull()?.let { g -> Extras.ring(an, a, a.from(g.startNs), a.from(g.endNs), cfg.record.knocks) }
        val sounds = l.info.sounds.mapNotNull { f -> step(T2("Sound: ${f.test} ${f.label}", "קול: ${f.test} ${f.label}")); pcm(s.file(f.file))?.let { x -> SoundResult(f.test, f.label, Sound.bands(x, f.rate), if (an.crank != null && (rec.clock != null || an.rpmFrom == "estimate")) Sound.ticking(x, f.rate, an.clock.toBox(f.startNs), an.crank, cfg.analysis) else null) } }
        return Summary(session = s.id, results = results, quality = q, report = report, starts = rec.car?.let { Extras.starts(it) } ?: emptyList(), engagements = Extras.engagements(an), loads = Extras.loadSteps(an), releases = Extras.releases(an),
            judder = Extras.judder(an), bounces = bounces, cranks = cranks, corners = corners, sounds = sounds, coast = coast(an), ring = ring, usage = rec.car?.let { usage(it) },
            seconds = a?.let { (it.t[it.n - 1] - it.t[0]) / 1e9 } ?: rec.car?.let { (it.last - it.first) / 1e6 } ?: 0.0, clock = if (a != null && (rec.car == null || rec.clock != null)) "phone" else "box")
    }
    fun order(s: String) = s.split('-', ' ', ',').mapNotNull { it.trim().toIntOrNull() }

    /** Cylinder balance with no fuel burning: what is left is the turning itself. */
    private fun coast(an: Analyzer): CoastResult? {
        if (an.r.car == null) return null
        val c = an.r.cfg.analysis
        val conds = listOf(Cond("speed", "in", 25.0, 75.0), Cond("pedal", "<", 1.5), Cond("fuel", "<", 1.0), Cond("rpm", ">", 900.0))
        val (e, n) = an.engineRipple(conds, c.driveWindowS) ?: return null
        val k = an.crank!!
        val sh = an.shake
        val body = if (sh == null) emptyList() else { val len = c.driveWindowS * 1e6; val w = an.find(an.mask(conds), c.driveWindowS).map { val t = k.time(it).toDouble(); sh.first(t) to sh.first(t + len) }.filter { it.second - it.first > 40 }
            if (w.size < 2) emptyList() else c.orders.map { o -> val v = w.map { sh.size(it.first, it.second, o) }.toDoubleArray(); val f = Stats.median(w.map { p -> c.floorOffsets.map { sh.size(p.first, p.second, o + it) }.average() }.toDoubleArray()); val m = Stats.median(v); val (lo, hi) = Stats.medianRange(v, c.rangePercent, c.resamples); OrderStat(o, m, f, lo, hi, m >= c.realTimesFloor * f && v.size >= c.minWindows) } }
        return CoastResult(body, e, n)
    }
    private fun usage(d: CarData): Usage? {
        val sp = d.tracks["speed"] ?: return null
        var km = 0.0
        for (i in 1 until sp.n) { val dt = (sp.t[i] - sp.t[i - 1]) / 3.6e9; if (dt < 0.001) km += sp.v[i - 1] * dt }
        var l = 0.0
        d.tracks["fuel"]?.let { f -> for (i in 1 until f.n) { val dt = (f.t[i] - f.t[i - 1]) / 3.6e9; if (dt < 0.001) l += f.v[i - 1] * FUEL_LH * dt } }
        val o = d.tracks["odometer"]
        return Usage(km, l, o?.let { it.v[0].toDouble() } ?: Double.NaN, o?.let { it.v[it.n - 1].toDouble() } ?: Double.NaN)
    }
    /** Litres an hour a count of the raw fuel quantity, from the air it goes with (master's notes on 0x451). */
    const val FUEL_LH = 0.00308

    fun pcm(f: File): ShortArray? { if (!f.exists()) return null; val b = f.readBytes(); return ShortArray(b.size / 2) { ((b[2 * it].toInt() and 255) or (b[2 * it + 1].toInt() shl 8)).toShort() } }
}
