package shake.core

import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.sqrt

/** The car as it is now, from the stream: the last seconds of every value, and nothing that grows. */
class LiveCar(private val cfg: CarConfig, private val onEvent: (t: Long, type: Int, a: Int, b: Int) -> Unit = { _, _, _, _ -> }) : CanRecSink {
    private val d = CarData(cfg, limit = 4000)
    /** The phone's clock when the newest record came, ns. */
    @Volatile var heardNs = 0L; private set
    /** The box's clock of the newest record, us. */
    @Volatile var last = 0L; private set
    /** How long the car has been listened to, by the box's clock. */
    val seconds: Double @Synchronized get() = if (d.first < 0) 0.0 else maxOf(0.0, (d.last - d.first) / 1e6)
    @Synchronized fun heard(phoneNs: Long) { heardNs = phoneNs; last = d.last }
    @Synchronized override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) = d.frame(t, id, flags, dlc, data, len)
    @Synchronized override fun lost(t: Long, count: Int, why: Int) = d.lost(t, count, why)
    @Synchronized override fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) = d.errors(t, count, ecc, flags, tec, rec)
    override fun event(t: Long, type: Int, a: Int, b: Int) = onEvent(t, type, a, b)

    /** Fresh: something came within [withinMs] of [nowNs]. */
    fun fresh(nowNs: Long, withinMs: Long = 1500) = heardNs != 0L && nowNs - heardNs < withinMs * 1_000_000
    /** A value as it stands: NaN when the car has not said it for a second (a value that is asked for: twelve). */
    @Synchronized fun value(key: String): Double {
        cfg.ratios.firstOrNull { it.key == key }?.let { q -> val a = value(q.over); val b = value(q.under); return if (b > 0) a / b else Double.NaN }
        return d.at(key, d.last, if (d.tracks.containsKey(key)) 1_000_000 else 12_000_000)
    }
    /** The last [seconds] of engine speed, on the box's clock. */
    @Synchronized fun recent(key: String, seconds: Double): Track {
        val x = d.tracks[key] ?: d.asked[key] ?: return Track(1)
        val out = Track(256)
        for (i in maxOf(0, x.before(d.last - (seconds * 1e6).toLong()))until x.n) out.add(x.t[i], x.v[i])
        return out
    }
    val frames get() = d.frames
    val lost get() = d.lost
    val errors get() = d.errors
}

/** The last seconds of the phone's own shake, for the live bars and the spectrum. The recording never waits for it. */
class LiveShake(private val size: Int = 8192) {
    private val t = LongArray(size); private val x = FloatArray(size); private val y = FloatArray(size); private val z = FloatArray(size)
    private var n = 0L
    @Synchronized fun add(time: Long, a: Float, b: Float, c: Float) { val i = (n % size).toInt(); t[i] = time; x[i] = a; y[i] = b; z[i] = c; n++ }
    @Synchronized fun clear() { n = 0 }
    /** The last [seconds], oldest first. */
    @Synchronized fun last(seconds: Double): Axes {
        val out = Axes(1024)
        if (n == 0L) return out
        val from = t[((n - 1) % size).toInt()] - (seconds * 1e9).toLong()
        var i = maxOf(0, n - size)
        while (i < n) { val k = (i % size).toInt(); if (t[k] >= from) out.add(t[k], x[k], y[k], z[k]); i++ }
        return out
    }

    companion object {
        /**
         * The size of the shake at each order over what [a] holds.
         * @param rpm engine speed on the phone's clock, in us; the last value stands until the next.
         */
        fun orders(a: Axes, rpm: Track, orders: List<Double>): DoubleArray? {
            if (a.n < 50 || rpm.n == 0) return null
            val th = DoubleArray(a.n)
            var i = maxOf(0, rpm.before(a.t[0] / 1000))
            for (k in 1 until a.n) {
                val us = a.t[k] / 1000
                while (i + 1 < rpm.n && rpm.t[i + 1] <= us) i++
                th[k] = th[k - 1] + rpm.v[i] * 2 * PI / 60 * (a.t[k] - a.t[k - 1]) / 1e9
            }
            if (th[a.n - 1] < 4 * PI) return null                       // less than one engine cycle
            return DoubleArray(orders.size) { o ->
                var s = 0.0
                for (k in 0..2) {
                    val v = a.axis(k)
                    var m = 0.0; for (j in 0 until a.n) m += v[j]; m /= a.n
                    var re = 0.0; var im = 0.0
                    for (j in 0 until a.n) { val p = orders[o] * th[j]; re += (v[j] - m) * cos(p); im += (v[j] - m) * sin(p) }
                    s += (re * re + im * im) * 4 / (a.n.toDouble() * a.n)
                }
                sqrt(s)
            }
        }
        class Spectrum(val binHz: Double, val size: DoubleArray, val peaks: List<Fft.Peak>)
        /** All three axes together: how much it swings at each frequency. */
        fun spectrum(a: Axes, toHz: Double = Double.MAX_VALUE): Spectrum? {
            if (a.n < 128) return null
            val rate = a.rate
            val time = DoubleArray(a.n) { (a.t[it] - a.t[0]) / 1e9 }
            var all: DoubleArray? = null
            val pad = Fft.pow2(a.n)
            for (k in 0..2) {
                val v = a.axis(k)
                val s = Fft.spectrum(evenly(time, DoubleArray(a.n) { v[it].toDouble() }, 0.0, 1 / rate, a.n), pad)
                all = all?.also { for (i in s.indices) it[i] += s[i] * s[i] } ?: DoubleArray(s.size) { s[it] * s[it] }
            }
            val out = all!!; for (i in out.indices) out[i] = sqrt(out[i])
            val bin = rate / pad
            return Spectrum(bin, out, Fft.peaks(out, bin, 5, 2.0, minOf(toHz, rate / 2)))
        }
        /** Of a sound: the same, its loudest place 1. */
        fun spectrum(pcm: ShortArray, rate: Int): Spectrum? {
            if (pcm.size < 1024) return null
            val n = Fft.pow2(pcm.size) / 2
            val s = Fft.spectrum(DoubleArray(n) { pcm[pcm.size - n + it] / 32768.0 }, n)
            return Spectrum(rate.toDouble() / n, s, Fft.peaks(s, rate.toDouble() / n, 5, 20.0, rate / 2.0))
        }
    }
}
