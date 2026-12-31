package shake.core

import java.nio.ByteBuffer
import java.nio.ByteOrder
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/**
 * What the phone and the box say to each other (master/src/PhoneLink.h is the other half).
 *
 * TCP, port [BoxConfig.port]: every message is [type u8][length u16][body], little-endian.
 *   box:   H version u8, 16 random bytes, boot u32, firmware text      on connecting
 *   phone: A 32 bytes, HMAC-SHA256(key, the random bytes)
 *   box:   O                                                           or N, the key is wrong, and it hangs up
 *   phone: S from u64 (a place in the stream; all ones: where it stands now), session id text
 *   box:   P place u64, 256 bytes: a page of the recorder's stream, in order
 *          G from u64, to u64: pages that are gone, overwritten before they were fetched
 *          I the status, every second: what it keeps (from u64, to u64), frames lost u32, markers u16, free memory u32,
 *            frames a second u16, bus errors u32, flags u8
 *   phone: M what u16: a marker into the recording;  E: the end;  I: status now
 * UDP, the same port: [T][boot u32 back][t1 i64] and the box answers [T][boot u32][t1 i64][t2 i64][t3 i64],
 * t2 and t3 from the clock that stamps the frames. Only to the phone that is let in.
 */
object Link {
    const val VERSION = 1
    const val NOW = -1L

    fun message(type: Char, body: ByteArray = ByteArray(0)): ByteArray = ByteBuffer.allocate(3 + body.size).order(ByteOrder.LITTLE_ENDIAN).put(type.code.toByte()).putShort(body.size.toShort()).put(body).array()
    fun answer(key: String, random: ByteArray): ByteArray = Mac.getInstance("HmacSHA256").run { init(SecretKeySpec(key.toByteArray().let { if (it.isEmpty()) ByteArray(1) else it }, "HmacSHA256")); doFinal(random) }
    fun start(from: Long, session: String) = message('S', ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(from).array() + session.toByteArray(Charsets.US_ASCII).let { it.copyOf(minOf(it.size, 32)) })
    fun marker(what: Int) = message('M', byteArrayOf(what.toByte(), (what shr 8).toByte()))
    fun timeQuestion(t1: Long): ByteArray = ByteBuffer.allocate(13).order(ByteOrder.LITTLE_ENDIAN).put('T'.code.toByte()).putInt(0).putLong(t1).array()
    fun timeAnswer(b: ByteArray, n: Int, t4: Long): Exchange? {
        if (n < 29 || b[0] != 'T'.code.toByte()) return null
        val x = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
        return Exchange(x.getInt(1).toLong() and 0xFFFFFFFFL, x.getLong(5), x.getLong(13), x.getLong(21), t4)
    }

    class Hello(val version: Int, val random: ByteArray, val boot: Long, val firmware: String)
    class Status(val lo: Long, val hi: Long, val lost: Long, val markers: Int, val heap: Int, val canPerS: Int, val errors: Long, flags: Int) {
        /** About how long what is kept lasts, at the pace of now: a frame takes some 6 bytes. Null with the bus asleep. */
        val minutes: Double? get() = if (canPerS > 0) (hi - lo) / (canPerS * 6.0) / 60 else null
        /** It has no black box (no PSRAM, or switched off): there is no stream. */
        val noBox = flags and 1 != 0
        /** Its black box is held for an event, or being saved: nothing new until that is done. */
        val held = flags and 2 != 0
    }
    fun hello(b: ByteArray): Hello { val x = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN); require(b.size >= 21); return Hello(b[0].toInt(), b.copyOfRange(1, 17), x.getInt(17).toLong() and 0xFFFFFFFFL, String(b, 21, b.size - 21, Charsets.ISO_8859_1)) }
    fun status(b: ByteArray): Status { val x = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN); return Status(x.getLong(0), x.getLong(8), x.getInt(16).toLong() and 0xFFFFFFFFL, x.getShort(20).toInt(), x.getInt(22), x.getShort(26).toInt() and 0xFFFF, x.getInt(28).toLong() and 0xFFFFFFFFL, if (b.size > 32) b[32].toInt() else 0) }

    /** Cuts a stream of bytes into messages, however they were packed on the way. */
    class Parser(private val onMessage: (type: Char, body: ByteArray) -> Unit) {
        private var buf = ByteArray(8192)
        private var n = 0
        fun feed(b: ByteArray, len: Int) {
            if (n + len > buf.size) buf = buf.copyOf(maxOf(buf.size * 2, n + len))
            b.copyInto(buf, n, 0, len); n += len
            var p = 0
            while (n - p >= 3) { val size = CanRec.u16(buf, p + 1); if (n - p < 3 + size) break; onMessage((buf[p].toInt() and 255).toChar(), buf.copyOfRange(p + 3, p + 3 + size)); p += 3 + size }
            if (p > 0) { buf.copyInto(buf, 0, p, n); n -= p }
        }
    }

    /** What is said over one connection, the phone's side of it. The socket is the caller's. */
    class Talk(private val key: String, private val input: java.io.InputStream, private val output: java.io.OutputStream) {
        enum class End { OVER, WRONG_KEY }
        var onHello: (Hello) -> Unit = {}
        var onLinked: () -> Unit = {}
        var onPage: (place: Long, page: ByteArray) -> Unit = { _, _ -> }
        var onStatus: (Status) -> Unit = {}
        fun send(message: ByteArray) = synchronized(output) { output.write(message); output.flush() }
        /** Until the box hangs up or [going] says no. */
        fun listen(going: () -> Boolean = { true }): End {
            var no = false
            val p = Parser { type, body ->
                when (type) {
                    'H' -> { val h = hello(body); onHello(h); send(message('A', answer(key, h.random))) }
                    'O' -> onLinked()
                    'N' -> no = true
                    'P' -> if (body.size == 8 + CanRec.PAGE) onPage(CanRec.u64(body, 0), body.copyOfRange(8, body.size))
                    'I' -> onStatus(status(body))
                    // 'G', what is gone: the places of the pages say it too.
                }
            }
            val buf = ByteArray(16_384)
            while (going() && !no) { val k = input.read(buf); if (k < 0) break; p.feed(buf, k) }
            return if (no) End.WRONG_KEY else End.OVER
        }
    }

    /** The pages as they come, to a recording that reads on its own, and to whoever wants the values now. */
    class Pages(private val write: (ByteArray) -> Unit, private val live: CanRecSink) {
        private val dec = CanRecDecoder(3).apply { skipping = true }
        var next = NOW; private set
        var pages = 0L; private set
        var gone = 0L; private set
        fun page(place: Long, page: ByteArray) {
            if (next != NOW && place < next) return                  // sent again after a break
            // The file has to begin with a sync, and to go on with one behind a hole.
            val first = page[0].toInt() and 255
            if (next == NOW && first != 0xE1) return
            if (next != NOW && place > next) { gone += place - next; if (first != 0xE1) { next = place; hole = true } }
            if (hole && first != 0xE1) { gone += 256; next = place + 256; dec.skipping = true; return }
            hole = false
            next = place + 256
            pages++
            write(page)
            try { dec.page(page, 0, live) } catch (_: CanRecException) { dec.skipping = true }
        }
        private var hole = false
    }
}
