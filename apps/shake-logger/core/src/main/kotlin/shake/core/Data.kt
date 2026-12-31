package shake.core

import kotlinx.serialization.Serializable

/** Values over time, in order, as they came. */
class Track(size: Int = 1024, /** Keeps only the newest, at least half as many as this; 0: all of them. */ private val limit: Int = 0) {
    var n = 0
        private set
    var t = LongArray(size)
        private set
    var v = FloatArray(size)
        private set

    fun add(time: Long, value: Float) {
        if (limit > 0 && n >= limit) { val keep = limit / 2; System.arraycopy(t, n - keep, t, 0, keep); System.arraycopy(v, n - keep, v, 0, keep); n = keep }
        if (n == t.size) { t = t.copyOf(n * 2); v = v.copyOf(n * 2) }
        t[n] = time
        v[n++] = value
    }
    /** Index of the last one at or before [time], -1 before the first. */
    fun before(time: Long): Int {
        var lo = 0
        var hi = n
        while (lo < hi) { val m = lo + hi ushr 1; if (t[m] <= time) lo = m + 1 else hi = m }
        return lo - 1
    }
    /** The last value at [time], if it is no older than [hold]; else NaN. */
    fun at(time: Long, hold: Long): Double { val i = before(time); return if (i < 0 || time - t[i] > hold) Double.NaN else v[i].toDouble() }
}

/** What the car said, taken from a recording or from the stream as it comes. Times: microseconds on the box's clock. */
class CarData(private val cfg: CarConfig, val header: CanRecHeader? = null, /** For the live values: how many of each are kept. */ private val limit: Int = 0) : CanRecSink {
    class Event(val t: Long, val type: Int, val a: Int, val b: Int)

    val tracks = HashMap<String, Track>()
    val asked = HashMap<String, Track>()
    val events = ArrayList<Event>()
    /** Moments the box could not hear the bus, and frames it lost: bad data is never the car's. */
    val deaf = ArrayList<Long>()
    var lost = 0L; private set
    var errors = 0L; private set
    var frames = 0L; private set
    var first = -1L; private set
    var last = 0L; private set
    val sessions = ArrayList<Long>()
    /** The codes the engine computer (true) and the gearbox reported last: stored, pending. */
    val codes = java.util.TreeMap<String, Long>()
    var codeReads = 0; private set

    private val byId = cfg.signals.groupBy { it.id }
    private val byPid = cfg.asked.filter { it.pid >= 0 }.groupBy { it.pid }
    private val bySsm = cfg.asked.filter { it.ssm >= 0 }
    private var question: IntArray = IntArray(0)
    private val ssmBytes = HashMap<Int, Int>()
    private val asm = IsoTp { t, id, tx, m -> message(t, id, tx, m) }

    override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {
        if (first < 0) first = t
        last = t
        frames++
        if (flags and (EXT or RTR) == 0) {
            if (flags and TX == 0) byId[id]?.forEach { s -> if (s.lastByte < len) tracks.getOrPut(s.key) { Track(limit = limit) }.add(t, s.value(data).toFloat()) }
            if (id in 0x700..0x7FF) asm.frame(t, id, flags, data, len)
        }
    }
    override fun session(t: Long, session: Int, reason: Int) { if (limit == 0) sessions += t }
    override fun lost(t: Long, count: Int, why: Int) { lost += count }
    override fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) { errors += count }
    override fun deaf(t: Long, times: Int) { if (limit == 0) deaf += t }
    override fun event(t: Long, type: Int, a: Int, b: Int) { if (limit == 0) events += Event(t, type, a, b) }

    private fun u(m: ByteArray, i: Int) = m[i].toInt() and 255
    private fun put(key: String, t: Long, v: Double) = asked.getOrPut(key) { Track(64, limit) }.add(t, v.toFloat())
    private fun message(t: Long, id: Int, tx: Boolean, m: ByteArray) {
        if (tx) {
            // SSM2: A8 00 and three bytes an address, or a block, A0 00 address n-1.
            when (u(m, 0)) {
                0xA8 -> question = IntArray((m.size - 2) / 3) { k -> u(m, 2 + 3 * k) shl 16 or (u(m, 3 + 3 * k) shl 8) or u(m, 4 + 3 * k) }
                0xA0 -> if (m.size >= 6) { val a = u(m, 2) shl 16 or (u(m, 3) shl 8) or u(m, 4); question = IntArray(u(m, 5) + 1) { a + it } }
            }
            return
        }
        when (u(m, 0)) {
            0x41 -> if (id == 0x7E8) mode1(t, m)
            0xE8, 0xE0 -> if (id == 0x7E8) {
                if (m.size - 1 == question.size) for (k in question.indices) ssm(t, question[k], u(m, 1 + k))
                question = IntArray(0)
            }
            0x43, 0x47, 0x4A -> {
                codeReads++
                val kind = when (u(m, 0)) { 0x43 -> "stored"; 0x47 -> "pending"; else -> "permanent" }
                var i = 2
                while (i + 1 < m.size) {
                    val c = u(m, i) shl 8 or u(m, i + 1)
                    if (c != 0) codes["%s%04X %s %s".format("PCBU"[c shr 14], c and 0x3FFF, kind, if (id == 0x7E9) "gearbox" else "engine")] = t
                    i += 2
                }
            }
        }
    }
    /** One PID or several in an answer; one of unknown length ends the reading of it. */
    private fun mode1(t: Long, m: ByteArray) {
        var i = 1
        while (i < m.size) {
            val pid = u(m, i++)
            val rows = byPid[pid]
            val len = PID_BYTES[pid] ?: rows?.maxOf { it.bytes } ?: return
            if (i + len > m.size) return
            rows?.forEach { r ->
                var v = 0
                for (k in 0 until r.bytes) v = v shl 8 or u(m, i + k)
                put(r.key, t, v * r.scale + r.offset)
            }
            if (pid == 1) put("selfTests", t, (u(m, i + 1) shl 16 or (u(m, i + 2) shl 8) or u(m, i + 3)).toDouble()).also { put("mil", t, (u(m, i) shr 7).toDouble()); }
            i += len
        }
    }
    private fun ssm(t: Long, addr: Int, value: Int) {
        ssmBytes[addr] = value
        for (r in bySsm) if (addr == r.ssm + r.bytes - 1) {
            var v = 0
            for (k in 0 until r.bytes) v = v shl 8 or (ssmBytes[r.ssm + k] ?: return)
            put(r.key, t, v * r.scale + r.offset)
        }
    }

    /** The value of a signal, a ratio or an asked value at a time; NaN when it is not known or too old. */
    fun at(key: String, t: Long, hold: Long): Double {
        tracks[key]?.let { return it.at(t, hold) }
        cfg.ratios.firstOrNull { it.key == key }?.let { r -> val u = at(r.under, t, hold); return if (u > 0) at(r.over, t, hold) / u else Double.NaN }
        return asked[key]?.at(t, maxOf(hold, 12_000_000)) ?: Double.NaN
    }
    fun has(key: String) = (tracks[key]?.n ?: asked[key]?.n ?: 0) > 0

    private companion object {
        val PID_BYTES = mapOf(0x01 to 4, 0x03 to 2, 0x14 to 2, 0x15 to 2, 0x18 to 2, 0x19 to 2, 0x24 to 4, 0x28 to 4, 0x34 to 4, 0x38 to 4, 0x0C to 2, 0x0D to 1, 0x04 to 1, 0x05 to 1, 0x11 to 1, 0x1C to 1,
            0x21 to 2, 0x2C to 1, 0x2D to 1, 0x2F to 1, 0x30 to 1, 0x43 to 2, 0x45 to 1, 0x46 to 1, 0x47 to 1, 0x49 to 1, 0x4A to 1, 0x4C to 1, 0x4D to 2, 0x4E to 2, 0x5A to 1, 0x51 to 1, 0x12 to 1, 0x13 to 1, 0x20 to 4, 0x00 to 4, 0x40 to 4)
    }
}

/** Three axes over time, phone clock in nanoseconds. */
class Axes(size: Int = 4096) {
    var n = 0
        private set
    var t = LongArray(size)
        private set
    var x = FloatArray(size)
        private set
    var y = FloatArray(size)
        private set
    var z = FloatArray(size)
        private set
    fun add(time: Long, a: Float, b: Float, c: Float) {
        if (n == t.size) { t = t.copyOf(n * 2); x = x.copyOf(n * 2); y = y.copyOf(n * 2); z = z.copyOf(n * 2) }
        t[n] = time; x[n] = a; y[n] = b; z[n++] = c
    }
    fun from(time: Long): Int { var lo = 0; var hi = n; while (lo < hi) { val m = lo + hi ushr 1; if (t[m] < time) lo = m + 1 else hi = m }; return lo }
    fun axis(k: Int) = when (k) { 0 -> x; 1 -> y; else -> z }
    val rate: Double get() = if (n < 2) 0.0 else (n - 1) * 1e9 / (t[n - 1] - t[0])
}

/** A stretch of a test that qualified (or an event's whole time). Phone clock; box times go through the sync. */
@Serializable data class Segment(val test: String, val label: String, val place: String, val startNs: Long, val endNs: Long, val round: Int = 1,
                                 val validS: Double = (endNs - startNs) / 1e9, val flags: String = "", val note: String = "")
@Serializable data class Marker(val tNs: Long, val source: String, val type: String = "", val note: String = "")
