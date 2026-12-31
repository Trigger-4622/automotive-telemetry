package shake.core

import kotlinx.serialization.Serializable
import java.io.ByteArrayOutputStream
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.sin
import kotlin.math.sqrt

object Sound {
    /** Two-pole filters, one after the other. */
    private class Biquad(hz: Double, rate: Double, high: Boolean) {
        private val b0: Double; private val b1: Double; private val a1: Double; private val a2: Double
        private var x1 = 0.0; private var x2 = 0.0; private var y1 = 0.0; private var y2 = 0.0
        private val sign = if (high) -1.0 else 1.0
        init { val w = 2 * PI * hz / rate; val c = cos(w); val al = sin(w) / sqrt(2.0); val a0 = 1 + al; b0 = (if (high) 1 + c else 1 - c) / 2 / a0; b1 = sign * 2 * b0; a1 = -2 * c / a0; a2 = (1 - al) / a0 }
        fun next(x: Double): Double { val y = b0 * (x + x2) + b1 * x1 - a1 * y1 - a2 * y2; x2 = x1; x1 = x; y2 = y1; y1 = y; return y }
    }
    /** How loud a band is over time: 500 values a second. */
    fun loudness(pcm: ShortArray, rate: Int, lo: Double, hi: Double, per: Int = 500): DoubleArray {
        val f = arrayOf(Biquad(lo, rate.toDouble(), true), Biquad(lo, rate.toDouble(), true), Biquad(hi, rate.toDouble(), false), Biquad(hi, rate.toDouble(), false))
        val hop = rate / per
        val out = DoubleArray(pcm.size / hop)
        var e = 0.0
        for (i in 0 until out.size * hop) { var x = pcm[i] / 32768.0; for (q in f) x = q.next(x); e += x * x; if ((i + 1) % hop == 0) { out[i / hop] = sqrt(e / hop); e = 0.0 } }
        return out
    }
    @Serializable data class Bands(val hz: List<Double>, val db: List<Double>)
    /** Octave bands, decibels below the loudest a recording can hold. */
    fun bands(pcm: ShortArray, rate: Int): Bands {
        val hz = listOf(31.5, 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0).filter { it * 1.5 < rate / 2 }
        return Bands(hz, hz.map { h -> val v = loudness(pcm, rate, h / sqrt(2.0), h * sqrt(2.0), 50); 20 * log10(sqrt(v.sumOf { it * it } / max(1, v.size)) + 1e-9) })
    }
    @Serializable data class Ticking(/** How much the 2-10 kHz loudness swings once per engine cycle, percent of its mean. */ val tick: Double, val tickFloor: Double, val tickReal: Boolean,
                                     /** The exhaust's or engine's own beat: the swing once per cycle against the swing at every firing. */ val uneven: Double, val seconds: Double)
    /**
     * @param t0 the box's time of the first sample, us. @param crank the engine's angle over that time.
     */
    fun ticking(pcm: ShortArray, rate: Int, t0: Double, crank: Crank, c: AnalysisConfig): Ticking? {
        val per = 500
        val n = pcm.size / (rate / per)
        val th = DoubleArray(n) { crank.angle(t0 + it * 1e6 / per) }
        if (n < per * 6 || th[n - 1] - th[0] < 40) return null
        fun at(v: DoubleArray, order: Double): Triple<Double, Double, Int> {
            val x = Crank.lessCycleMean(th, v, n)
            val w = (c.idleWindowS * per).toInt()
            val a = ArrayList<Double>(); val f = ArrayList<Double>(); var i = per / 2
            while (i + w < n - per / 2) { a += Crank.amplitude(th, x, i, i + w, order); f += c.floorOffsets.map { Crank.amplitude(th, x, i, i + w, order + it) }.average(); i += w }
            return Triple(Stats.median(a.toDoubleArray()), Stats.median(f.toDoubleArray()), a.size)
        }
        val high = loudness(pcm, rate, 2000.0, 10000.0, per)
        val low = loudness(pcm, rate, 30.0, 400.0, per)
        val (t, f, m) = at(high, 0.5)
        val mean = high.average() + 1e-12
        return Ticking(100 * t / mean, 100 * f / mean, t > c.realTimesFloor * f && m >= c.minWindows, at(low, 0.5).first / (at(low, 2.0).first + 1e-12), n / per.toDouble())
    }
}

/** Sound without loss, in the format every player reads (FLAC, one channel, 16 bits). */
object Flac {
    private class Bits { val out = ByteArrayOutputStream(); private var acc = 0L; private var n = 0
        fun put(v: Long, bits: Int) { var left = bits; while (left > 0) { val k = minOf(left, 8 - n); acc = acc shl k or (v ushr (left - k) and ((1L shl k) - 1)); n += k; left -= k; if (n == 8) { out.write(acc.toInt() and 255); acc = 0; n = 0 } } }
        fun put(v: Int, bits: Int) = put(v.toLong() and 0xFFFFFFFFL, bits)
        fun unary(q: Int) { var z = q; while (z >= 32) { put(0, 32); z -= 32 }; put(1, z + 1) }
        fun align() { if (n > 0) put(0, 8 - n) }
        fun bytes() = out.toByteArray() }
    private val CRC8 = IntArray(256) { var c = it; repeat(8) { c = if (c and 0x80 != 0) c shl 1 xor 0x07 else c shl 1 }; c and 255 }
    private val CRC16 = IntArray(256) { var c = it shl 8; repeat(8) { c = if (c and 0x8000 != 0) c shl 1 xor 0x8005 else c shl 1 }; c and 0xFFFF }

    fun encode(pcm: ShortArray, rate: Int, out: java.io.OutputStream) {
        val block = 4096
        val b = Bits()
        b.put(0x664C6143, 32); b.put(0x80, 8); b.put(34, 24)
        b.put(block, 16); b.put(block, 16); b.put(0, 24); b.put(0, 24); b.put(rate, 20); b.put(0, 3); b.put(15, 5); b.put(pcm.size.toLong(), 36)
        val md = java.security.MessageDigest.getInstance("MD5")
        val raw = ByteArray(8192)
        var p = 0
        while (p < pcm.size) { val n = minOf(4096, pcm.size - p); for (i in 0 until n) { raw[2 * i] = pcm[p + i].toByte(); raw[2 * i + 1] = (pcm[p + i].toInt() shr 8).toByte() }; md.update(raw, 0, 2 * n); p += n }
        for (x in md.digest()) b.put(x.toInt() and 255, 8)
        out.write(b.bytes())
        var at = 0
        var frame = 0
        while (at < pcm.size) { val n = minOf(block, pcm.size - at); out.write(frame(pcm, at, n, frame++)); at += n }
    }
    private fun frame(pcm: ShortArray, at: Int, n: Int, number: Int): ByteArray {
        val b = Bits()
        b.put(0x3FFE, 14); b.put(0, 2)
        b.put(7, 4); b.put(0, 4)                                       // block size at the end of the header, rate from the stream's
        b.put(0, 4); b.put(4, 3); b.put(0, 1)
        utf8(number, b)
        b.put(n - 1, 16)
        var c = 0; for (x in b.bytes()) c = CRC8[c xor (x.toInt() and 255)]
        b.put(c, 8)
        // The fixed predictors: each the difference of the one before it.
        var best = 0; var small = Long.MAX_VALUE
        var d = IntArray(n) { pcm[at + it].toInt() }
        val res = ArrayList<IntArray>()
        for (o in 0..minOf(4, n - 1)) {
            if (o > 0) { val e = IntArray(n); for (i in o until n) e[i] = d[i] - d[i - 1]; d = e }
            var s = 0L; for (i in o until n) s += abs(d[i])
            res += d
            if (s < small) { small = s; best = o }
        }
        b.put(0, 1); b.put(8 + best, 6); b.put(0, 1)
        for (i in 0 until best) b.put(pcm[at + i].toInt() and 0xFFFF, 16)
        val r = res[best]
        val po = if (n % 256 == 0 && n >= 4096) 4 else 0
        b.put(0, 2); b.put(po, 4)
        val len = n shr po
        for (q in 0 until (1 shl po)) {
            val f = if (q == 0) best else q * len
            val t = (q + 1) * len
            var s = 0L; for (i in f until t) s += (r[i] shl 1 xor (r[i] shr 31)).toLong() and 0xFFFFFFFFL
            var k = 0; while (k < 14 && (t - f).toLong() shl (k + 1) < s) k++
            b.put(k, 4)
            for (i in f until t) { val u = r[i] shl 1 xor (r[i] shr 31); b.unary(u ushr k); if (k > 0) b.put(u and ((1 shl k) - 1), k) }
        }
        b.align()
        var c16 = 0; for (x in b.bytes()) c16 = (c16 shl 8 xor CRC16[(c16 shr 8 xor (x.toInt() and 255)) and 255]) and 0xFFFF
        b.put(c16, 16)
        return b.bytes()
    }
    private fun utf8(v: Int, b: Bits) { if (v < 0x80) { b.put(v, 8); return }; var n = 2; while (v ushr (5 * n + 1) != 0) n++; b.put((0xFF00 shr n and 255) or (v ushr (6 * (n - 1))), 8); for (i in n - 2 downTo 0) b.put(0x80 or (v ushr (6 * i) and 63), 8) }
}
