package shake.core

import java.io.File

/** On a PC: `gradle :core:replay -Pfile=blackbox.bin` prints what the app shows for a recording. */
object Replay {
    fun text(s: Summary): String = buildString {
        fun n(v: Double, d: Int = 2) = if (v.isNaN()) "-" else "%.${d}f".format(java.util.Locale.ROOT, v)
        val r = s.results
        appendLine("${"%.1f".format(java.util.Locale.ROOT, s.seconds / 60)} minutes; engine speed from: ${r.rpmFrom}; clocks: ${r.sync}")
        for (g in r.gears) appendLine("idle ${g.gear}${if (g.ac) " with A/C" else ""} ${g.place}: ${n(g.rpm, 0)} rpm, ${g.windows} windows (${n(g.seconds, 0)} s): engine ±${n(g.engine?.size ?: Double.NaN)} rpm (${n(g.engine?.lo ?: Double.NaN)}-${n(g.engine?.hi ?: Double.NaN)}, floor ${n(g.engine?.floor ?: Double.NaN)})" +
            g.shake.joinToString("") { "  order ${it.order}: ${n(it.size, 3)}${if (it.real) "" else " (floor)"}" })
        for (c in r.curves) { appendLine(c.kind); for (p in c.points) appendLine("  ${n(p.rpm, 0)} rpm, ${p.windows} windows: engine ±${n(p.engine?.size ?: Double.NaN)}" + p.shake.joinToString("") { "  ${it.order}: ${n(it.size, 3)}" }) }
        for (x in s.starts) appendLine("start: cranked ${n(x.crankS)} s at ${n(x.crankRpm, 0)} rpm, peak ${n(x.firstPeak, 0)}, coolant ${n(x.coolant, 0)}")
        if (s.releases.isNotEmpty()) appendLine("converter lets go at " + s.releases.joinToString { n(it.speed, 0) } + " km/h")
        s.usage?.let { appendLine("driven ${n(it.km, 1)} km, ${n(it.litres)} litres") }
        s.coast?.let { appendLine("coasting with no fuel: engine ±${n(it.engine?.size ?: Double.NaN)} rpm, ${it.windows} windows") }
        for (l in s.loads) appendLine("${l.what} ${if (l.on) "on" else "off"} in ${l.gear}: idle went ${n(l.drop, 0)} rpm, stood ${n(l.level, 0)} rpm from before after ${n(l.recoverS, 1)} s")
        for (e in s.engagements) appendLine("${e.from} to ${e.to}: turbine down after ${n(e.turbineS)} s, thump ${n(e.thump)} m/s²")
        var group = ""
        for (l in s.report) { if (l.group.en != group) { group = l.group.en; appendLine(group) }; appendLine("  ${l.name.en} (${l.whileT.en}): " + if (l.recorded) "${n(l.value)} ${l.unit}, ${n(l.seconds, 0)} ${if (l.counted) "readings" else "s"} ${l.note}" else "not recorded") }
    }
    @JvmStatic fun main(a: Array<String>) {
        System.setOut(java.io.PrintStream(java.io.FileOutputStream(java.io.FileDescriptor.out), true, "UTF-8"))
        val tmp = java.nio.file.Files.createTempDirectory("replay").toFile()
        for (f in a) {
            val s = SessionDir.create(tmp, System.currentTimeMillis())
            File(f).copyTo(s.file("car.bin"))
            s.save(SessionInfo(s.id, System.currentTimeMillis(), cars = listOf(CarFile("car.bin")), kind = "replay"))
            val t = System.nanoTime()
            val x = Work.run(s, Config())
            println("== ${File(f).name}, worked out in ${(System.nanoTime() - t) / 1_000_000} ms\n${text(x)}")
        }
        tmp.deleteRecursively()
    }
}
