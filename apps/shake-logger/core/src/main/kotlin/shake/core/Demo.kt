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

    fun run(seconds: Double, state: (Double) -> State, shaking: (State) -> Shaking, knocks: List<Pair<Double, Double>> = emptyList(), vin: String? = null) {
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
                d.fill(0); p16(0, Math.round(s.rpm * 0.99).toInt()); d[3] = (s.lever shl 4).toByte(); d[4] = (s.lock shl 4 or 0x80).toByte(); w.frame(us + 600, 0x253, 0, 8, d, 8)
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
            for ((at, size) in knocks) if (t >= at && t < at + 0.12) kn += size * Math.exp(-(t - at) / 0.02) * sin(2 * PI * 45 * (t - at))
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
