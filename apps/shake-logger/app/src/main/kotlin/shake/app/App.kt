package shake.app

import android.app.Application
import android.os.Build
import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import shake.core.Config
import shake.core.Demo
import shake.core.DemoSession
import shake.core.Diary
import shake.core.DiaryBook
import shake.core.SessionDir
import shake.core.SessionInfo
import shake.core.Summary
import shake.core.T2
import shake.core.Work
import java.io.File
import java.util.concurrent.Executors

class ShakeApp : Application() {
    lateinit var store: Store private set
    lateinit var box: Box private set
    val nav = Nav()
    /** The recording under way, if there is one. */
    var recording by mutableStateOf<Recording?>(null)
    /** What the service is to begin: too large and too private for an intent. */
    @Volatile var plan: Plan? = null
    /** The screen that waits for the end of it. */
    var finished: ((String) -> Unit)? = null

    override fun onCreate() {
        super.onCreate()
        if (TroubleActivity.here()) return
        TroubleActivity.watch(this)
        store = Store(filesDir)
        box = Box(this) { store.config }
        store.refresh()
    }
}

/** What the app was asked to record. */
class Plan(val kind: String, val tests: List<shake.core.TestDef>, val place: String, val title: String = "")

class SessionRow(val dir: SessionDir, val info: SessionInfo, val bytes: Long, val worked: Boolean)
class Working(val id: String, val what: T2, val part: Float = -1f, val failed: String? = null)

/** Everything kept on the phone, and the work that takes a while. */
class Store(private val files: File) {
    val root = File(files, "sessions").apply { mkdirs() }
    val photos = File(files, "photos").apply { mkdirs() }
    private val configFile = File(files, "config.json")
    private val diaryFile = File(files, "diary.json")
    private val main = Handler(Looper.getMainLooper())
    /** One thing at a time: a session of an hour takes a good part of the memory there is. */
    private val keeper = Executors.newSingleThreadExecutor { Thread(it, "keep") }
    private val worker = Executors.newSingleThreadExecutor { Thread(it, "work").apply { priority = Thread.NORM_PRIORITY - 1 } }

    var config by mutableStateOf(load()); private set
    var diary by mutableStateOf(DiaryBook.load(diaryFile)); private set
    var sessions by mutableStateOf<List<SessionRow>>(emptyList()); private set
    var loaded by mutableStateOf(false); private set
    var recovered by mutableStateOf<List<String>>(emptyList())
    var working by mutableStateOf<Working?>(null); private set
    private val summaries = HashMap<String, Summary>()
    private var looked = false

    /** Settings from a newer or damaged file never stop the app: what does not fit is set aside and the shipped ones stand. */
    private fun load(): Config = try { if (configFile.exists()) Config.parse(configFile.readText()) else Config() } catch (_: Exception) { configFile.renameTo(File(configFile.path + ".bad")); Config() }
    /** The settings as a document, for the screens that show them one by one. */
    val tree by derivedStateOf { Config.tree(config) }
    val shipped by lazy { Config.tree(Config()) }
    // Written beside the screen, one after the other; one that a newer has overtaken is left out.
    fun set(c: Config) { config = c; keeper.execute { if (config === c) SessionDir.write(configFile, Config.text(c)) } }
    fun set(path: String, value: kotlinx.serialization.json.JsonElement) = set(Config.with(config, path, value))
    fun set(d: Diary) { diary = d; keeper.execute { if (diary === d) DiaryBook.save(diaryFile, d) } }

    fun refresh() = worker.execute {
        if (!looked) { looked = true; val r = SessionDir.recover(root).map { it.id }; if (r.isNotEmpty()) main.post { recovered = r } }
        val all = SessionDir.all(root).mapNotNull { d -> try { SessionRow(d, d.info(), d.size(), d.file("results.json").exists()) } catch (_: Exception) { null } }
        main.post { sessions = all; loaded = true }
    }
    fun row(id: String) = sessions.firstOrNull { it.dir.id == id }
    fun dir(id: String) = SessionDir(File(root, id))
    /** From memory or the flash; null when it was never worked out. Reads a file: not for the drawing thread's inner loops. */
    fun summary(id: String): Summary? = synchronized(summaries) { summaries[id] } ?: dir(id).summary()?.also { synchronized(summaries) { summaries[id] = it } }
    fun forget(id: String) { synchronized(summaries) { summaries.remove(id) } }

    /** Runs [job] behind the screens and says how it goes. */
    fun work(id: String, first: T2, done: () -> Unit = {}, job: (say: (T2) -> Unit) -> Unit) {
        working = Working(id, first)
        worker.execute {
            var bad: String? = null
            try { job { x -> main.post { working = Working(id, x) } } }
            catch (e: OutOfMemoryError) { bad = "This session is too long for this phone's memory. Export it and use the PC tools." }
            catch (e: Exception) { bad = e.message ?: e.javaClass.simpleName }
            main.post { if (bad != null) working = Working(id, first, failed = bad) else { working = null; done() } }
        }
    }
    fun dismiss() { working = null }

    fun analyse(id: String, done: () -> Unit = {}) = work(id, T2("Working it out", "מחשב"), { refresh(); done() }) { say ->
        val d = dir(id)
        // The session's own copy of the settings holds the car as it was; what the app is set to now decides the thresholds.
        val s = Work.run(d, d.info().config.copy(analysis = config.analysis, car = config.car, record = config.record, box = config.box, tests = merged(d.info().config)), say)
        d.saveSummary(s)
        synchronized(summaries) { summaries.keys.toList().dropLast(6).forEach { summaries.remove(it) }; summaries[id] = s }
    }
    /** The tests as they were recorded, and those added since. */
    private fun merged(c: Config) = c.tests + config.tests.filter { t -> c.tests.none { it.id == t.id } }

    fun delete(id: String) { worker.execute { File(root, id).deleteRecursively(); forget(id) }; refresh() }
    fun edit(id: String, change: (SessionInfo) -> SessionInfo) { worker.execute { dir(id).edit(change) }; refresh() }
    fun demo(done: (String) -> Unit) {
        var id = ""
        work("", T2("Making a demonstration session", "מכין מפגש הדגמה"), { refresh(); done(id) }) { say ->
            val now = System.currentTimeMillis()
            val b = DemoSession.make(root, now - 86_400_000, config, seed = 20)
            b.saveSummary(Work.run(b, config))
            val a = DemoSession.make(root, now, config, better = true, seed = 21)
            say(T2("Working it out", "מחשב"))
            a.saveSummary(Work.run(a, config)); id = b.id
        }
    }
    /** A recording of the box's opened by itself, or put beside a session that has none. */
    fun open(name: String, input: () -> java.io.InputStream, into: String?, done: (String) -> Unit) {
        var id = into ?: ""
        work(id, T2("Reading the recording", "קורא את ההקלטה"), { analyse(id) { done(id) } }) {
            val d = if (into != null) dir(into) else SessionDir.create(root, System.currentTimeMillis())
            val f = d.file(if (d.file("car.bin").exists()) "car_added.bin" else "car.bin")
            try {
                input().use { i -> f.outputStream().use { i.copyTo(it) } }
                f.inputStream().use { i -> val h = ByteArray(shake.core.CanRec.HEADER); var n = 0; while (n < h.size) { val k = i.read(h, n, h.size - n); if (k < 0) break; n += k }; shake.core.CanRec.header(h) }
            } catch (e: Exception) { f.delete(); if (into == null) d.dir.deleteRecursively(); throw IllegalArgumentException("$name: ${e.message}") }
            val car = shake.core.CarFile(f.name, 0, "file")
            if (into != null) d.edit { it.copy(cars = it.cars + car) }
            else d.save(SessionInfo(d.id, System.currentTimeMillis(), app = VERSION, config = config, cars = listOf(car), title = name, kind = "replay"))
            id = d.id
        }
    }

    companion object {
        val VERSION get() = "Shake Logger ${BuildConfig.VERSION_NAME}"
        val PHONE get() = "${Build.MANUFACTURER} ${Build.MODEL}"
    }
}
