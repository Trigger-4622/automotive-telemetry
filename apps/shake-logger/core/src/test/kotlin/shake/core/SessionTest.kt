package shake.core

import java.io.ByteArrayInputStream
import java.io.File
import java.util.zip.ZipFile
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.sin
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class SessionTest {
    private val cfg = Config()
    private fun temp(name: String) = java.nio.file.Files.createTempDirectory(name).toFile().also { it.deleteOnExit() }
    private val wall = java.time.Instant.parse("2027-01-02T09:30:00Z").toEpochMilli()

    /** The five questions, on a car whose answers are known. */
    @Test fun `a whole session, worked out and exported`() {
        val root = temp("shake")
        val s = DemoSession.make(root, wall, cfg)
        val sum = Work.run(s, cfg)
        s.saveSummary(sum)
        val r = s.summary()!!.results
        assertEquals("measured", r.sync)
        assertTrue(r.syncWorstMs < 2.0, "worst ${r.syncWorstMs}")
        val g = r.gears.filter { !it.ac }.associateBy { it.gear }
        assertEquals(setOf("P", "N", "D", "R"), g.keys)
        fun half(k: String) = g.getValue(k).shake.first { it.order == 0.5 }
        assertEquals(0.035, half("P").size, 0.004); assertEquals(0.084, half("D").size, 0.006); assertEquals(0.084, half("R").size, 0.006)
        assertTrue(half("D").real && half("D").lo > half("P").hi)
        for (k in g.keys) assertEquals(2.6, g.getValue(k).engine!!.size, 0.4, "the engine runs alike in $k")
        val pull = r.curves.first { it.kind == "pull" }.points.associateBy { it.rpm }
        val light = r.curves.first { it.kind == "light" }.points.associateBy { it.rpm }
        assertTrue(pull.getValue(1400.0).shake[0].size > 5 * light.getValue(1400.0).shake[0].size)
        assertTrue(pull.getValue(1400.0).shake[0].size > 2 * pull.getValue(1750.0).shake[0].size)
        assertTrue(pull.getValue(1400.0).passThrough > 0.02)
        assertEquals("both", r.markers[0].kind); assertEquals(2, r.markers[0].spikes.size)
        assertEquals("steady", r.markers[1].kind); assertEquals(0.5, r.markers[1].order)
        assertNotNull(r.heat)
        assertEquals(165.0, sum.ring!!.hz, 4.0)
        assertTrue(sum.quality.good, "${sum.quality.why.map { it.en }}")
        val rep = sum.report.associateBy { it.key }
        assertEquals(690.0, rep.getValue("idle_rpm_P").value, 8.0)
        assertTrue(!rep.getValue("trim_idle_warm").recorded, "what was not said is not recorded")
        val tick = sum.sounds.first { it.label == "P" }.ticking!!
        assertTrue(tick.tickReal && tick.tick > 20, "ticking ${tick.tick}, floor ${tick.tickFloor}")

        // After a repair: less in D, and P the same.
        val t = DemoSession.make(root, wall + 86_400_000, cfg, better = true, seed = 22, sound = false)
        val after = Work.run(t, cfg)
        val ch = Analyzer.compare(r, after.results, cfg.analysis)
        val d = ch.first { it.what.startsWith("idle, D") && it.what.endsWith("body") && it.order == 0.5 }
        assertTrue(d.clear && d.change < -0.02, "$d")
        val p = ch.first { it.what.startsWith("idle, P") && it.what.endsWith("body") && it.order == 0.5 }
        assertTrue(abs(p.change) < 0.004, "$p")

        // Out it goes: small parts, each on its own.
        val out = temp("out")
        val small = cfg.copy(export = cfg.export.copy(partMb = 2.0))
        val diary = Diary(listOf(DiaryEntry(1, wall, "plugs", 242_900.0, "New plugs", values = mapOf("gap1" to "1.1"), sessions = listOf(s.id)), DiaryEntry(2, wall, "note", sessions = listOf("other"))))
        val res = Exporter(s, small, out, diary).run()
        assertTrue(res.parts.size >= 3, "${res.parts.size} parts")
        // Kept for tools/shake_report.py, which works the same results out from these files alone.
        File("build/sample-export").apply { deleteRecursively(); mkdirs() }.let { d -> for (f in res.parts) f.copyTo(File(d, f.name)) }
        var rows = 0L
        var lastT = 0L
        val held = HashSet<String>()
        for (f in res.parts) {
            assertTrue(f.length() <= 2_000_000, "${f.name}: ${f.length()}")
            ZipFile(f).use { z ->
                val names = z.entries().toList().map { it.name }
                held += names
                for (n in listOf("README.txt", "manifest.json", "sync.csv", "segments.csv", "markers.csv")) assertTrue(n in names, "$n in ${f.name}")
                fun text(n: String) = z.getInputStream(z.getEntry(n)).readBytes()
                assertEquals("test,position,start_ns,end_ns,valid_s,flags,note", String(text("segments.csv")).lines()[0].split(',').take(7).joinToString(","))
                assertEquals("boot_id,t1_ns,t2_us,t3_us,t4_ns,used", String(text("sync.csv")).lines()[0])
                val man = kotlinx.serialization.json.Json.parseToJsonElement(String(text("manifest.json")))
                val sums = (man as kotlinx.serialization.json.JsonObject)["files"] as kotlinx.serialization.json.JsonObject
                for (n in names - "manifest.json") { val sha = java.security.MessageDigest.getInstance("SHA-256").digest(text(n)).joinToString("") { "%02x".format(it) }; assertTrue(sha in sums.getValue(n).toString(), n) }
                if ("accel.csv" in names) {
                    val l = String(text("accel.csv")).trim().lines()
                    assertEquals("t_ns,x,y,z", l[0])
                    val from = l[1].substringBefore(',').toLong(); val to = l.last().substringBefore(',').toLong()
                    assertTrue(from > lastT); lastT = to
                    rows += l.size - 1
                    // No test is cut: all of it is here or none of it.
                    for (g in s.segments()) assertTrue(g.startNs > to || g.endNs < from || g.startNs >= from && g.endNs <= to + 3_000_000, "${g.test} ${g.label} is cut")
                    // The car's part covers the same time.
                    val car = CarData(cfg.car); CanRec.read(ByteArrayInputStream(text("car.bin")), car, strict = true)
                    val m = ClockMap.fit(s.exchanges(), 0.25).single()
                    assertTrue(car.first <= m.toBox(from) + 20_000 && car.last >= m.toBox(to) - 200_000, "the car's data for ${f.name}")
                }
            }
        }
        assertEquals(s.reader("accel")!!.n.toLong(), rows, "every sample once")
        for (n in listOf("gyro.csv", "orientation.csv", "baro.csv", "car.bin", "summary.json", "checks.json", "diary.json")) assertTrue(n in held, n)
        assertEquals(2, held.count { it.startsWith("audio_") })
        System.getenv("SHAKE_OUT")?.takeIf { it.isNotEmpty() }?.let { d0 -> for (f in res.parts) f.copyTo(File(d0, f.name), true) }
    }

    @Test fun `a number typed into a note stops the export`() {
        val root = temp("vin")
        val s = DemoSession.make(root, wall, cfg, idleS = 3.0, sound = false)
        s.edit { it.copy(notes = "my car JF1BL5KS57G012345 shakes") }
        val out = temp("vinout")
        assertFailsWith<VinFound> { Exporter(s, cfg, out).run() }
        assertEquals(0, out.listFiles()!!.size, "nothing is left lying about")
    }

    @Test fun `cut off in the middle`() {
        val root = temp("crash")
        val s = SessionDir.create(root, wall)
        s.save(SessionInfo(s.id, wall, 1_000, open = true, config = cfg.copy(box = cfg.box.copy(key = "secret", password = "hidden!"))))
        assertTrue("secret" !in s.infoFile.readText() && "hidden!" !in s.infoFile.readText())
        val w = s.writer("accel", 3)
        for (i in 0 until 1000) w.add(1_000L + i * 2_500_000, floatArrayOf(1f, 2f, 9.8f))
        w.flush()
        java.io.FileOutputStream(s.file("accel.raw"), true).use { it.write(ByteArray(7)) }                // half a row
        java.io.FileOutputStream(s.file("segments.jsonl"), true).use { it.write("{\"test\":\"P4\",\"la".toByteArray()) }
        val r = SessionDir.recover(root).single()
        assertEquals(1000, r.reader("accel")!!.n)
        assertEquals(1_000L + 999 * 2_500_000, r.info().endNs)
        assertTrue(r.info().recovered && !r.info().open && r.segments().isEmpty())
        assertEquals("crash", r.flags().single().kind)
        assertTrue(SessionDir.recover(root).isEmpty())
        assertEquals(s.id + "b", SessionDir.create(root, wall).id)
    }

    @Test fun `gaps, clipping and a phone that moved are said`() {
        val root = temp("flags")
        val s = SessionDir.create(root, wall)
        s.writer("accel", 3).use { w -> val r = java.util.Random(1); for (i in 0 until 20_000) { if (i in 9_000..9_030) continue; val tilt = if (i > 16_000) 0.12f else 0f
            w.add(1_000_000_000L + i * 2_500_000L, floatArrayOf(9.81f * tilt + r.nextGaussian().toFloat() * 0.02f, 0f, if (i == 5000) 78.45f else 9.81f)) } }
        s.add(Segment("P4", "P", "seat rail", 1_000_000_000, 48_000_000_000))
        s.save(SessionInfo(s.id, wall, 1, sensors = listOf(SensorInfo("accel", "x", range = 78.45)), config = cfg))
        val q = Work.run(s, cfg).quality
        assertEquals(1, q.sensors[0].gaps); assertEquals(1, q.sensors[0].clipped); assertEquals(80.0, q.sensors[0].longestGapMs, 0.1)
        assertTrue(!q.good && setOf("gap", "clipped", "moved").all { k -> q.flags.any { it.kind == k } }, "${q.flags}")
        assertTrue(q.why.any { "moved" in it.en } && q.why.any { "mount" in it.en })
    }

    @Test fun `replay of a recording alone`() {
        val root = temp("replay")
        val demo = Demo(3).apply { run(90.0, { Demo.State(680.0, 0.0, if (it < 45) 3 else 0, 1.0, 1) }, { Demo.Shaking(DoubleArray(4), 3.0) }) }
        val s = SessionDir.create(root, wall)
        s.file("car.bin").writeBytes(demo.recording)
        s.save(SessionInfo(s.id, wall, config = cfg, cars = listOf(CarFile("car.bin", 0, "file")), kind = "replay"))
        val r = Work.run(s, cfg)
        assertEquals("box", r.clock); assertEquals("car", r.results.rpmFrom)
        assertEquals(3.0, r.results.gears.first { it.gear == "D" }.engine!!.size, 0.3)
        s.saveSummary(r)
        val x = Exporter(s, cfg, temp("replayout")).run()
        ZipFile(x.parts.single()).use { z -> assertTrue(z.getEntry("car.bin") != null && z.getEntry("accel.csv") == null) }
    }

    @Test fun `led through the tests`() {
        val said = ArrayList<String>(); val segs = ArrayList<Segment>()
        val out = object : GuidedRunner.Out { override fun say(text: T2) { said += text.en }; override fun segment(s: Segment) { segs += s } }
        val v = HashMap<String, Double>().apply { putAll(mapOf("lever" to 3.0, "speed" to 0.0, "rpm" to 680.0, "pedal" to 0.0, "coolant" to 85.0, "ac" to 0.0, "brake" to 0.0, "lock" to 1.0, "load" to 0.85)) }
        val g = GuidedRunner(cfg, cfg.tests.filter { it.id == "P4" }, "seat rail", out)
        var t = 0L
        fun run(s: Double, box: Boolean = true) { val e = t + (s * 1e9).toLong(); while (t < e) { g.tick(t, { v[it] ?: Double.NaN }, box); t += 50_000_000 } }
        run(1.0); assertTrue(said.single().startsWith("Idle in every gear"))
        run(10.0); assertEquals(GuidedRunner.Phase.MEASURE, g.current!!.phase)
        assertTrue(g.current!!.counted in 5.0..9.0, "2 s to settle first: ${g.current!!.counted}")
        v["lever"] = 0.0; run(5.0)
        assertEquals("shift to P", g.current!!.missing.single().en)
        val had = g.current!!.counted
        v["lever"] = 3.0; run(1.0); assertEquals(had, g.current!!.counted, "settling again")
        run(60.0); assertEquals("Shift to N", said.last()); assertEquals(1, g.current!!.step)
        assertEquals(60.0, segs.filter { it.label == "P" }.sumOf { it.validS }, 0.2); assertEquals(2, segs.size)
        g.skip(t); run(1.0); assertEquals("Shift to D and hold the brake", said.last())
        g.stop(t); assertTrue(g.finished)

        // Driving: whatever qualifies counts, a hill of 8 seconds too.
        segs.clear()
        val d = GuidedRunner(cfg, cfg.tests.filter { it.id in setOf("D1", "D2", "D5") }, "seat rail", out)
        fun go(s: Double) { val e = t + (s * 1e9).toLong(); while (t < e) { d.tick(t, { v[it] ?: Double.NaN }, true); t += 50_000_000 } }
        v.putAll(mapOf("lever" to 0.0, "speed" to 50.0, "rpm" to 1420.0, "lock" to 4.0, "load" to 1.5)); go(10.0)
        v["load"] = 0.5; go(12.0)
        v["load"] = 1.5; go(5.0)
        val byTest = segs.groupBy { it.test }
        assertEquals(8.0, byTest.getValue("D1").single().validS, 0.2); assertEquals(10.0, byTest.getValue("D2").single().validS, 0.2)
        assertEquals(8.0 + 3.0, d.runs[0].counted, 0.3)

        // No box: the driver says when.
        val m = GuidedRunner(cfg, cfg.tests.filter { it.id == "P1" }, "seat rail", out)
        t += 1; repeat(60) { m.tick(t, { Double.NaN }, false); t += 50_000_000 }
        assertEquals(GuidedRunner.Phase.WAIT, m.current!!.phase)
        m.go(); repeat(700) { m.tick(t, { Double.NaN }, false); t += 50_000_000 }
        assertTrue(m.finished)
    }

    /** Extra acceptance 3: ten starts, one cylinder's dips 10 % smaller. */
    @Test fun `the weak cylinder, and no name without its spark`() {
        val order = listOf(1, 3, 2, 4)
        val named = ArrayList<Extras.Crank>()
        val r = java.util.Random(8)
        for (n in 0 until 10) {
            val rate = 2000.0; val secs = 1.6; val hz = 7.0 + r.nextDouble() * 1.5; val shift = r.nextInt(4)
            val t = DoubleArray((rate * (secs + 1)).toInt()) { it / rate }
            val v = DoubleArray(t.size) { i ->
                val x = t[i]
                if (x < 0.4 || x > 0.4 + secs) 12.5 + 0.02 * r.nextGaussian() else {
                    val p = (x - 0.4) * hz; val cyl = order[(p.toInt() + shift) % 4]
                    10.6 - 1.2 * Math.exp(-(x - 0.4) * 6) - 0.35 * (if (cyl == 4) 0.9 else 1.0) * (1 - Math.cos(2 * PI * p)) + 0.03 * r.nextGaussian()
                }
            }
            // Cylinder 1's spark: a little before the top, which is where the dip is deepest.
            val sparks = (0 until (secs * hz).toInt()).filter { order[(it + shift) % 4] == 1 }.map { 0.4 + (it + 0.45) / hz }
            val one = assertNotNull(Extras.cranking(t, v, 4, order, 1, sparks), "start $n")
            named += one
            assertEquals(hz * 30, one.rpm, 8.0)
            assertTrue(assertNotNull(Extras.cranking(t, v, 4, order, 1)).cylinders.isEmpty(), "no spark, no name")
        }
        assertTrue(named.count { it.cylinders.isNotEmpty() } >= 9)
        val all = Extras.manyStarts(named)
        assertEquals(4, all.minByOrNull { it.value }!!.key, "$all")
        assertEquals(-7.5, all.getValue(4), 3.0)
    }

    @Test fun `a corner comes to rest`() {
        val a = Axes()
        val f = 1.4; val z = 0.25; val w = 2 * PI * f
        val r = java.util.Random(2)
        for (i in 0 until 400 * 10) { val t = i / 400.0; val s = t - 4; val push = if (t in 1.0..4.0) 2.0 * sin(2 * PI * 1.2 * t) else 0.0
            val free = if (s > 0) 3.0 * Math.exp(-z * w * s) * Math.cos(w * Math.sqrt(1 - z * z) * s) else 0.0; a.add((t * 1e9).toLong(), 0f, 0f, (9.81 + push + free + 0.05 * r.nextGaussian()).toFloat()) }
        val b = assertNotNull(Extras.bounce(a, Rotation.NONE, 0, a.n, "front left"))
        assertEquals(1.4, b.hz, 0.15); assertEquals(0.25, b.damping, 0.06)
    }

    @Test fun `sound without loss`() {
        val r = java.util.Random(5)
        val pcm = ShortArray(48000 * 3 + 777) { i -> (if (i < 48000) 9000 * sin(i * 0.05) + 200 * r.nextGaussian() else if (i < 90000) 0.0 else 40000 * r.nextGaussian()).toInt().coerceIn(-32768, 32767).toShort() }
        val out = System.getenv("SHAKE_OUT")?.takeIf { it.isNotEmpty() }?.let(::File) ?: temp("flac")
        File(out, "t.flac").outputStream().use { Flac.encode(pcm, 48000, it) }
        val ff = try { ProcessBuilder("ffmpeg", "-v", "error", "-y", "-i", "${out}/t.flac", "-f", "s16le", "${out}/t.pcm").redirectErrorStream(true).start() } catch (_: java.io.IOException) { return println("no ffmpeg here: FLAC not decoded") }
        val said = ff.inputStream.readBytes(); assertEquals(0, ff.waitFor(), String(said)); assertEquals("", String(said))
        assertTrue(Work.pcm(File(out, "t.pcm"))!!.contentEquals(pcm))
    }

    @Test fun `messages however they are packed`() {
        val got = ArrayList<Pair<Char, Int>>()
        val p = Link.Parser { t, b -> got += t to b.size }
        val all = Link.message('O') + Link.message('P', ByteArray(264)) + Link.marker(3) + Link.start(-1, "abc")
        for (b in all) p.feed(byteArrayOf(b), 1)
        p.feed(all, all.size)
        assertEquals(listOf('O' to 0, 'P' to 264, 'M' to 2, 'S' to 11).let { it + it }, got)
        // The key is never sent, and what is sent is the usual HMAC-SHA256.
        assertEquals("f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8", Link.answer("key", "The quick brown fox jumps over the lazy dog".toByteArray()).joinToString("") { "%02x".format(it) })
        // Pages with a hole: the recording goes on at the next one that reads on its own.
        val demo = Demo(6).apply { run(12.0, { Demo.State(700.0, 0.0, 3, 1.0, 1) }, { Demo.Shaking(DoubleArray(4), 1.0) }) }
        val pages = (4096 until demo.recording.size step 256).map { it - 4096L to demo.recording.copyOfRange(it, it + 256) }
        val file = java.io.ByteArrayOutputStream().apply { write(CanRec.headerBytes("t")) }
        val live = CarData(cfg.car)
        val l = Link.Pages({ file.write(it) }, live)
        for ((i, x) in pages.withIndex()) if (i >= 3 && i !in 40..45) l.page(x.first, x.second)
        for (x in pages.take(60).drop(50)) l.page(x.first, x.second)                                         // sent twice after a break
        val again = CarData(cfg.car); val res = CanRec.read(ByteArrayInputStream(file.toByteArray()), again, strict = true)
        assertEquals(0, res.damagedPages); assertEquals(live.frames, again.frames)
        assertEquals(pages.size - 16L - (48 - 40), l.pages); assertTrue(l.gone > 0)
    }

    /** The bytes the firmware reads (PhoneLink.cpp): the greeting's random ones signed, in a message of their own. */
    @Test fun `let in, or told that the key is wrong`() {
        val hello = Link.message('H', byteArrayOf(1) + ByteArray(16) { (it + 1).toByte() } + byteArrayOf(9, 0, 0, 0) + "fw 1".toByteArray())
        fun box(answer: (java.net.Socket, java.io.DataInputStream) -> Unit): Pair<java.net.ServerSocket, Thread> {
            val l = java.net.ServerSocket(0, 1, java.net.InetAddress.getLoopbackAddress())
            return l to Thread { l.accept().use { s -> s.getOutputStream().write(hello, 0, 5); s.getOutputStream().flush(); Thread.sleep(20); s.getOutputStream().write(hello, 5, hello.size - 5); answer(s, java.io.DataInputStream(s.getInputStream())) } }.apply { start() }
        }
        fun talk(l: java.net.ServerSocket, set: Link.Talk.() -> Unit = {}) = java.net.Socket(l.inetAddress, l.localPort).use { s -> Link.Talk("abcd2345", s.getInputStream(), s.getOutputStream()).apply(set).listen() }

        val asked = ByteArray(35); val start = ByteArray(3 + 11); var hi: Link.Hello? = null; val pages = ArrayList<Long>(); var free = 0L
        val (l, t) = box { s, i ->
            i.readFully(asked); s.getOutputStream().write(Link.message('O')); i.readFully(start)
            s.getOutputStream().write(Link.message('P', byteArrayOf(0, 1, 0, 0, 0, 0, 0, 0) + ByteArray(256)) + Link.message('I', ByteArray(33) { if (it == 22) 7 else 0 }))
        }
        assertEquals(Link.Talk.End.OVER, talk(l) { onHello = { hi = it }; onLinked = { send(Link.start(-1, "abc")) }; onPage = { place, _ -> pages += place }; onStatus = { free = it.heap.toLong() } })
        t.join()
        assertEquals("fw 1", hi!!.firmware); assertEquals(9L, hi!!.boot); assertEquals(listOf(256L), pages); assertEquals(7L, free)
        assertEquals("41 20 00", asked.take(3).joinToString(" ") { "%02x".format(it) })
        val sum = javax.crypto.Mac.getInstance("HmacSHA256").run { init(javax.crypto.spec.SecretKeySpec("abcd2345".toByteArray(), "HmacSHA256")); doFinal(ByteArray(16) { (it + 1).toByte() }) }
        assertTrue(sum.contentEquals(asked.copyOfRange(3, 35)))
        assertEquals('S'.code.toByte(), start[0])

        val (l2, t2) = box { s, i -> i.readFully(asked); s.getOutputStream().write(Link.message('N')) }
        assertEquals(Link.Talk.End.WRONG_KEY, talk(l2)); t2.join()
        val (l3, t3) = box { _, i -> i.readFully(asked) }                                                     // hung up without a word
        assertEquals(Link.Talk.End.OVER, talk(l3)); t3.join()
    }

    /** Against the firmware's own code: phone_live.py on the shake-box branch, SHAKE_BOX=127.0.0.1 */
    @Test fun `the firmware itself`() {
        val host = System.getenv("SHAKE_BOX").orEmpty(); if (host.isEmpty()) return println("no SHAKE_BOX: the box's own code not asked")
        fun talk(key: String, seconds: Double, page: (Long, ByteArray) -> Unit): Pair<Link.Talk.End, Int> = java.net.Socket(host, 4030).use { s ->
            var statuses = 0; val end = System.nanoTime() + (seconds * 1e9).toLong()
            s.soTimeout = 3000
            Link.Talk(key, s.getInputStream(), s.getOutputStream()).run { onLinked = { send(Link.start(-1, "test")) }; onPage = page; onStatus = { statuses++ }; listen { System.nanoTime() < end } } to statuses
        }
        val live = CarData(cfg.car); val file = java.io.ByteArrayOutputStream().apply { write(CanRec.headerBytes("t")) }
        val l = Link.Pages({ file.write(it) }, live)
        val (end, statuses) = talk("abcd2345", 5.0) { place, p -> l.page(place, p) }
        assertEquals(Link.Talk.End.OVER, end); assertTrue(statuses >= 3, "$statuses statuses"); assertTrue(l.pages > 20, "${l.pages} pages"); assertEquals(0L, l.gone)
        val res = CanRec.read(ByteArrayInputStream(file.toByteArray()), CarData(cfg.car), strict = true)
        assertEquals(0, res.damagedPages); assertTrue(live.frames > 1000, "${live.frames} frames")
        assertEquals(Link.Talk.End.WRONG_KEY, talk("abcd2346", 5.0) { _, _ -> error("a page for a wrong key") }.first)
        assertEquals(15.5, Link.Status(0, 5_100_000, 0, 0, 0, 900, 0, 0).minutes!!, 1.0); assertNull(Link.Status(0, 5_100_000, 0, 0, 0, 0, 0, 0).minutes)
        println("the box: ${l.pages} pages, ${live.frames} frames, $statuses statuses")
    }

    @Test fun `tank by tank`() {
        fun e(i: Long, km: Double, l: String, full: String) = DiaryEntry(i, i, "fuel", km, values = mapOf("litres" to l, "full" to full))
        val d = Diary(listOf(e(1, 1000.0, "40", "yes"), e(2, 1200.0, "10", "no"), e(3, 1400.0, "30,0", "כן"), e(4, 1800.0, "44", "yes")))
        val t = DiaryBook.tanks(d, listOf(Usage(50.0, 4.5, 1100.0, 1150.0), Usage(20.0, 2.0, 1500.0, 1520.0)))
        assertEquals(2, t.size); assertEquals(10.0, t[0].perHundred, 1e-9); assertEquals(10.0 / 9.0, t[0].ratio, 1e-9); assertEquals(1.1, t[1].ratio, 1e-9)
        assertNull(Diary().entries.firstOrNull())
    }

    @Test fun `a photo keeps nothing but the picture`() {
        fun seg(m: Int, b: ByteArray) = byteArrayOf(-1, m.toByte(), ((b.size + 2) shr 8).toByte(), (b.size + 2).toByte()) + b
        val pic = byteArrayOf(-1, 0xDA.toByte(), 0, 3, 9, 1, 2, 3, -1, 0xD9.toByte())
        val x = byteArrayOf(-1, 0xD8.toByte()) + seg(0xE0, "JFIF".toByteArray()) + seg(0xE1, "Exif GPS here".toByteArray()) + seg(0xDB, byteArrayOf(5)) + seg(0xFE, "me".toByteArray()) + pic
        val y = Jpeg.bare(x)
        assertTrue("GPS" !in String(y, Charsets.ISO_8859_1) && "me" !in String(y, Charsets.ISO_8859_1) && "JFIF" in String(y, Charsets.ISO_8859_1))
        assertTrue(y.takeLast(pic.size) == pic.toList())
    }
}

class LiveTest {
    private val cfg = Config()
    @Test fun `what the driver sees while it records`() {
        val demo = Demo(9, noise = 0.03).apply { run(20.0, { Demo.State(690.0, 0.0, 0, 0.85, 1, brake = 1) }, { Demo.Shaking(doubleArrayOf(0.08, 0.02, 0.01, 0.06), 2.0) }) }
        val live = LiveCar(cfg.car)
        CanRec.read(ByteArrayInputStream(demo.recording), live); live.heard(demo.accel.t[demo.accel.n - 1])
        assertEquals(690.0, live.value("rpm"), 6.0); assertEquals(0.0, live.value("lever")); assertEquals(0.85, live.value("load"), 0.05); assertTrue(live.value("nothing").isNaN())
        assertTrue(live.recent("rpm", 60.0).n <= 4000)
        val s = LiveShake(); for (i in 0 until demo.accel.n) s.add(demo.accel.t[i], demo.accel.x[i], demo.accel.y[i], demo.accel.z[i])
        val a = s.last(3.0)
        assertEquals(1200.0, a.n.toDouble(), 3.0)
        // The box's clock as the phone's, a tenth of a second wrong as it may be live: the sizes stand.
        val rpm = Track(); live.recent("rpm", 5.0).let { r -> for (i in 0 until r.n) rpm.add(r.t[i] - live.last + a.t[a.n - 1] / 1000 + 100_000, r.v[i]) }
        val o = assertNotNull(LiveShake.orders(a, rpm, listOf(0.5, 1.0, 2.0)))
        assertEquals(0.08, o[0], 0.012); assertEquals(0.06, o[2], 0.012)
        val sp = assertNotNull(LiveShake.spectrum(a, 100.0))
        assertTrue(sp.peaks.take(2).any { abs(it.hz - 5.75) < 0.4 } && sp.peaks.take(3).any { abs(it.hz - 23.0) < 0.4 }, "${sp.peaks}")
    }
    @Test fun `cards say what is known and what to record next`() {
        val root = java.nio.file.Files.createTempDirectory("cards").toFile()
        val s = DemoSession.make(root, 1_800_000_000_000, cfg, idleS = 10.0, sound = false)
        val sum = Work.run(s, cfg)
        val none = Cards.all(emptyList(), Diary(), cfg)
        assertEquals(7, none.size); assertTrue(none.all { it.facts.isEmpty() && it.next!!.id == it.q.tests[0] })
        val c = Cards.all(listOf(s to sum), Diary(), cfg).associateBy { it.q.id }
        val shake = c.getValue("shake")
        assertTrue(shake.facts.any { it.fits?.en?.contains("mounts") == true }, shake.facts.joinToString("\n") { it.text.en + " -> " + it.fits?.en })
        assertEquals("D3", shake.next!!.id)
        for (x in c.values) for (f in x.facts) println("  ${x.q.id}: ${f.text.en}${f.fits?.let { "  [fits: ${it.en}]" } ?: ""}")
    }
}
