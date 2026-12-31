package shake.core

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.abs
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class CoreTest {
    private val cfg = Config()

    private class Log : CanRecSink {
        val lines = ArrayList<String>()
        override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) { lines += "$t %X $flags $dlc ".format(id) + data.copyOf(len).joinToString("") { "%02X".format(it) } }
        override fun event(t: Long, type: Int, a: Int, b: Int) { lines += "$t event $type $a $b" }
        override fun lost(t: Long, count: Int, why: Int) { lines += "$t lost $count $why" }
        override fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) { lines += "$t errors $count $ecc $flags $tec $rec" }
        override fun deaf(t: Long, times: Int) { lines += "$t deaf $times" }
        override fun session(t: Long, session: Int, reason: Int) { lines += "$t session $session $reason" }
    }
    private fun read(b: ByteArray) = Log().also { CanRec.read(ByteArrayInputStream(b), it, strict = true) }.lines

    @Test fun `what is written reads the same`() {
        val out = ByteArrayOutputStream()
        out.write(CanRec.headerBytes("test"))
        val w = CanRecWriter(out)
        val want = Log()
        val r = java.util.Random(3)
        var t = 1000L
        val all = listOf(w, want)
        all.forEach { it.session(t, 1, 0) }
        for (i in 0 until 60_000) {
            t += 10L * (1 + r.nextInt(300))
            when (r.nextInt(400)) {
                0 -> all.forEach { it.event(t, 0x40, i and 0xFFFF, 7) }
                1 -> all.forEach { it.lost(t, 12, 2) }
                2 -> all.forEach { it.errors(t, 3, 0x73, 1, 184, 0) }
                3 -> all.forEach { it.deaf(t, 1) }
                4 -> all.forEach { it.frame(t, 0x18DAF110, EXT, 8, ByteArray(8) { i.toByte() }, 8) }
                5 -> all.forEach { it.frame(t, 0x123, RTR, 4, ByteArray(8), 0) }
                else -> { val id = 0x200 + r.nextInt(300); val d = ByteArray(8); val n = if (id % 7 == 0) 5 else 8; for (k in 0 until n) d[k] = if (r.nextInt(4) == 0) r.nextInt(256).toByte() else 0; all.forEach { it.frame(t, id, if (id == 0x210) TX else 0, n, d, n) } }
            }
        }
        w.finish()
        assertEquals(want.lines, read(out.toByteArray()))
        // Any sector can be the first: the black box lets its oldest go.
        val b = out.toByteArray()
        val later = b.copyOf(CanRec.HEADER) + b.copyOfRange(CanRec.HEADER + 5 * 4096, b.size)
        val got = read(later)
        assertEquals(want.lines.takeLast(got.size), got)
        System.getenv("SHAKE_OUT")?.takeIf { it.isNotEmpty() }?.let { File(it, "written.bin").writeBytes(b) }
    }

    @Test fun `a damaged page is counted and passed over`() {
        val d = Demo().apply { run(30.0, { Demo.State(700.0, 0.0, 3, 1.0, 1) }, { Demo.Shaking(DoubleArray(4), 2.0) }) }
        val b = d.recording.copyOf()
        val at = 4096 + 3 * 4096 + 5 * 256
        for (i in 0 until 40) b[at + i] = 0x90.toByte()
        val car = CarData(cfg.car)
        val res = CanRec.read(ByteArrayInputStream(b), car)
        assertTrue(res.damagedPages in 1..12, "${res.damagedPages} pages")
        assertTrue(car.tracks.getValue("rpm").n > 2700)
    }

    @Test fun `signals by their places`() {
        val s = Defaults.signals.associateBy { it.key }
        val d = byteArrayOf(0xBE.toByte(), 0x05, 0, 0, 0, 0, 0, 0)
        assertEquals(1470.0, s.getValue("rpm").value(d))
        assertEquals(-20.0, s.getValue("steering").value(byteArrayOf(0xFF.toByte(), 0x38, 0, 0, 0, 0, 0, 0)), 1e-9)     // -200 * 0.1, the high byte first
        val g = byteArrayOf(0, 0, 0, 0x20, 0xC0.toByte(), 0, 0, 0)
        assertEquals(2.0, s.getValue("lever").value(g))
        for (code in intArrayOf(192, 196, 200, 204)) { g[4] = code.toByte(); assertEquals(4.0, s.getValue("lock").value(g), "locked with the shift arrows too: $code") }
        for ((code, want) in listOf(160 to 2.0, 16 to 1.0)) { g[4] = code.toByte(); assertEquals(want, s.getValue("lock").value(g)) }
        assertEquals(1.0, s.getValue("brake").value(byteArrayOf(0, 0, 0, 0, 0, 0, 8, 0)))
    }

    /** Acceptance 2: every order in turn, 650 to 3,000 rpm, as much noise again. */
    @Test fun `made-up shake comes back at its size`() {
        for (which in 0..3) {
            val demo = Demo(seed = 5L + which)
            val rpm = { t: Double -> 650 + 2350 * (1 - abs(t - 60) / 60) }
            demo.run(120.0, { Demo.State(rpm(it), 0.0, 3, 1.0, 1) }, { Demo.Shaking(DoubleArray(4) { k -> if (k == which) 0.05 else 0.0 }, 3.0) })
            val car = CarData(cfg.car).also { CanRec.read(ByteArrayInputStream(demo.recording), it) }
            val clock = ClockMap.fit(demo.exchanges(120, 120.0), 0.25).single()
            val seg = Segment("P6", "sweep", "rail", demo.phoneStart, demo.phoneStart + 120_000_000_000)
            val a = Analyzer(Recorded(cfg, demo.accel, car = car, clock = clock, segments = listOf(seg)))
            val w = a.windows.filter { it.kind == "sweep" }
            assertTrue(w.size > 60, "${w.size} windows")
            for (o in 0..3) {
                val m = Stats.median(w.map { it.shake[o] }.toDoubleArray())
                val f = Stats.median(w.map { it.floor[o] }.toDoubleArray())
                if (o == which) assertEquals(0.05, m, 0.05 * 0.05, "order ${cfg.analysis.orders[o]}") else assertTrue(m < 3 * f && m < 0.012, "order ${cfg.analysis.orders[o]} is not there: $m, floor $f")
            }
            assertEquals(3.0, Stats.median(w.map { it.ripple }.toDoubleArray()), 0.35)
        }
    }

    @Test fun `the clocks, with a busy air`() {
        val demo = Demo()
        val all = demo.exchanges(200, 1800.0)
        val m = ClockMap.fit(all, 0.25).single()
        for (s in listOf(0L, 600L, 1799L)) { val ns = demo.phoneStart + s * 1_000_000_000; assertEquals(demo.toBox(ns), m.toBox(ns), 700.0, "after $s s"); assertEquals(ns.toDouble(), m.toPhone(m.toBox(ns)).toDouble(), 2000.0) }
        assertTrue(m.worstMs in 0.5..2.0, "worst ${m.worstMs} ms")
        assertEquals(12.0, m.driftPpm, 1.5)
        // The box started again: another clock, another fit.
        val two = ClockMap.fit(all.take(100) + all.drop(100).map { it.copy(boot = 43, t2 = it.t2 - 900_000_000, t3 = it.t3 - 900_000_000) }, 0.25)
        assertEquals(setOf(42L, 43L), two.map { it.boot }.toSet())
    }

    @Test fun `without the box's clock the revs line up the two`() {
        val demo = Demo(seed = 9)
        // Three blips in P, somewhere in a longer drive.
        fun rpm(t: Double) = 750 + listOf(40.0, 44.0, 48.5).sumOf { 1300 * Math.exp(-(t - it) * (t - it) / 0.6) } + if (t > 70) 600 * (1 - Math.exp(-(t - 70) / 4)) else 0.0
        demo.run(110.0, { Demo.State(rpm(it), 0.0, 3, 1.0, 1) }, { Demo.Shaking(doubleArrayOf(0.05, 0.02, 0.0, 0.25), 2.0) })
        val car = CarData(cfg.car).also { CanRec.read(ByteArrayInputStream(demo.recording), it) }
        val from = demo.accel.from(demo.phoneStart + 30_000_000_000)
        val to = demo.accel.from(demo.phoneStart + 95_000_000_000)
        fun off(r: RpmFinder.Result, a: Double, b: Double): Double { val e = (0 until r.rpm.n).map { (r.rpm.t[it] - demo.phoneStart / 1000) / 1e6 to r.rpm.v[it] }.filter { it.first in a..b }.map { abs(it.second - rpm(it.first)) }; return Stats.median(e.toDoubleArray()) }
        val slow = assertNotNull(RpmFinder.find(demo.accel, 4, from, to))
        assertTrue(off(slow, 30.0, 37.0) < 15 && off(slow, 76.0, 94.0) < 15, "steady: off by ${off(slow, 30.0, 37.0)} and ${off(slow, 76.0, 94.0)} rpm")
        assertTrue(slow.sure > 0.6, "sure ${slow.sure}")
        val m = assertNotNull(ClockMap.match(demo.accel, demo.accel.from(demo.phoneStart + 35_000_000_000), demo.accel.from(demo.phoneStart + 55_000_000_000), car.tracks.getValue("rpm"), 4), "score ${ClockMap.lastScore}")
        val ns = demo.phoneStart + 50_000_000_000
        assertEquals(demo.toBox(ns), m.toBox(ns), 25_000.0)
        assertEquals("estimated", m.kind)
        // A steady idle fits anywhere: said so.
        assertNull(ClockMap.match(demo.accel, demo.accel.from(demo.phoneStart + 5_000_000_000), demo.accel.from(demo.phoneStart + 25_000_000_000), car.tracks.getValue("rpm"), 4), "score ${ClockMap.lastScore}")
        // No engine, no estimate worth showing.
        val still = Demo(seed = 10).apply { run(20.0, { Demo.State(0.0, 0.0, 3, 0.0, 1) }, { Demo.Shaking(DoubleArray(4), 0.0) }) }
        assertTrue(RpmFinder.find(still.accel, 4)!!.sure < 0.6, "sure of nothing: ${RpmFinder.find(still.accel, 4)!!.sure}")
    }

    @Test fun `flutter or knock`() {
        val demo = Demo(seed = 11, noise = 0.03)
        demo.run(60.0, { Demo.State(1400.0, 50.0, 0, 1.5, 4) }, { s -> Demo.Shaking(doubleArrayOf(if (s.speed > 0) 0.12 else 0.0, 0.0, 0.0, 0.0), 6.0) }, knocks = emptyList())
        val quiet = Demo(seed = 12, noise = 0.03)
        quiet.run(60.0, { Demo.State(1400.0, 50.0, 0, 1.5, 4) }, { Demo.Shaking(DoubleArray(4), 6.0) }, knocks = listOf(24.0 to 3.0, 26.5 to 4.0))
        fun one(d: Demo): MarkerResult {
            val car = CarData(cfg.car).also { CanRec.read(ByteArrayInputStream(d.recording), it) }
            return Analyzer(Recorded(cfg, d.accel, car = car, clock = ClockMap.fit(d.exchanges(60, 60.0), 0.25).single(), markers = listOf(Marker(d.phoneStart + 30_000_000_000, "button")))).markerResults().single()
        }
        val a = one(demo)
        assertEquals("steady" to 0.5, a.kind to a.order)
        assertEquals(0.12, a.size, 0.01)
        val b = one(quiet)
        assertEquals("knock", b.kind)
        assertEquals(2, b.spikes.size)
        assertEquals(26.5, (b.spikes[1].tNs - quiet.phoneStart) / 1e9, 0.02)
        val c = one(Demo(seed = 13, noise = 0.03).apply { run(60.0, { Demo.State(1400.0, 50.0, 0, 1.5, 4) }, { Demo.Shaking(DoubleArray(4), 6.0) }) })
        assertEquals("unclear", c.kind)
    }

    /** Acceptance 8. */
    @Test fun `the car's number is in no copy`() {
        val vin = "JF1BL5KS57G012345"
        val demo = Demo(seed = 4).apply { run(20.0, { Demo.State(700.0, 0.0, 3, 1.0, 1) }, { Demo.Shaking(DoubleArray(4), 2.0) }, vin = vin) }
        assertNotNull(VinGuard.findIn(demo.recording), "it is there to begin with")
        val out = ByteArrayOutputStream()
        val b = VinGuard.copy({ ByteArrayInputStream(demo.recording) }, out)
        assertEquals(3, b.frames)
        assertEquals(mapOf("7E8" to 3), b.byId)
        val clean = out.toByteArray()
        assertNull(VinGuard.findIn(clean))
        for (part in listOf(vin, vin.substring(3, 10), vin.takeLast(7))) assertTrue(part !in String(clean, Charsets.ISO_8859_1))
        // Nothing else moved: every other frame as it was.
        val x = read(demo.recording); val y = read(clean)
        assertEquals(x.size, y.size)
        assertEquals(3, x.indices.count { x[it] != y[it] })
        assertTrue(x.indices.filter { x[it] != y[it] }.all { " 7E8 " in x[it] && y[it].endsWith("00000000000000") })
        System.getenv("SHAKE_OUT")?.takeIf { it.isNotEmpty() }?.let { File(it, "blanked.bin").writeBytes(clean) }
        // A frame of the answer lost on the way: the rest is blanked all the same.
        val holed = ByteArrayOutputStream().also { o -> o.write(CanRec.headerBytes("x")); val w = CanRecWriter(o); var skip = false
            CanRec.read(ByteArrayInputStream(demo.recording), object : CanRecSink by w { override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) { if (id == 0x7E8 && data[0].toInt() == 0x21) skip = true else w.frame(t, id, flags, dlc, data, len) } }); w.finish(); assertTrue(skip) }.toByteArray()
        val again = ByteArrayOutputStream().also { VinGuard.copy({ ByteArrayInputStream(holed) }, it) }.toByteArray()
        assertTrue(read(again).none { l -> vin.takeLast(7).toByteArray().joinToString("") { "%02X".format(it) } in l })
        assertTrue(VinGuard.inText("number $vin here") && !VinGuard.inText("t_ns 12345678901234567 and 5f3a9c0d1e2b4a6f7"))
        // One that has none is copied byte for byte.
        val plain = Demo(seed = 4).apply { run(5.0, { Demo.State(700.0, 0.0, 3, 1.0, 1) }, { Demo.Shaking(DoubleArray(4), 2.0) }) }.recording
        assertTrue(ByteArrayOutputStream().also { VinGuard.copy({ ByteArrayInputStream(plain) }, it) }.toByteArray().contentEquals(plain))
    }

    @Test fun `settings by path`() {
        val c = Config.with(cfg, "analysis.idleWindowS", 4.0)
        assertEquals(4.0, c.analysis.idleWindowS)
        for (row in SettingRows.all) assertNotNull(Config.at(cfg, row.path), row.path)
        assertEquals(cfg, Config.parse(Config.text(cfg)))
        assertEquals(cfg.tests.map { it.id }.distinct().size, cfg.tests.size)
        val known = cfg.car.signals.map { it.key } + cfg.car.ratios.map { it.key }
        for (t in cfg.tests) for (s in t.steps) for (q in s.conds) assertTrue(q.signal in known, "${t.id}: ${q.signal}")
    }

    /** Acceptance 1, on the owner's own recordings; they are not in the project. */
    @Test fun `the expected values of the real recordings`() {
        val dir = System.getenv("SHAKE_REC")?.takeIf { it.isNotEmpty() }?.let(::File) ?: return println("no SHAKE_REC: the real recordings were not checked")
        val want = listOf(
            Triple("20261209-0618", "D", 2.63) to 8..9, Triple("20261204-2303", "D", 3.56) to 18..21, Triple("20261204-2303", "P", 1.99) to 22..25,
            Triple("20261209-0618", "P", 2.77) to 35..36, Triple("20261215-0621", "pull", 5.50) to 17..19)
        val made = HashMap<String, Analyzer>()
        for ((w, windows) in want) {
            val a = made.getOrPut(w.first) { val d = CarData(cfg.car); File(dir, "blackbox-${w.first}.bin").inputStream().buffered(1 shl 16).use { CanRec.read(it, d, strict = true) }; Analyzer(Recorded(cfg, car = d)) }
            val c = when (w.second) { "D" -> a.idleConds(0); "P" -> a.idleConds(3); else -> a.pullConds(1380.0, 1470.0) }
            val (s, n) = a.engineRipple(c, if (w.second == "pull") cfg.analysis.driveWindowS else cfg.analysis.idleWindowS)!!
            println("  %s %-4s ±%.2f rpm (expected %.2f, %+.1f%%), %d windows (expected %s), range %.2f-%.2f".format(w.first, w.second, s.size, w.third, 100 * (s.size / w.third - 1), n, windows, s.lo, s.hi))
            assertEquals(w.third, s.size, w.third * 0.08, "${w.first} ${w.second}")
        }
    }
}
