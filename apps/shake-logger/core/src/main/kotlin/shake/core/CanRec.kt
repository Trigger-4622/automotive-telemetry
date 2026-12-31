package shake.core

import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.io.OutputStream

/*
 * The box's recording, CANREC1 (master/src/RawRec.h describes it, master/tools/canrec.py is the
 * reference reader). Read a 256-byte page at a time, so a file and a live stream are the same thing.
 */

class CanRecException(message: String) : Exception(message)

data class CanRecHeader(
    val version: Int, val page: Int, val dataOffset: Int, val partition: Long, val bitrate: Int,
    val armMs: Long, val firmware: String, val stopped: Boolean,
)

const val EXT = 1
const val RTR = 2
const val TX = 4

/** What a recording holds, in order. Times are microseconds on the box's clock. */
interface CanRecSink {
    /** @param data is reused: copy what you keep. [len] of its bytes are the frame's. */
    fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {}
    fun sync(t: Long, frames: Long, session: Int, flags: Int) {}
    fun session(t: Long, session: Int, reason: Int) {}
    fun lost(t: Long, count: Int, why: Int) {}
    fun event(t: Long, type: Int, a: Int, b: Int) {}
    fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) {}
    fun deaf(t: Long, times: Int) {}
    fun stop(t: Long) {}
}

object CanRec {
    val MAGIC = byteArrayOf(0x43, 0x41, 0x4E, 0x52, 0x45, 0x43, 0x31, 0)   // "CANREC1\0"
    const val HEADER = 4096
    const val PAGE = 256
    const val SECTOR = 4096

    /** Event types of the box's evidence log, and the ones the phone link adds. */
    const val EV_BUS_OFF = 5
    const val EV_MARKER = 0x40
    const val EV_SESSION = 0x41

    fun header(b: ByteArray): CanRecHeader {
        if (b.size < 65 || !b.copyOf(8).contentEquals(MAGIC)) throw CanRecException("not a recording from the box (no CANREC1 header)")
        val h = CanRecHeader(
            u16(b, 8), u16(b, 10), u32(b, 12).toInt(), u32(b, 16), u32(b, 20).toInt(), u32(b, 24),
            String(b, 28, 32, Charsets.ISO_8859_1).substringBefore('\u0000'), b[64].toInt() == 0,
        )
        if (h.version !in 1..3) throw CanRecException("format version ${h.version}: this app reads 1 to 3")
        if (h.page != PAGE || h.dataOffset < 65) throw CanRecException("a page of ${h.page} bytes at ${h.dataOffset}: not known")
        return h
    }

    /** A header for pages that came over the air, as the box writes it. */
    fun headerBytes(firmware: String, bitrate: Int = 500, armMs: Long = 0, stopped: Boolean = true): ByteArray {
        val h = ByteArray(HEADER) { 0xFF.toByte() }
        MAGIC.copyInto(h)
        p16(h, 8, 3); p16(h, 10, PAGE); p32(h, 12, HEADER.toLong()); p32(h, 16, 0x800000); p32(h, 20, bitrate.toLong()); p32(h, 24, armMs)
        for (i in 0 until 32) h[28 + i] = 0
        firmware.toByteArray(Charsets.ISO_8859_1).let { it.copyInto(h, 28, 0, minOf(31, it.size)) }
        if (stopped) h[64] = 0
        return h
    }

    data class ReadResult(val header: CanRecHeader, val pages: Long, val damagedPages: Long)

    /**
     * Reads all of it. A page that does not read is counted and skipped to the next one that can stand on
     * its own (version 3: any that begins with a sync); [strict] fails there instead, as canrec.py does.
     */
    fun read(input: InputStream, sink: CanRecSink, strict: Boolean = false): ReadResult {
        val head = ByteArray(HEADER)
        val got = readFully(input, head)
        val h = header(head.copyOf(got))
        if (h.dataOffset != HEADER) throw CanRecException("records at ${h.dataOffset}: not known")
        val dec = CanRecDecoder(h.version)
        val page = ByteArray(PAGE)
        var pages = 0L
        var bad = 0L
        while (readFully(input, page) == PAGE) {
            try {
                if (!dec.page(page, 0, sink)) break
                if (dec.skipping) bad++ else pages++
            } catch (e: CanRecException) {
                if (strict || h.version < 3) throw e
                bad++
                dec.skipping = true
            }
        }
        return ReadResult(h, pages, bad)
    }

    internal fun readFully(s: InputStream, b: ByteArray): Int {
        var n = 0
        while (n < b.size) { val k = s.read(b, n, b.size - n); if (k < 0) break; n += k }
        return n
    }
    internal fun u16(b: ByteArray, p: Int) = (b[p].toInt() and 255) or (b[p + 1].toInt() and 255 shl 8)
    internal fun u32(b: ByteArray, p: Int) = u16(b, p).toLong() or (u16(b, p + 2).toLong() shl 16)
    internal fun u64(b: ByteArray, p: Int) = u32(b, p) or (u32(b, p + 4) shl 32)
    internal fun p16(b: ByteArray, p: Int, v: Int) { b[p] = v.toByte(); b[p + 1] = (v shr 8).toByte() }
    internal fun p32(b: ByteArray, p: Int, v: Long) { p16(b, p, v.toInt()); p16(b, p + 2, (v shr 16).toInt()) }
}

/** Decodes pages in order. Keeps what the format keeps between records: the time and each index's last frame. */
class CanRecDecoder(private val version: Int = 3) {
    private class Ref(val id: Int, val flags: Int, val dlc: Int, val data: ByteArray)

    private val refs = ArrayList<Ref>(224)
    private var t = 0L
    private var session = 0
    private val buf = ByteArray(8)
    /** Set after a page that did not read: pages are passed over until one begins with a sync. */
    var skipping = false

    private var b = ByteArray(0)
    private var p = 0
    private var end = 0

    private fun need(n: Int) { if (p + n > end) throw CanRecException("a record runs past its page") }
    private fun u8(): Int { need(1); return b[p++].toInt() and 255 }
    private fun u16(): Int { need(2); val v = CanRec.u16(b, p); p += 2; return v }
    private fun u32(): Long { need(4); val v = CanRec.u32(b, p); p += 4; return v }
    private fun u64(): Long { need(8); val v = CanRec.u64(b, p); p += 8; return v }
    private fun dt() {
        var v = 0L
        var shift = 0
        while (true) {
            val c = u8()
            v = v or ((c and 0x7F).toLong() shl shift)
            shift += 7
            if (c and 0x80 == 0) break
            if (shift > 56) throw CanRecException("a time that does not end")
        }
        t += v * 10
    }

    /** @return false at the end of the recording: a page that starts with 0xFF. */
    fun page(bytes: ByteArray, offset: Int, sink: CanRecSink): Boolean {
        b = bytes
        p = offset
        end = offset + CanRec.PAGE
        val first = b[p].toInt() and 255
        if (first == 0xFF) return false
        if (skipping) { if (first != 0xE1) return true; skipping = false }
        while (p < end) {
            val tag = b[p].toInt() and 255
            if (tag == 0xFF) break
            p++
            when {
                tag < 0xE0 -> {
                    if (tag >= refs.size) throw CanRecException("index $tag used before it was defined")
                    dt()
                    val r = refs[tag]
                    val mask = u8()
                    val n = minOf(r.dlc, 8)
                    for (i in 0 until n) if (mask and (1 shl i) != 0) r.data[i] = u8().toByte()
                    r.data.copyInto(buf)
                    sink.frame(t, r.id, r.flags, r.dlc, buf, n)
                }
                tag == 0xE0 -> {
                    dt()
                    val f = u8()
                    val idx = if (f and 8 != 0) u8() else -1
                    val id = if (f and 1 != 0) u32().toInt() else u16()
                    val dlc = u8()
                    val n = if (f and RTR != 0) 0 else minOf(dlc, 8)
                    buf.fill(0)
                    for (i in 0 until n) buf[i] = u8().toByte()
                    if (idx >= 0) {
                        if (idx > refs.size) throw CanRecException("index $idx defined out of order")
                        val r = Ref(id, f and (EXT or TX), dlc, buf.copyOf())
                        if (idx == refs.size) refs.add(r) else refs[idx] = r
                    }
                    sink.frame(t, id, f and 7, dlc, buf, n)
                }
                tag == 0xE1 -> {
                    t = u64()
                    val frames = u32()
                    session = u16()
                    val f = u8()
                    if (version >= 3) refs.clear()
                    sink.sync(t, frames, session, f)
                }
                tag == 0xE2 -> { t = u64(); session = u16(); val why = u8(); refs.clear(); sink.session(t, session, why) }
                tag == 0xE3 -> { dt(); val n = u16(); sink.lost(t, n, u8()) }
                tag == 0xE4 -> { dt(); val ty = u8(); val a = u16(); sink.event(t, ty, a, u16()) }
                tag == 0xE5 -> { dt(); sink.stop(t) }
                tag == 0xE6 -> { dt(); val n = u16(); val e = u8(); val f = u8(); val tec = u8(); sink.errors(t, n, e, f, tec, u8()) }
                tag == 0xE7 -> { dt(); sink.deaf(t, u16()) }
                else -> throw CanRecException("unknown record 0x%02X".format(tag))
            }
        }
        return true
    }
}

/** Writes pages as the box does (version 3: every 16th page starts anew with a sync). For the blanked copy, and for tests. */
class CanRecWriter(private val out: OutputStream) : CanRecSink {
    private class Ref(val key: Long, val dlc: Int, val data: ByteArray)

    private val page = ByteArray(CanRec.PAGE)
    private var at = 0
    private var pageNo = 0
    private val refs = HashMap<Long, Int>()
    private val list = ArrayList<Ref>()
    private var t = 0L
    private var frames = 0L
    private var session = 1
    private val rec = ByteArrayOutputStream(40)
    var pages = 0L
        private set

    private fun leb(v: Long) { var x = v; while (true) { val c = (x and 0x7F).toInt(); x = x ushr 7; if (x == 0L) { rec.write(c); return }; rec.write(c or 0x80) } }
    private fun w16(v: Int) { rec.write(v); rec.write(v shr 8) }
    private fun w32(v: Long) { w16(v.toInt()); w16((v shr 16).toInt()) }

    /** Ends the page, and the sector: the next record starts one that reads on its own. */
    fun endSector() { flushPage(); pageNo = 0 }
    fun finish() { flushPage(); out.flush() }
    private fun flushPage() {
        if (at == 0) return
        page.fill(0xFF.toByte(), at, page.size)
        out.write(page)
        pages++
        at = 0
        pageNo = (pageNo + 1) % (CanRec.SECTOR / CanRec.PAGE)
    }
    private fun raw(b: ByteArray) { b.copyInto(page, at); at += b.size }

    /** @param build writes the record; run again when a new sector forgets the indices. */
    private fun put(time: Long, build: () -> Unit) {
        repeat(3) {
            if (at == 0 && pageNo == 0) syncRecord(time)
            rec.reset()
            build()
            if (rec.size() <= CanRec.PAGE - at) { raw(rec.toByteArray()); return }
            flushPage()
        }
        error("a record that fits no page")
    }
    private fun syncRecord(time: Long) {
        list.clear(); refs.clear()
        t = time / 10 * 10
        rec.reset()
        rec.write(0xE1); w32(t); w32(t ushr 32); w32(frames); w16(session); rec.write(0)
        raw(rec.toByteArray())
    }
    private fun step(time: Long): Long = maxOf(0L, (time - t) / 10)

    override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {
        val key = id.toLong() and 0xFFFFFFFFL or ((flags and (EXT or TX)).toLong() shl 40)
        var adds: Ref? = null
        put(t) {
            adds = null
            val idx = if (flags and RTR == 0) refs[key] else null
            val r = idx?.let { list[it] }
            val d = step(t)
            if (r != null && r.dlc == dlc) {
                rec.write(idx); leb(d)
                var mask = 0
                for (i in 0 until len) if (r.data[i] != data[i]) mask = mask or (1 shl i)
                rec.write(mask)
                for (i in 0 until len) if (mask and (1 shl i) != 0) rec.write(data[i].toInt())
                adds = Ref(key, dlc, data.copyOf(8))
            } else {
                val slot = if (flags and RTR != 0) -1 else idx ?: if (list.size < 224) list.size else -1
                rec.write(0xE0); leb(d); rec.write(flags and 7 or if (slot >= 0) 8 else 0)
                if (slot >= 0) rec.write(slot)
                if (flags and EXT != 0) w32(id.toLong() and 0xFFFFFFFFL) else w16(id)
                rec.write(dlc)
                for (i in 0 until len) rec.write(data[i].toInt())
                if (slot >= 0) adds = Ref(key, dlc, data.copyOf(8))
            }
        }
        this.t += step(t) * 10
        frames++
        adds?.let { r -> val i = refs[key]; if (i != null) list[i] = r else { refs[key] = list.size; list.add(r) } }
    }
    private fun timed(t: Long, build: () -> Unit) { put(t, build); this.t += step(t) * 10 }
    override fun sync(t: Long, frames: Long, session: Int, flags: Int) { this.session = session; this.frames = frames }
    override fun session(t: Long, session: Int, reason: Int) {
        this.session = session
        put(t) { rec.write(0xE2); w32(t); w32(t ushr 32); w16(session); rec.write(reason) }
        this.t = t
        list.clear(); refs.clear()
    }
    override fun lost(t: Long, count: Int, why: Int) = timed(t) { rec.write(0xE3); leb(step(t)); w16(count); rec.write(why) }
    override fun event(t: Long, type: Int, a: Int, b: Int) = timed(t) { rec.write(0xE4); leb(step(t)); rec.write(type); w16(a); w16(b) }
    override fun errors(t: Long, count: Int, ecc: Int, flags: Int, tec: Int, rec: Int) =
        timed(t) { this.rec.write(0xE6); leb(step(t)); w16(count); this.rec.write(ecc); this.rec.write(flags); this.rec.write(tec); this.rec.write(rec) }
    override fun deaf(t: Long, times: Int) = timed(t) { rec.write(0xE7); leb(step(t)); w16(times) }
    override fun stop(t: Long) = timed(t) { rec.write(0xE5); leb(step(t)) }
}

/** Puts ISO-TP messages together, by identifier and direction. */
class IsoTp(private val onMessage: (t: Long, id: Int, tx: Boolean, data: ByteArray) -> Unit) {
    private class Part(val len: Int, val out: ByteArrayOutputStream, var seq: Int)
    private val open = HashMap<Long, Part>()

    fun frame(t: Long, id: Int, flags: Int, data: ByteArray, len: Int) {
        if (len < 2 || flags and RTR != 0) return
        val key = id.toLong() shl 1 or if (flags and TX != 0) 1L else 0L
        val pci = data[0].toInt() and 255
        when (pci shr 4) {
            0 -> { val n = pci and 15; if (n in 1 until len) { open.remove(key); onMessage(t, id, flags and TX != 0, data.copyOfRange(1, 1 + n)) } }
            1 -> { val n = (pci and 15 shl 8) or (data[1].toInt() and 255); open[key] = Part(n, ByteArrayOutputStream().apply { write(data, 2, len - 2) }, 1) }
            2 -> open[key]?.let { p ->
                if (pci and 15 != p.seq) { open.remove(key); return }         // one was lost: never guess at the rest
                p.seq = p.seq + 1 and 15
                p.out.write(data, 1, len - 1)
                if (p.out.size() >= p.len) { open.remove(key); onMessage(t, id, flags and TX != 0, p.out.toByteArray().copyOf(p.len)) }
            }
        }
    }
}
