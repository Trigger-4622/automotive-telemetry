package shake.core

import java.io.ByteArrayOutputStream
import kotlin.math.PI
import kotlin.math.sin

/**
 * A made-up car with a made-up phone in it, every number known beforehand: for the tests, and to look around
 * the app with. Nothing of it was recorded anywhere.
 */
class Demo(private val seed: Long = 1, val rate: Double = 400.0, private val noise: Double = 0.05) {
    /** Where the car is at a time. */
    class State(val rpm: Double, val speed: Double, val lever: Int, val load: Double, val lock: Int, val ac: Int = 0, val brake: Int = 0, val coolant: Int = 88)
    /** What it does to the phone: size at orders 0.5, 1, 1.5, 2, m/s²; the engine's own ripple at 0.5, rpm. */
    class Shaking(val orders: DoubleArray, val ripple: Double)

    val accel = Axes()
    val gyro = Axes()
    var recording = ByteArray(0)
        private set
    /** Box microseconds = phone nanoseconds / 1000 + this, and drifting. */
    var offsetUs = -1_234_567.0
    var drift = 12e-6
    var phoneStart = 5_000_000_000_000L
    fun toBox(ns: Long) = ns / 1000.0 + offsetUs + drift * ((ns - phoneStart) / 1000.0)

    fun run(seconds: Double, state: (Double) -> State, shaking: (State) -> Shaking, knocks: List<Pair<Double, Double>> = emptyList(), vin: String? = null, hz: (Double) -> Double = { 45.0 }) {
        val r = java.util.Random(seed)
        val out = ByteArrayOutputStream()
        out.write(CanRec.headerBytes("demo"))
        val w = CanRecWriter(out)
        val box0 = toBox(phoneStart)
        fun phase(): Double = 0.3
        // The crank, finely: 1 ms.
        val steps = (seconds * 1000).toInt() + 2
        val th = DoubleArray(steps)
        for (i in 1 until steps) th[i] = th[i - 1] + state((i - 1) / 1000.0).rpm * 2 * PI / 60 / 1000
        fun theta(t: Double): Double { val x = t * 1000; val i = x.toInt().coerceIn(0, steps - 2); return th[i] + (th[i + 1] - th[i]) * (x - i) }
        val d = ByteArray(8)
        fun p16(at: Int, v: Int) { d[at] = v.toByte(); d[at + 1] = (v shr 8).toByte() }
        var ms = 0
        while (ms < seconds * 1000) {
            val t = ms / 1000.0
            val s = state(t)
            val sh = shaking(s)
            val us = Math.round(box0 + t * 1e6 * (1 + drift))
            if (ms % 10 == 0) {
                val rpm = if (s.rpm > 0) s.rpm + sh.ripple * sin(0.5 * theta(t) + phase()) else 0.0
                d.fill(0); p16(0, Math.round(rpm).toInt()); d[2] = (if (s.load > 1) 60 else if (s.load > 0) 12 else 0).toByte(); w.frame(us, 0x231, 0, 8, d, 8)
                d.fill(0); d[5] = 20; w.frame(us + 300, 0x232, 0, 8, d, 8)
                d.fill(0); p16(0, Math.round(s.rpm * 0.99).toInt()); d[3] = (s.lever shl 4).toByte(); d[4] = (s.lock shl 4 or 0x80).toByte(); d[5] = 124; w.frame(us + 600, 0x253, 0, 8, d, 8)
            }
            if (ms % 20 == 5) {
                val v = Math.round(s.speed / 0.05625).toInt()
                d.fill(0); p16(0, v); w.frame(us, 0x333, 0, 8, d, 8)
                d.fill(0); for (k in 0..3) p16(k * 2, v); w.frame(us + 250, 0x334, 0, 8, d, 8)
                d.fill(0); d[6] = (s.brake shl 3).toByte(); w.frame(us + 500, 0x235, 0, 8, d, 8)
                d.fill(0); d[0] = s.ac.toByte(); w.frame(us + 750, 0x291, 0, 8, d, 8)
            }
            if (ms % 50 == 7) { d.fill(0); p16(0, Math.round(s.load * s.rpm).toInt()); d[3] = (s.coolant + 40).toByte(); w.frame(us, 0x451, 0, 8, d, 8) }
            if (vin != null && ms == 3003) {
                val m = byteArrayOf(0x49, 0x02, 0x01) + vin.toByteArray(Charsets.ISO_8859_1)
                w.frame(us, 0x7E0, TX, 8, byteArrayOf(2, 9, 2, 0, 0, 0, 0, 0), 8)
                w.frame(us + 3000, 0x7E8, 0, 8, byteArrayOf(0x10, m.size.toByte()) + m.copyOfRange(0, 6), 8)
                w.frame(us + 4000, 0x7E8, 0, 8, byteArrayOf(0x21) + m.copyOfRange(6, 13), 8)
                w.frame(us + 5000, 0x7E8, 0, 8, byteArrayOf(0x22) + m.copyOfRange(13, 20), 8)
            }
            if (ms % 250 == 11) { w.frame(us, 0x7E0, TX, 8, byteArrayOf(2, 1, 5, 0, 0, 0, 0, 0), 8); w.frame(us + 4000, 0x7E8, 0, 8, byteArrayOf(3, 0x41, 5, (s.coolant + 40).toByte(), 0, 0, 0, 0), 8) }
            ms++
        }
        w.finish()
        recording = out.toByteArray()
        // The phone: Z takes most of it, X and Y a share; so that the three together make the size asked for.
        val share = doubleArrayOf(0.36, 0.48, 0.8)
        val n = (seconds * rate).toInt()
        for (i in 0 until n) {
            val t = i / rate
            val s = state(t)
            val sh = shaking(s)
            var v = 0.0
            if (s.rpm > 0) for (k in sh.orders.indices) v += sh.orders[k] * sin(0.5 * (k + 1) * theta(t) + k)
            var kn = 0.0
            for ((at, size) in knocks) if (t >= at && t < at + 0.12) kn += size * Math.exp(-(t - at) / 0.02) * sin(2 * PI * hz(at) * (t - at))
            val ns = phoneStart + Math.round(t * 1e9)
            // Phone lying flat, its top to the front: car X is its Y, car Y (left) is its -X.
            accel.add(ns, (-(v * share[1]) + noise * r.nextGaussian()).toFloat(), (v * share[0] + noise * r.nextGaussian()).toFloat(), (9.81 + v * share[2] + kn + noise * r.nextGaussian()).toFloat())
            gyro.add(ns, (0.002 * r.nextGaussian()).toFloat(), (0.002 * r.nextGaussian() + v * 0.01).toFloat(), (0.002 * r.nextGaussian()).toFloat())
        }
    }
    fun exchanges(n: Int, over: Double, jitterUs: Double = 400.0): List<Exchange> {
        val r = java.util.Random(seed + 7)
        return List(n) { i ->
            val t1 = phoneStart + (over * 1e9 * i / n).toLong()
            // Sometimes the air is busy, and more on the way back.
            val go = 900 + r.nextDouble() * jitterUs + if (r.nextInt(4) == 0) r.nextDouble() * 30_000 else 0.0
            val back = 900 + r.nextDouble() * jitterUs + if (r.nextInt(3) == 0) r.nextDouble() * 60_000 else 0.0
            val t2 = toBox(t1 + (go * 1000).toLong())
            Exchange(42, t1, Math.round(t2), Math.round(t2) + 150, t1 + ((go + 150 + back) * 1000).toLong())
        }
    }
}

/** A whole session of the made-up car, written as a real one is: to look around the app with, and for the tests. */
object DemoSession {
    /** One stretch of it. */
    private class Part(val seconds: Double, val test: String, val label: String, val place: String, val round: Int, val state: (Double) -> Demo.State)

    /** @param idleS how long each gear is held; the real test asks for 60. */
    fun make(root: java.io.File, wallMs: Long, cfg: Config = Config(), idleS: Double = 20.0, better: Boolean = false, seed: Long = 21, sound: Boolean = true): SessionDir {
        val parts = ArrayList<Part>()
        fun gap(s: Double, x: Demo.State) { parts += Part(s, "", "", "", 1) { x } }
        fun idle(lever: Int, ac: Int = 0) = Demo.State(if (ac > 0) 720.0 else if (lever == 3 || lever == 1) 690.0 else 660.0, 0.0, lever, 0.85, 1, ac, if (lever == 0 || lever == 2) 1 else 0)
        val rail = "seat rail"
        val off = Demo.State(0.0, 0.0, 3, 0.0, 1)
        gap(2.0, off)
        parts += Part(20.0, "P1", "off", rail, 1) { off }
        gap(1.0, off)
        parts += Part(8.0, "P2", "knocks", rail, 1) { off }
        gap(3.0, off)
        gap(4.0, idle(3))
        parts += Part(12.0, "P3", "blips", rail, 1) { t -> Demo.State(690 + listOf(2.0, 5.0, 9.0).sumOf { 1300 * Math.exp(-(t - it) * (t - it) / 0.5) }, 0.0, 3, 1.0, 1) }
        gap(3.0, idle(3))
        for (g in listOf("P", "N", "D", "R", "R", "D", "N", "P")) { val l = "DNRP".indexOf(g); parts += Part(idleS, "P4", g, rail, 1) { idle(l) }; gap(2.0, idle(l)) }
        parts += Part(45.0, "P6", "sweep", rail, 1) { t -> Demo.State(700 + 2300 * (1 - Math.abs(t - 22.5) / 22.5), 0.0, 3, 1.0, 1) }
        gap(4.0, idle(0))
        // A drive: pulling away, pulls and light pedal at 1,400, a slow climb, and stops.
        fun drive(s: Double, rpm: (Double) -> Double, load: Double, test: String = "", label: String = "", round: Int = 1) { parts += Part(s, test, label, if (test.isEmpty()) "" else rail, round) { t -> val r = rpm(t); Demo.State(r, r / 28.0, 0, load, 4) } }
        fun away() { parts += Part(8.0, "", "", "", 1) { t -> Demo.State(900 + 60 * t, 6.0 * t, 0, 2.0, if (t < 5) 1 else 2) } }
        fun stop(round: Int) { parts += Part(9.0, "D5", "brake", rail, round) { t -> val v = 40.0 * (1 - t / 9.0); Demo.State(if (v > 15) v * 28 else 660.0, v, 0, 0.0, if (v > 15) 4 else 1, brake = 1) }; gap(3.0, idle(0)) }
        for (k in 1..3) { away(); drive(20.0, { 1400 + 35 * sin(t0(it)) }, 1.5, "D1", "pull1400", k); drive(3.0, { 1400.0 }, 1.0); drive(20.0, { 1400 + 30 * sin(t0(it)) }, 0.5, "D2", "light1400", k); drive(15.0, { 1100 + 60 * it }, 1.4, "D4", "climb", k); stop(k) }
        gap(5.0, idle(3))

        val at = DoubleArray(parts.size + 1); for (i in parts.indices) at[i + 1] = at[i] + parts[i].seconds
        fun state(t: Double): Demo.State { var i = at.binarySearch(t); if (i < 0) i = -i - 2; i = i.coerceIn(0, parts.size - 1); return parts[i].state(t - at[i]) }
        val knock = at[parts.indexOfFirst { it.test == "P2" }]
        val jolt = at[parts.indexOfFirst { it.test == "D1" && it.round == 2 }] + 12
        val demo = Demo(seed, noise = 0.03)
        val much = if (better) 0.45 else 1.0
        demo.run(at.last(), ::state, { s ->
            // The gears that load the mounts pass more on; a pull at 1,400 more again.
            val gear = if (s.speed < 0.5) (if (s.lever == 0 || s.lever == 2) 2.4 * much else 1.0) else 1.0
            val pull = if (s.load > 1.1 && s.speed > 5) Math.exp(-Math.pow((s.rpm - 1420) / 130, 2.0)) else 0.0
            if (s.rpm < 100) Demo.Shaking(DoubleArray(4), 0.0)
            else Demo.Shaking(doubleArrayOf(0.035 * gear + 0.16 * pull * much, 0.02 * gear, 0.008, 0.05 * gear + s.rpm / 40_000), if (s.speed < 0.5) 2.6 else 0.8 + 5.4 * pull)
        }, knocks = (0..4).map { knock + 1 + it * 1.2 to 6.0 } + listOf(jolt - 2.4 to 1.6, jolt - 1.0 to 2.1), hz = { if (it < knock + 10) 165.0 else 38.0 })

        val s = SessionDir.create(root, wallMs)
        fun ns(t: Double) = demo.phoneStart + (t * 1e9).toLong()
        fun put(name: String, a: Axes) = s.writer(name, 3).use { w -> for (i in 0 until a.n) w.add(a.t[i], floatArrayOf(a.x[i], a.y[i], a.z[i])) }
        put("accel", demo.accel); put("gyro", demo.gyro)
        s.writer("gravity", 3).use { w -> var t = 0.0; while (t < at.last()) { w.add(ns(t), floatArrayOf(0f, 0f, 9.81f)); t += 0.02 } }
        s.writer("rotation", 4).use { w -> var t = 0.004; while (t < at.last()) { w.add(ns(t), floatArrayOf(0f, 0f, 0f, 1f)); t += 0.02 } }
        s.writer("baro", 1).use { w -> var t = 0.0; while (t < at.last()) { w.add(ns(t), floatArrayOf((1006.2 - 0.002 * t).toFloat())); t += 0.1 } }
        s.file("car.bin").writeBytes(demo.recording)
        for (e in demo.exchanges((at.last() / 1.0).toInt(), at.last())) s.add(e)
        for (i in parts.indices) if (parts[i].test.isNotEmpty()) s.add(Segment(parts[i].test, parts[i].label, parts[i].place, ns(at[i] + if (parts[i].test == "P2") 0.0 else 0.5), ns(at[i + 1] - 0.3), parts[i].round))
        s.add(Marker(ns(jolt), "volume key", "single knock"))
        s.add(Marker(ns(at[parts.indexOfFirst { it.test == "D1" && it.round == 3 }] + 14), "volume key"))
        val sounds = ArrayList<SoundFile>()
        if (sound) for (i in parts.indices) if (parts[i].test == "P4" && parts[i].label in setOf("P", "D") && at[i] < at.last() / 2 && sounds.none { it.label == parts[i].label }) {
            val name = "audio_P4_${parts[i].label}.pcm"
            val rate = 48000; val n = (minOf(parts[i].seconds, 15.0) * rate).toInt(); val r = java.util.Random(seed + i)
            val b = ByteArray(2 * n); var ph = 0.0; val rpm = parts[i].state(1.0).rpm
            for (k in 0 until n) { ph += 2 * PI * rpm / 60 / rate; val tick = Math.pow(Math.max(0.0, sin(ph / 2)), 40.0); val x = (900 * sin(2 * ph) + 500 * sin(ph / 2) + (400 + 2500 * tick) * r.nextGaussian()).toInt().coerceIn(-32768, 32767); b[2 * k] = x.toByte(); b[2 * k + 1] = (x shr 8).toByte() }
            s.file(name).writeBytes(b)
            sounds += SoundFile(name, "P4", parts[i].label, ns(at[i]), rate, "made up")
        }
        s.save(SessionInfo(s.id, wallMs, ns(0.0), ns(at.last()), app = "demo", phone = "made up", android = "", sensors = listOf(SensorInfo("accel", "made up", range = 78.4), SensorInfo("gyro", "made up", range = 17.0)), config = cfg,
            placed = listOf(Placed(ns(0.0), rail, Rotation.NONE.m.toList(), listOf(0.0, 0.0, 9.81), 165.0, true)), cars = listOf(CarFile("car.bin", 42, "stream", "demo")), sounds = sounds,
            title = if (cfg.ui.hebrew) (if (better) "הדגמה, אחרי" else "הדגמה") else if (better) "Demonstration, after" else "Demonstration", kind = "demo", demo = true))
        return s
    }
    private fun t0(t: Double) = 2 * PI * t / 9
}
