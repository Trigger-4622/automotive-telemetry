package shake.core

import kotlinx.serialization.Serializable
import java.io.BufferedOutputStream
import java.io.Closeable
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.MappedByteBuffer
import java.nio.channels.FileChannel

/*
 * A session on the phone: a folder of plain files, each only ever added to while recording, so that a crash
 * costs what was not on the flash yet and nothing else. Numbers are kept as the sensors gave them.
 */

/** Rows of [i64 time][f32 x columns], little-endian, behind "SHK1" and the column count. */
class RawWriter(file: File, private val columns: Int) : Closeable {
    private val file = FileOutputStream(file, true)
    private val out = BufferedOutputStream(this.file, 1 shl 16)
    private val row = ByteBuffer.allocate(8 + 4 * columns).order(ByteOrder.LITTLE_ENDIAN)
    var rows = 0L; private set
    init { if (file.length() == 0L) out.write(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).put("SHK1".toByteArray()).putInt(columns).array()) }
    @Synchronized fun add(t: Long, v: FloatArray, from: Int = 0) { row.clear(); row.putLong(t); for (i in 0 until columns) row.putFloat(if (from + i < v.size) v[from + i] else Float.NaN); out.write(row.array()); rows++ }
    /** To the system: what is here survives the app. [disk]: survives the phone too. */
    fun flush(disk: Boolean = false) { synchronized(this) { out.flush() }; if (disk) try { file.fd.sync() } catch (_: java.io.IOException) {} }
    @Synchronized override fun close() { out.close() }
}

class RawReader private constructor(private val map: MappedByteBuffer?, val columns: Int, val n: Int) {
    private val size = 8 + 4 * columns
    fun t(i: Int) = map!!.getLong(8 + i * size)
    fun v(i: Int, k: Int) = map!!.getFloat(8 + i * size + 8 + 4 * k)
    fun from(time: Long): Int { var lo = 0; var hi = n; while (lo < hi) { val m = lo + hi ushr 1; if (t(m) < time) lo = m + 1 else hi = m }; return lo }
    fun axes(): Axes { val a = Axes(maxOf(16, n)); for (i in 0 until n) a.add(t(i), v(i, 0), v(i, 1), v(i, 2)); return a }
    fun track(k: Int = 0): Track { val a = Track(maxOf(16, n)); for (i in 0 until n) a.add(t(i) / 1000, v(i, k)); return a }

    companion object {
        /** A last row cut in the middle is not one. */
        fun open(f: File): RawReader? {
            if (!f.exists() || f.length() < 16) return null
            RandomAccessFile(f, "r").use { r ->
                val m = r.channel.map(FileChannel.MapMode.READ_ONLY, 0, f.length())
                m.order(ByteOrder.LITTLE_ENDIAN)
                if (m.getInt(0) != 0x314B4853) return null
                val c = m.getInt(4)
                if (c !in 1..16) return null
                return RawReader(m, c, ((f.length() - 8) / (8 + 4 * c)).toInt())
            }
        }
    }
}

@Serializable data class SensorInfo(val key: String, val name: String, val vendor: String = "", val range: Double = 0.0, val step: Double = 0.0, val askedHz: Double = 0.0, val fifo: Int = 0)
@Serializable data class CarFile(val file: String, val boot: Long = 0, val kind: String = "stream", val firmware: String = "")
@Serializable data class SoundFile(val file: String, val test: String, val label: String, val startNs: Long, val rate: Int = 48000, val source: String = "")
/** Something about the recording itself that whoever reads it must know. */
@Serializable data class Flag(val kind: String, val tNs: Long = 0, val text: String = "", val test: String = "")
/** What turns the phone's axes into the car's from a moment on. */
@Serializable data class Placed(val tNs: Long, val place: String, val matrix: List<Double>, val gravity: List<Double> = emptyList(), val ringHz: Double = Double.NaN, val ringOk: Boolean = false)

@Serializable data class SessionInfo(
    val id: String, val startWallMs: Long, val startNs: Long = 0, val endNs: Long = 0, val open: Boolean = false,
    val app: String = "", val phone: String = "", val android: String = "", val sensors: List<SensorInfo> = emptyList(),
    /** The sensors' clock less the phone's boot clock, ns, at the start and at the end. */
    val sensorClockStart: Long = 0, val sensorClockEnd: Long = 0,
    val config: Config = Config(), val placed: List<Placed> = emptyList(), val cars: List<CarFile> = emptyList(), val sounds: List<SoundFile> = emptyList(),
    val title: String = "", val notes: String = "", val repairs: List<String> = emptyList(), val km: Double = Double.NaN, val kind: String = "guided", val recovered: Boolean = false, val demo: Boolean = false,
)

/** One session's folder. */
class SessionDir(val dir: File) {
    val id get() = dir.name
    fun file(name: String) = File(dir, name)
    val infoFile get() = file("session.json")
    @Synchronized fun info(): SessionInfo = Config.json.decodeFromString(SessionInfo.serializer(), infoFile.readText())
    @Synchronized fun save(i: SessionInfo) { write(infoFile, Config.json.encodeToString(SessionInfo.serializer(), i.copy(config = i.config.withoutSecrets()))) }
    @Synchronized fun edit(change: (SessionInfo) -> SessionInfo): SessionInfo { val i = change(info()); save(i); return i }

    fun writer(sensor: String, columns: Int) = RawWriter(file("$sensor.raw"), columns)
    fun reader(sensor: String) = RawReader.open(file("$sensor.raw"))

    /** Lists that only grow: a line each. A line cut off by a crash is left out. */
    private fun <T> lines(name: String, s: kotlinx.serialization.KSerializer<T>): List<T> = file(name).takeIf { it.exists() }?.readLines()?.mapNotNull { l -> try { LINE.decodeFromString(s, l) } catch (_: Exception) { null } } ?: emptyList()
    @Synchronized private fun <T> append(name: String, s: kotlinx.serialization.KSerializer<T>, v: T) { FileOutputStream(file(name), true).use { it.write((LINE.encodeToString(s, v) + "\n").toByteArray()) } }
    fun add(s: Segment) = append("segments.jsonl", Segment.serializer(), s)
    fun add(m: Marker) = append("markers.jsonl", Marker.serializer(), m)
    fun add(f: Flag) = append("flags.jsonl", Flag.serializer(), f)
    fun add(e: Exchange) = append("sync.jsonl", Exchange.serializer(), e)
    fun segments() = lines("segments.jsonl", Segment.serializer())
    /** The last word on a marker counts: its kind is asked after it was made. */
    fun markers() = lines("markers.jsonl", Marker.serializer()).associateBy { it.tNs to it.source }.values.sortedBy { it.tNs }
    fun flags() = lines("flags.jsonl", Flag.serializer())
    fun exchanges() = lines("sync.jsonl", Exchange.serializer())

    fun saveSummary(s: Summary) = write(file("results.json"), Config.json.encodeToString(Summary.serializer(), s))
    fun summary(): Summary? = try { file("results.json").takeIf { it.exists() }?.let { Config.json.decodeFromString(Summary.serializer(), it.readText()) } } catch (_: Exception) { null }
    fun size() = dir.walk().filter { it.isFile }.sumOf { it.length() }

    companion object {
        internal val LINE = kotlinx.serialization.json.Json { ignoreUnknownKeys = true; allowSpecialFloatingPointValues = true; encodeDefaults = true }
        /** Written beside and put in place, so that a crash leaves the old one. */
        fun write(f: File, text: String) { val t = File(f.path + ".tmp"); FileOutputStream(t).use { it.write(text.toByteArray()); it.fd.sync() }; if (!t.renameTo(f)) { f.delete(); check(t.renameTo(f)) { "could not write ${f.name}" } } }
        fun name(wallMs: Long, zone: java.time.ZoneId = java.time.ZoneId.systemDefault()): String = "shake_" + java.time.format.DateTimeFormatter.ofPattern("yyyyMMdd-HHmm").format(java.time.Instant.ofEpochMilli(wallMs).atZone(zone))
        /** A new folder; two in one minute get a letter. */
        fun create(root: File, wallMs: Long): SessionDir { val n = name(wallMs); for (x in listOf("") + ('b'..'z').map { "$it" }) { val d = File(root, n + x); if (d.mkdirs()) return SessionDir(d) }; error("no room for a session at $n") }
        fun all(root: File): List<SessionDir> = root.listFiles()?.filter { File(it, "session.json").exists() }?.sortedByDescending { it.name }?.map { SessionDir(it) } ?: emptyList()
        /** Sessions a crash or a dead battery cut off: closed at their last sample. */
        fun recover(root: File): List<SessionDir> = all(root).filter { try { it.info().open } catch (_: Exception) { false } }.onEach { s ->
            val end = listOf("accel", "gyro").mapNotNull { k -> s.reader(k)?.let { r -> if (r.n > 0) r.t(r.n - 1) else null } }.maxOrNull() ?: s.info().startNs
            s.add(Flag("crash", end, "the recording was cut off and recovered"))
            s.edit { it.copy(open = false, endNs = end, recovered = true) }
        }
    }
}

/** A recording that grows page by page, readable at any moment. */
class CarWriter(file: File, firmware: String) : Closeable {
    private val out: OutputStream
    init { val new = !file.exists() || file.length() < CanRec.HEADER; out = BufferedOutputStream(FileOutputStream(file, true), 1 shl 15); if (new) out.write(CanRec.headerBytes(firmware)) }
    @Synchronized fun page(p: ByteArray) { out.write(p) }
    @Synchronized fun flush() = out.flush()
    @Synchronized override fun close() = out.close()
}
