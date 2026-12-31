package shake.core

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FilterOutputStream
import java.io.OutputStream
import java.security.MessageDigest
import java.util.zip.Deflater
import java.util.zip.DeflaterOutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class VinFound(where: String) : Exception("the car's number was found in $where: nothing was exported")

@Serializable data class PartInfo(val file: String, val bytes: Long, val fromNs: Long, val toNs: Long, val holds: List<String>)
class ExportResult(val parts: List<File>, val info: List<PartInfo>, val blanked: VinGuard.Blanked)

/**
 * One session as zip files of at most so many MB, each of which opens on its own: the manifest, the README, the
 * marks, the clock's exchanges and the tests are in all of them, and the big files hold that part's stretch of time.
 * Cut between tests, never inside one.
 */
class Exporter(private val s: SessionDir, private val cfg: Config, private val out: File, private val diary: Diary = Diary(), private val photos: File? = null,
               private val withSound: Boolean = cfg.export.sound, private val withCar: Boolean = cfg.export.recording, private val step: (T2) -> Unit = {}) {
    private val info = s.info()
    private val limit = (cfg.export.partMb * 1_000_000).toLong()
    private val segs = s.segments()

    /** A piece of time that stays whole. */
    private class Chunk(val from: Long, val to: Long, var bytes: Long = 0)
    private class Entry(val name: String, val write: (OutputStream) -> Unit)

    private class Counting(o: OutputStream) : FilterOutputStream(o) { var n = 0L; override fun write(b: Int) { n++; out.write(b) }; override fun write(b: ByteArray, off: Int, len: Int) { n += len; out.write(b, off, len) } }
    private object Nowhere : OutputStream() { override fun write(b: Int) {}; override fun write(b: ByteArray, off: Int, len: Int) {} }
    private fun packed(write: (OutputStream) -> Unit): Long { val c = Counting(Nowhere); val d = Deflater(6, true); DeflaterOutputStream(c, d, 1 shl 15).use(write); d.end(); return c.n }

    private val accel = s.reader("accel"); private val gyro = s.reader("gyro"); private val grav = s.reader("gravity"); private val rotv = s.reader("rotation")
    private val extra = listOf("accel_raw" to "t_ns,x,y,z,bias_x,bias_y,bias_z", "gyro_raw" to "t_ns,x,y,z,bias_x,bias_y,bias_z", "magnet" to "t_ns,x,y,z", "baro" to "t_ns,hpa", "gps" to "t_ns,speed_kmh,accuracy_kmh,lat,lon", "health" to "t_ns,battery_percent,battery_c,free_mb,thermal")
        .mapNotNull { (k, h) -> s.reader(k)?.let { Triple(k, h, it) } }

    fun run(): ExportResult {
        val work = File(out, ".work").apply { deleteRecursively(); mkdirs() }
        try {
            return pack(work)
        } catch (e: Throwable) {
            out.listFiles()?.filter { it.name.startsWith(s.id) }?.forEach { it.delete() }
            throw e
        } finally { work.deleteRecursively() }
    }

    private fun pack(work: File): ExportResult {
        out.listFiles()?.filter { it.name.startsWith(s.id) }?.forEach { it.delete() }
        // The car's recordings first: blanked, searched again, and only that copy is used from here on.
        step(T2("Blanking the car's number", "מוחק את מספר הרכב"))
        var blanked = VinGuard.Blanked(0, 0, emptyMap())
        val cars = if (!withCar) emptyList() else info.cars.mapIndexedNotNull { i, f ->
            val src = s.file(f.file)
            if (!src.exists() || src.length() <= CanRec.HEADER) return@mapIndexedNotNull null
            val dst = File(work, "car$i.bin")
            val b = dst.outputStream().buffered(1 shl 16).use { o -> VinGuard.copy({ src.inputStream().buffered(1 shl 16) }, o) }
            blanked = VinGuard.Blanked(blanked.frames + b.frames, blanked.messages + b.messages, (blanked.byId.toList() + b.byId.toList()).groupBy({ it.first }, { it.second }).mapValues { it.value.sum() })
            dst.inputStream().buffered(1 shl 16).use { VinGuard.findIn(it) }?.let { throw VinFound("the car's recording ($it)") }
            CarParts(dst, if (info.cars.size > 1) "car_${i + 1}.bin" else "car.bin", f)
        }
        val clocks = ClockMap.fit(s.exchanges(), cfg.box.syncKeep)

        val chunks = cut(cars, clocks)
        step(T2("Measuring the parts", "מודד את החלקים"))
        for ((i, c) in chunks.withIndex()) { c.bytes = timed(c.from, c.to, cars, clocks, 0.0).sumOf { packed(it.write) + 200 }; if (i % 5 == 4) step(T2("Measuring the parts: ${i + 1} of ${chunks.size}", "מודד את החלקים: ${i + 1} מתוך ${chunks.size}")) }
        val common = common(clocks)
        val once = once()
        val fixed = common.sumOf { packed(it.write) + 200 } + 12_000
        val first = once.sumOf { packed(it.write) + 200 }
        // As many whole pieces as fit, in order.
        val groups = ArrayList<MutableList<Chunk>>()
        var room = 0L
        for (c in chunks) { val left = limit - fixed - (if (groups.size <= 1) first else 0); if (groups.isEmpty() || room + c.bytes > left * 0.985) { groups += ArrayList<Chunk>(); room = 0 }; groups.last() += c; room += c.bytes }
        if (groups.isEmpty()) groups += ArrayList<Chunk>()

        class Part(val name: String, val from: Long, val to: Long, val entries: List<Entry>)
        val parts = ArrayList<Part>()
        for ((i, g) in groups.withIndex()) {
            val from = g.firstOrNull()?.from ?: 0; val to = g.lastOrNull()?.to ?: 0
            parts += Part("", from, to, (if (i == 0) once else emptyList()) + if (g.isEmpty()) emptyList() else timed(from, to, cars, clocks))
        }
        for (p in photoParts(fixed)) parts += Part("_photos", 0, 0, p)
        if (withSound) for (p in soundParts(work, fixed)) parts += Part("_sound", 0, 0, p)
        val names = parts.mapIndexed { i, p -> "${s.id}${p.name}_part${i + 1}of${parts.size}.zip" }
        val list = parts.mapIndexed { i, p -> PartInfo(names[i], 0, p.from, p.to, p.entries.map { it.name }) }
        val files = ArrayList<File>()
        for ((i, p) in parts.withIndex()) {
            step(T2("Packing part ${i + 1} of ${parts.size}", "אורז חלק ${i + 1} מתוך ${parts.size}"))
            files += zip(File(out, names[i]), common + p.entries, i, list, clocks, blanked)
        }
        // Each part once more, as whoever opens it would find it.
        step(T2("Checking every part", "בודק כל חלק"))
        for (f in files) check(f)
        return ExportResult(files, list.mapIndexed { i, p -> p.copy(bytes = files[i].length()) }, blanked)
    }

    /** Where a cut may fall: between tests; and in what no test covers, every so often. */
    private fun cut(cars: List<CarParts>, clocks: List<ClockMap>): List<Chunk> {
        val ends = ArrayList<Long>()
        for (r in listOfNotNull(accel, gyro)) if (r.n > 0) { ends += r.t(0); ends += r.t(r.n - 1) }
        // No phone in it: the car's own time stands in for it, as the README says.
        if (ends.isEmpty()) { val c = cars.firstOrNull() ?: return emptyList(); ends += c.first * 1000; ends += c.last * 1000 }
        // The box may have begun long before the phone, and what it recorded then is in the results too.
        else for (c in cars) clocks.firstOrNull { it.boot == c.f.boot && c.f.boot != 0L }?.let { m -> ends += m.toPhone(c.first.toDouble()); ends += m.toPhone(c.last.toDouble()) }
        val from = ends.min(); val to = ends.max()
        // Tests that overlap - several driving tests at once - are one block.
        val blocks = ArrayList<LongArray>()
        for (g in segs.filter { it.endNs > it.startNs }.sortedBy { it.startNs }) { val a = g.startNs - PAD; val b = g.endNs + PAD; val l = blocks.lastOrNull(); if (l != null && a <= l[1]) l[1] = maxOf(l[1], b) else blocks += longArrayOf(a, b) }
        val every = (cfg.export.chunkS * 1e9).toLong()
        val cuts = sortedSetOf(from)
        var t: Long = from
        for (b in blocks + longArrayOf(to, to)) {
            while (t + every < b[0]) { t += every; cuts += t }
            if (b[0] in from + 1 until to) cuts += b[0]
            if (b[1] in from + 1 until to) cuts += b[1]
            t = maxOf(t, b[1])
        }
        val c = cuts.toList()
        return c.mapIndexed { i, a -> Chunk(a, if (i + 1 < c.size) c[i + 1] else to + 1) }
    }

    /** The big files, of one stretch of time. */
    private fun timed(from: Long, to: Long, cars: List<CarParts>, clocks: List<ClockMap>, padUs: Double = 2e6): List<Entry> {
        val e = ArrayList<Entry>()
        accel?.let { e += Entry("accel.csv") { o -> csv(o, "t_ns,x,y,z", it, 3, from, to) } }
        gyro?.let { e += Entry("gyro.csv") { o -> csv(o, "t_ns,x,y,z", it, 3, from, to) } }
        if (grav != null || rotv != null) e += Entry("orientation.csv") { o -> orientation(o, from, to) }
        for ((k, h, r) in extra) e += Entry("$k.csv") { o -> csv(o, h, r, r.columns, from, to) }
        for (c in cars) {
            val m = clocks.firstOrNull { it.boot == c.f.boot && c.f.boot != 0L }
            // Without a common clock the recording is divided by its own share of the time.
            val (a, b) = when { m != null -> m.toBox(from) - padUs to m.toBox(to) + padUs; accel == null -> from / 1000.0 to to / 1000.0
                else -> { val t0 = accel.t(0); val t1 = accel.t(accel.n - 1); val f = { x: Long -> c.first + (c.last + 1 - c.first) * ((x - t0).toDouble() / (t1 - t0 + 1)).coerceIn(0.0, 1.0) }; f(from) to f(to) } }
            if (c.any(a, b)) e += Entry(c.name) { o -> c.write(o, a, b) }
        }
        return e
    }

    /** A recording, taken apart at its sectors: each begins with a sync and reads on its own. */
    private class CarParts(private val file: File, val name: String, val f: CarFile) {
        private val at = ArrayList<Long>(); private val time = ArrayList<Long>()
        val first get() = time.firstOrNull() ?: 0L
        var last = 0L; private set
        init {
            file.inputStream().buffered(1 shl 16).use { s ->
                val h = ByteArray(CanRec.HEADER); CanRec.readFully(s, h)
                val p = ByteArray(CanRec.PAGE); var n = CanRec.HEADER.toLong()
                while (CanRec.readFully(s, p) == CanRec.PAGE) { if (p[0] == 0xFF.toByte()) break; if (p[0] == 0xE1.toByte()) { at += n; time += CanRec.u64(p, 1) }; n += CanRec.PAGE }
                at += n
                last = (time.lastOrNull() ?: 0L) + 700_000
            }
        }
        private fun takes(i: Int, a: Double, b: Double) = time[i] < b && (if (i + 1 < time.size && time[i + 1] >= time[i]) time[i + 1] else time[i] + 700_000) > a
        fun any(a: Double, b: Double) = time.indices.any { takes(it, a, b) }
        fun write(o: OutputStream, a: Double, b: Double) {
            java.io.RandomAccessFile(file, "r").use { r ->
                val h = ByteArray(CanRec.HEADER); r.readFully(h); o.write(h)
                for (i in time.indices) if (takes(i, a, b)) { val x = ByteArray((at[i + 1] - at[i]).toInt()); r.seek(at[i]); r.readFully(x); o.write(x) }
            }
        }
    }

    private fun csv(o: OutputStream, head: String, r: RawReader, columns: Int, from: Long, to: Long) {
        val w = Lines(o, head)
        for (i in r.from(from) until r.from(to)) { w.long(r.t(i)); for (k in 0 until columns) w.float(r.v(i, k)); w.end() }
        w.flush()
    }
    private fun orientation(o: OutputStream, from: Long, to: Long) {
        val w = Lines(o, "t_ns,gx,gy,gz,qx,qy,qz,qw")
        // Two sensors, each with its own times: a row for every reading, the other's columns empty.
        val g = grav; val q = rotv
        var i = g?.from(from) ?: 0; var j = q?.from(from) ?: 0
        val gi = g?.from(to) ?: 0; val qj = q?.from(to) ?: 0
        while (i < gi || j < qj) {
            val a = if (i < gi) g!!.t(i) else Long.MAX_VALUE; val b = if (j < qj) q!!.t(j) else Long.MAX_VALUE
            val same = kotlin.math.abs(a - b) < 1000 && a != Long.MAX_VALUE
            w.long(minOf(a, b))
            for (k in 0..2) if (a <= b || same) w.float(g!!.v(i, k)) else w.none()
            for (k in 0..3) if (b < a || same) w.float(q!!.v(j, k)) else w.none()
            w.end()
            if (a <= b || same) i++; if (b < a || same) j++
        }
        w.flush()
    }

    private fun common(clocks: List<ClockMap>): List<Entry> {
        val ex = s.exchanges()
        val used = clocks.flatMap { it.used }.toSet()
        val e = arrayListOf(
            Entry("README.txt") { it.write(readme().toByteArray()) },
            Entry("sync.csv") { o -> val w = Lines(o, "boot_id,t1_ns,t2_us,t3_us,t4_ns,used"); ex.forEachIndexed { i, x -> w.long(x.boot); w.long(x.t1); w.long(x.t2); w.long(x.t3); w.long(x.t4); w.long(if (i in used) 1 else 0); w.end() }; w.flush() },
            Entry("segments.csv") { o -> val w = Lines(o, "test,position,start_ns,end_ns,valid_s,flags,note,step,round"); for (x in segs.sortedBy { it.startNs }) { w.text(x.test); w.text(x.place); w.long(x.startNs); w.long(x.endNs); w.text("%.3f".format(java.util.Locale.ROOT, x.validS)); w.text(x.flags); w.text(x.note); w.text(x.label); w.long(x.round.toLong()); w.end() }; w.flush() },
            Entry("markers.csv") { o -> val w = Lines(o, "t_ns,source,type,note"); for (x in s.markers()) { w.long(x.tNs); w.text(x.source); w.text(x.type); w.text(x.note); w.end() }; w.flush() },
        )
        return e
    }
    private fun once(): List<Entry> {
        val e = ArrayList<Entry>()
        s.summary()?.let { sm ->
            e += Entry("summary.json") { it.write(text(tidy(Config.json.encodeToJsonElement(Summary.serializer(), sm.copy(report = emptyList()))))) }
            if (sm.report.isNotEmpty()) e += Entry("checks.json") { it.write(text(tidy(JsonArray(sm.report.map { l -> Config.json.encodeToJsonElement(ReportLine.serializer(), l).let { j -> JsonObject((j as JsonObject) + ("recorded" to JsonPrimitive(l.recorded))) } })))) }
            if (sm.starts.isNotEmpty()) e += Entry("starts.csv") { o -> val w = Lines(o, "t_us,crank_s,crank_rpm,first_peak_rpm,coolant_c,outside_c,rpm_after_10s,hours_since_last"); for (x in sm.starts) { w.long(x.tUs); for (v in listOf(x.crankS, x.crankRpm, x.firstPeak, x.coolant, x.outside, x.rpmAfter10s, x.hoursSince)) if (v.isNaN()) w.none() else w.text("%.2f".format(java.util.Locale.ROOT, v)); w.end() }; w.flush() }
        }
        val d = mine()
        if (d.isNotEmpty()) e += Entry("diary.json") { it.write(text(tidy(Config.json.encodeToJsonElement(Diary.serializer(), Diary(d))))) }
        return e
    }
    private fun mine() = diary.entries.filter { s.id in it.sessions }

    private fun photoParts(fixed: Long): List<List<Entry>> {
        val dir = photos ?: return emptyList()
        val files = mine().flatMap { it.photos }.distinct().map { File(dir, it) }.filter { it.exists() }
        return pile(files.map { f -> f.length() to Entry("photos/${f.name}") { o -> o.write(Jpeg.bare(f.readBytes())) } }, fixed)
    }
    private fun soundParts(work: File, fixed: Long): List<List<Entry>> {
        val room = limit - fixed - 100_000
        val done = ArrayList<Pair<Long, Entry>>()
        for ((i, x) in info.sounds.withIndex()) {
            val pcm = Work.pcm(s.file(x.file)) ?: continue
            step(T2("Sound ${i + 1} of ${info.sounds.size}", "קול ${i + 1} מתוך ${info.sounds.size}"))
            // One too long for a part is cut where it has to be, and its name says from when.
            fun add(from: Int, to: Int, tail: String) {
                val f = File(work, "s$i$tail.flac")
                f.outputStream().buffered().use { Flac.encode(pcm.copyOfRange(from, to), x.rate, it) }
                if (f.length() > room && to - from > x.rate * 4) { f.delete(); val m = from + (to - from) / 2; add(from, m, "${tail}a"); add(m, to, "${tail}b"); return }
                val name = "audio_${safe(x.test)}_${safe(x.label)}_${x.startNs + from * 1_000_000_000L / x.rate}.flac"
                done += f.length() to Entry(name) { o -> f.inputStream().use { it.copyTo(o) } }
            }
            add(0, pcm.size, "")
        }
        return pile(done, fixed)
    }
    private fun pile(all: List<Pair<Long, Entry>>, fixed: Long): List<List<Entry>> {
        val out = ArrayList<MutableList<Entry>>(); var n = 0L
        for ((size, e) in all) { if (out.isEmpty() || n + size + 1000 > limit - fixed - 50_000) { out += ArrayList<Entry>(); n = 0 }; out.last() += e; n += size + 1000 }
        return out
    }
    private fun safe(x: String) = x.replace(Regex("[^A-Za-z0-9]+"), "-").trim('-').ifEmpty { "x" }

    private fun zip(f: File, entries: List<Entry>, index: Int, list: List<PartInfo>, clocks: List<ClockMap>, blanked: VinGuard.Blanked): File {
        val sums = LinkedHashMap<String, Pair<Long, String>>()
        ZipOutputStream(f.outputStream().buffered(1 shl 16)).use { z ->
            z.setLevel(6)
            for (e in entries) {
                z.putNextEntry(ZipEntry(e.name).apply { time = 315_619_200_000L })
                val md = MessageDigest.getInstance("SHA-256")
                val c = Counting(object : FilterOutputStream(z) { override fun write(b: Int) { md.update(b.toByte()); out.write(b) }; override fun write(b: ByteArray, off: Int, len: Int) { md.update(b, off, len); out.write(b, off, len) }; override fun flush() {} })
                e.write(c); c.flush()
                z.closeEntry()
                sums[e.name] = c.n to md.digest().joinToString("") { "%02x".format(it) }
            }
            z.putNextEntry(ZipEntry("manifest.json").apply { time = 315_619_200_000L })
            z.write(manifest(index, list, sums, clocks, blanked))
            z.closeEntry()
        }
        return f
    }
    private fun manifest(index: Int, list: List<PartInfo>, sums: Map<String, Pair<Long, String>>, clocks: List<ClockMap>, blanked: VinGuard.Blanked): ByteArray {
        val sm = s.summary()
        fun el(x: List<String>) = JsonArray(x.map { JsonPrimitive(it) })
        fun d(x: Double) = if (x.isNaN() || x.isInfinite()) JsonNull else JsonPrimitive(x)
        val j = buildJsonObject {
            put("schema", 1); put("session", s.id); put("app", info.app); put("part", index + 1); put("parts", list.size)
            put("this_part", buildJsonObject { put("from_ns", list[index].fromNs); put("to_ns", list[index].toNs) })
            put("all_parts", JsonArray(list.map { p -> buildJsonObject { put("file", p.file); put("from_ns", p.fromNs); put("to_ns", p.toNs); put("holds", el(p.holds)) } }))
            put("started_utc", java.time.Instant.ofEpochMilli(info.startWallMs).toString()); put("start_ns", info.startNs); put("end_ns", info.endNs); put("kind", info.kind); put("made_up", info.demo); put("recovered", info.recovered)
            put("title", info.title); put("notes", info.notes); put("repairs_since_last_session", el(info.repairs)); put("odometer_km", d(info.km))
            put("phone", buildJsonObject { put("model", info.phone); put("android", info.android); put("sensor_clock_less_boot_clock_ns", JsonArray(listOf(JsonPrimitive(info.sensorClockStart), JsonPrimitive(info.sensorClockEnd)))) })
            put("sensors", JsonArray(info.sensors.map { x -> val q = sm?.quality?.sensors?.firstOrNull { it.key == x.key }; buildJsonObject { put("key", x.key); put("name", x.name); put("vendor", x.vendor); put("range", d(x.range)); put("resolution", d(x.step)); put("asked_hz", d(x.askedHz)); put("real_hz", d(q?.hz ?: Double.NaN)); put("samples", q?.samples ?: s.reader(x.key)?.n ?: 0); put("gaps", q?.gaps ?: 0); put("longest_gap_ms", d(q?.longestGapMs ?: Double.NaN)) } }))
            put("axes", buildJsonObject {
                put("car", "X forward, Y left, Z up; car = matrix x phone, matrix row by row")
                put("placed", JsonArray(info.placed.map { p -> buildJsonObject { put("from_ns", p.tNs); put("place", p.place); put("matrix", JsonArray(p.matrix.map { JsonPrimitive(it) })); put("gravity_phone_axes", JsonArray(p.gravity.map { JsonPrimitive(it) })); put("mount_ring_hz", d(p.ringHz)); put("mount_ok", p.ringOk) } }))
            })
            put("sync", JsonArray(clocks.map { k -> buildJsonObject { put("boot_id", k.boot); put("kind", k.kind); put("worst_ms", d(k.worstMs)); put("drift_ppm", d(k.driftPpm)); put("exchanges_used", k.used.size)
                put("box_us_at_start", d(k.toBox(info.startNs))); put("box_us_per_phone_us", d(1 + k.driftPpm / 1e6)) } }))
            put("sync_result", sm?.results?.sync ?: "none")
            put("recordings", JsonArray(info.cars.mapIndexed { i, c -> buildJsonObject { put("file", if (info.cars.size > 1) "car_${i + 1}.bin" else "car.bin"); put("boot_id", c.boot); put("came_by", c.kind); put("box_firmware", c.firmware) } }))
            put("sounds", JsonArray(info.sounds.map { x -> buildJsonObject { put("test", x.test); put("step", x.label); put("start_ns", x.startNs); put("rate", x.rate); put("source", x.source) } }))
            put("blanked", buildJsonObject { put("why", "answers holding the car's number"); put("frames", blanked.frames); put("answers", blanked.messages); put("by_can_id", JsonObject(blanked.byId.mapValues { JsonPrimitive(it.value) })) })
            put("quality", if (sm == null) JsonNull else tidy(Config.json.encodeToJsonElement(Quality.serializer(), sm.quality.copy(flags = sm.quality.flags.take(200)))))
            put("settings", Config.json.encodeToJsonElement(Config.serializer(), cfg.withoutSecrets()))
            put("files", JsonObject(sums.mapValues { (_, v) -> buildJsonObject { put("bytes", v.first); put("sha256", v.second) } }))
        }
        return text(j)
    }

    /** Opens a finished part and searches all of it. */
    private fun check(f: File) {
        if (f.length() > limit) step(T2("${f.name} is larger than asked: one test does not fit a part", "${f.name} גדול מהמבוקש: בדיקה אחת לא נכנסת לחלק"))
        java.util.zip.ZipFile(f).use { z ->
            for (e in z.entries()) {
                if (e.name.endsWith(".flac") || e.name.startsWith("photos/")) continue
                if (e.name.endsWith(".bin")) { z.getInputStream(e).buffered(1 shl 16).use { VinGuard.findIn(it) }?.let { throw VinFound("${e.name} ($it)") }; continue }
                z.getInputStream(e).use { i -> val b = ByteArray((1 shl 16) + 40); var keep = 0; while (true) { val n = i.read(b, keep, b.size - keep); if (n < 0) break; val all = keep + n; if (VinGuard.inBytes(b, all)) throw VinFound(e.name); keep = minOf(40, all); b.copyInto(b, 0, all - keep, all) } }
            }
        }
    }

    private fun readme(): String = """
        CAR SHAKE SESSION ${s.id}

        What this is
          How a car's body shook, recorded by a phone fixed to it, and what the car's own computers said on the CAN
          bus meanwhile, recorded by a box on the OBD port. Nothing in here was filtered, smoothed or resampled.
          Every zip opens on its own. manifest.json says which stretch of time it holds and what the others hold;
          put the rows of the same file from all parts one after the other for the whole session.
        ${if (info.demo) "\n          THIS SESSION IS MADE UP. It came from the app's demonstration, not from a car.\n" else ""}
        Clocks
          t_ns  nanoseconds on the phone's boot clock (Android elapsedRealtimeNanos).
          t_us  microseconds on the box's clock, zero when the box was switched on. In car.bin too.
          Each boot of the box is a clock of its own (boot_id). sync.csv holds every exchange: the phone sent at t1,
          the box had it at t2 and answered at t3, the phone had the answer at t4.
          offset_us = ((t2_us - t1_ns/1000) + (t3_us - t4_ns/1000)) / 2      round trip = (t4_ns - t1_ns)/1000 - (t3_us - t2_us)
          Fit a line offset(t1) through the rows with used = 1: box_us = phone_ns/1000 + offset.
          manifest.json "sync" has the fit the app used and its likely worst error. "estimated" means that there was no
          exchange and the engine's revs were matched instead: good for comparing at an engine speed, not for telling
          one cylinder from another.

        Axes and units
          accel.csv, gyro.csv, accel_raw.csv, gyro_raw.csv, magnet.csv: the phone's axes (x to its right, y to its top,
          z out of the screen). m/s2 with gravity in it, rad/s, microtesla. The _raw files are Android's uncalibrated
          sensors with the bias it estimates in columns of its own.
          Car axes are X forward, Y left, Z up: car = matrix x phone, with the matrix that manifest.json "axes" gives
          from each moment on.
          orientation.csv: gravity (m/s2) and the rotation vector; an empty column was not read at that time.
          baro.csv hPa. gps.csv only if it was switched on. health.csv the phone's battery and temperature.

        Tests and marks
          segments.csv: each row is a stretch in which the state that test asks for held ("valid_s" seconds). A test can
          have many. What the tests ask for is in manifest.json under settings, tests.
          markers.csv: "I felt it", at the moment of pressing. What was felt came before it.

        The car's recording, car.bin
          Format CANREC1 version 3, read by canrec.py from the project's master/tools. Frames marked TX are the box's own
          requests. Answers holding the car's number were blanked; how many is in the manifest.
          Where the signals sit is in manifest.json, settings, car, signals: bits counted from byte 0's lowest; a
          big-endian signal starts at its highest bit. value = raw x scale + offset.
          load index = raw fuel quantity / engine speed, worked out here, not by the car.
          Without phone files the times of the parts are the box's, times 1000.

        Results, summary.json (part 1)
          Orders are events per turn of the engine: 0.5 one cylinder, 1 once a turn, 2 every firing.
          Engine speed is held on a grid of ${cfg.analysis.gridMs} ms, summed up to the crank's angle; each signal less its mean over
          two turns; windows of ${cfg.analysis.idleWindowS} s at idle and ${cfg.analysis.driveWindowS} s driving in which the state held for ${(cfg.analysis.windowFraction * 100).toInt()}% of the time;
          size = |2/N sum x exp(-j n angle)|, the three axes together as the root of the sum of squares; medians over the
          windows. "floor" is the same at ${cfg.analysis.floorOffsets.joinToString(", ")} from the order; "real" means at least ${cfg.analysis.realTimesFloor} times it.
          "lo" and "hi" hold the median in ${cfg.analysis.rangePercent.toInt()}% of ${cfg.analysis.resamples} redraws of whole windows.
          Engine ripple is in rpm and only order 0.5 of it means anything: the car updates its speed once a firing.
          A missing value is null: that state was not recorded. No limit in here says "good" or "bad".
          tools/shake_report.py in the app's source opens these files and draws the main results again.
    """.trimIndent() + "\n"

    companion object {
        private const val PAD = 500_000_000L
        /** For readers other than this app: no NaN, and no more digits than mean anything. */
        fun tidy(e: JsonElement): JsonElement = when (e) {
            is JsonObject -> JsonObject(e.mapValues { tidy(it.value) })
            is JsonArray -> JsonArray(e.map { tidy(it) })
            is JsonNull -> e
            is JsonPrimitive -> if (e.isString) e else { val c = e.content; if (c == "NaN" || c.endsWith("Infinity")) JsonNull else if ('.' in c || 'E' in c) JsonPrimitive(java.math.BigDecimal(c).round(java.math.MathContext(6)).toDouble()) else e }
        }
        private val compact = kotlinx.serialization.json.Json { prettyPrint = false }
        fun text(e: JsonElement) = compact.encodeToString(JsonElement.serializer(), e).toByteArray()
    }

    /** Rows of numbers, quickly: an hour is some millions of them. */
    private class Lines(private val o: OutputStream, head: String) {
        private val b = StringBuilder(1 shl 16); private var fresh = true
        init { b.append(head).append('\n') }
        private fun sep() { if (!fresh) b.append(','); fresh = false }
        fun long(v: Long) { sep(); b.append(v) }
        /** The shortest text that reads back as the same number. */
        fun float(v: Float) { sep(); if (!v.isNaN()) { val s = v.toString(); b.append(s, 0, if (s.endsWith(".0")) s.length - 2 else s.length) } }
        fun none() { sep() }
        fun text(v: String) { sep(); if (v.any { it == ',' || it == '"' || it == '\n' || it == '\r' }) b.append('"').append(v.replace("\"", "\"\"").replace("\r", " ").replace("\n", " ")).append('"') else b.append(v) }
        fun end() { b.append('\n'); fresh = true; if (b.length > 60_000) flush() }
        fun flush() { o.write(b.toString().toByteArray()); b.setLength(0) }
    }
}

/** A photo without what the camera wrote about where and when: every APP1..APP15 and comment block taken out. */
object Jpeg {
    fun bare(b: ByteArray): ByteArray {
        if (b.size < 4 || b[0] != 0xFF.toByte() || b[1] != 0xD8.toByte()) throw IllegalArgumentException("not a JPEG photo")
        val o = ByteArrayOutputStream(b.size)
        o.write(b, 0, 2)
        var p = 2
        while (p + 4 <= b.size) {
            if (b[p] != 0xFF.toByte()) break
            val m = b[p + 1].toInt() and 255
            if (m == 0xFF) { p++; continue }
            if (m == 0xDA) {                                           // the picture itself, to its end; what is behind it stays out
                var e = b.size
                for (i in b.size - 2 downTo p) if (b[i] == 0xFF.toByte() && b[i + 1] == 0xD9.toByte()) { e = i + 2; break }
                o.write(b, p, e - p); return o.toByteArray()
            }
            val n = (b[p + 2].toInt() and 255 shl 8) or (b[p + 3].toInt() and 255)
            if (!(m in 0xE1..0xEF && m != 0xEE || m == 0xFE)) o.write(b, p, minOf(2 + n, b.size - p))
            p += 2 + n
        }
        return o.toByteArray()
    }
}
