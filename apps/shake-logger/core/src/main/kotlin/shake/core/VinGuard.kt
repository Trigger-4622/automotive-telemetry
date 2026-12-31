package shake.core

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.io.OutputStream

/**
 * The car's number never leaves the phone. A copy of a recording has every answer that carries it blanked
 * (the frame stays, its bytes after the first are zero), and whatever goes into an export is searched again.
 */
object VinGuard {
    data class Blanked(val frames: Int, val messages: Int, val byId: Map<String, Int>)

    private val VIN = Regex("(?<![A-Za-z0-9])[A-HJ-NPR-Z0-9]{17}(?![A-Za-z0-9])")
    private fun likely(s: String): Boolean = s.count { it in 'A'..'Z' } >= 2 && s.toSet().size >= 5

    fun inText(s: CharSequence): Boolean = VIN.findAll(s).any { likely(it.value) }

    /** Seventeen characters of a VIN in a row, whatever stands around them. */
    fun inBytes(b: ByteArray, len: Int = b.size): Boolean {
        var run = 0
        for (i in 0 until len) {
            val c = b[i].toInt() and 255
            val ok = c in 48..57 || c in 65..90 && c != 73 && c != 79 && c != 81
            run = if (ok) run + 1 else 0
            if (run >= 17 && likely(String(b, i - 16, 17, Charsets.ISO_8859_1))) return true
        }
        return false
    }

    /** An answer that is the car's number by what was asked: OBD-II 09 02, UDS 22 F1 90, KWP 1A 90. */
    private fun isVinAnswer(p: ByteArray, at: Int, n: Int): Boolean {
        fun u(i: Int) = if (i < n) p[at + i].toInt() and 255 else -1
        return u(0) == 0x49 && u(1) == 0x02 || u(0) == 0x62 && u(1) == 0xF1 && u(2) == 0x90 || u(0) == 0x5A && u(1) == 0x90
    }

    /** Which frames (by their place in the recording) carry it. */
    private class Finder : CanRecSink {
        val hit = java.util.BitSet()
        var messages = 0
        val byId = sortedMapOf<String, Int>()
        private var n = 0
        /** Consecutive frames go on being blanked after a first frame that starts such an answer, whether all of them were heard or not. */
        private val going = HashMap<Long, Long>()
        private val asm = HashMap<Long, Pair<ArrayList<Int>, ByteArrayOutputStream>>()
        private val lengths = HashMap<Long, Int>()

        private fun mark(i: Int, id: Int) { if (!hit[i]) { hit.set(i); byId.merge("%03X".format(id), 1, Int::plus) } }
        override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {
            val at = n++
            if (len < 2) return
            val key = id.toLong() shl 1 or if (flags and TX != 0) 1L else 0L
            val pci = data[0].toInt() and 255
            when (pci shr 4) {
                0 -> { going.remove(key); if (isVinAnswer(data, 1, len - 1)) { messages++; mark(at, id) } }
                1 -> {
                    going.remove(key)
                    if (isVinAnswer(data, 2, len - 2)) { messages++; mark(at, id); going[key] = t }
                    asm[key] = arrayListOf(at) to ByteArrayOutputStream().apply { write(data, 2, len - 2) }
                    lengths[key] = (pci and 15 shl 8) or (data[1].toInt() and 255)
                }
                2 -> {
                    if (going[key]?.let { t - it < 5_000_000 } == true) mark(at, id)
                    asm[key]?.let { (places, out) ->
                        places += at
                        out.write(data, 1, len - 1)
                        if (out.size() >= (lengths[key] ?: 0)) {
                            val m = out.toByteArray()
                            if (inBytes(m)) { if (places.none { hit[it] }) messages++; places.forEach { mark(it, id) } }
                            asm.remove(key)
                        }
                    }
                }
            }
        }
    }

    /**
     * Copies a recording, blanked. What holds no such answer is copied byte for byte; a sector that does is
     * written anew, because a frame is kept as what changed since the one before it.
     */
    fun copy(open: () -> InputStream, out: OutputStream): Blanked {
        val f = Finder()
        val header = open().use { CanRec.read(it, f).header }
        open().use { s ->
            val head = ByteArray(CanRec.HEADER)
            CanRec.readFully(s, head)
            if (f.hit.isEmpty) { out.write(head); s.copyTo(out); return Blanked(0, 0, emptyMap()) }
            CanRec.p16(head, 8, 3)                                   // what is written anew is version 3
            out.write(head)
            val dec = CanRecDecoder(header.version)
            var frame = 0
            var writer: CanRecWriter? = null
            var dirty = header.version < 3
            val sector = ArrayList<ByteArray>()
            fun close() {
                if (sector.isEmpty()) return
                var any = dirty
                if (!any) {
                    var k = frame
                    val probe = object : CanRecSink { override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) { any = any || f.hit[k]; k++ } }
                    val d = CanRecDecoder(3)
                    for (p in sector) try { d.page(p, 0, probe) } catch (_: CanRecException) { any = true }
                }
                val w = writer ?: CanRecWriter(out).also { writer = it }
                val through = object : CanRecSink by w {
                    override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {
                        if (f.hit[frame++]) w.frame(t, id, flags, dlc, ByteArray(8).also { it[0] = data[0] }, len) else w.frame(t, id, flags, dlc, data, len)
                    }
                }
                if (any) {
                    for (p in sector) try { dec.page(p, 0, through) } catch (_: CanRecException) { dec.skipping = true }
                    if (!dirty) w.endSector()
                } else {
                    val count = object : CanRecSink { override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) { frame++ } }
                    for (p in sector) { dec.page(p, 0, count); out.write(p) }
                }
                sector.clear()
            }
            while (true) {
                val p = ByteArray(CanRec.PAGE)
                if (CanRec.readFully(s, p) < CanRec.PAGE || p[0] == 0xFF.toByte()) break
                if (header.version >= 3 && p[0] == 0xE1.toByte() || sector.size >= 4096) close()
                sector += p
            }
            close()
            writer?.finish()
        }
        return Blanked(f.hit.cardinality(), f.messages, f.byId)
    }

    /** @return where a VIN is still found in a recording, or null. */
    fun findIn(recording: InputStream): String? {
        var found: String? = null
        val asm = IsoTp { _, id, _, m -> if (inBytes(m)) found = found ?: "an answer of %03X".format(id) }
        val f = Finder()
        val tail = HashMap<Int, ByteArray>()
        val both = object : CanRecSink {
            override fun frame(t: Long, id: Int, flags: Int, dlc: Int, data: ByteArray, len: Int) {
                asm.frame(t, id, flags, data, len)
                f.frame(t, id, flags, dlc, data, len)
                // Spread over frames of any other kind, the first byte of each a counter or not.
                for (skip in 0..1) {
                    val key = id * 2 + skip
                    val old = tail[key]
                    val now = ByteArray(24)
                    old?.copyInto(now, 0, minOf(len - skip, 24).coerceAtLeast(0), 24)
                    if (len > skip) data.copyInto(now, 24 - (len - skip), skip, len)
                    if (found == null && old != null && inBytes(now)) found = "the frames of %03X".format(id)
                    tail[key] = now
                }
            }
        }
        CanRec.read(recording, both)
        if (found != null) return found
        // A blanked answer still starts as one only if its bytes were not blanked.
        return if (f.hit.isEmpty) null else "an answer to the question for the car's number"
    }
    fun findIn(b: ByteArray) = findIn(ByteArrayInputStream(b))
}
