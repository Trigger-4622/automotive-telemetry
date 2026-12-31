package shake.app

import android.annotation.SuppressLint
import android.app.NotificationManager
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.media.AudioManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.PowerManager
import android.os.Process
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import shake.core.Analyzer
import shake.core.CarFile
import shake.core.CarWriter
import shake.core.Exchange
import shake.core.Extras
import shake.core.Flag
import shake.core.GuidedRunner
import shake.core.Link
import shake.core.LiveCar
import shake.core.LiveShake
import shake.core.Marker
import shake.core.Placed
import shake.core.RawWriter
import shake.core.Recorded
import shake.core.Rotation
import shake.core.Segment
import shake.core.SensorInfo
import shake.core.SessionDir
import shake.core.SessionInfo
import shake.core.T2
import shake.core.TestDef
import shake.core.Track

/** What the screens show of a running recording: made anew ten times a second, never changed. */
class LiveState(
    val seconds: Double = 0.0, val accelHz: Double = 0.0, val gyroHz: Double = 0.0, val gaps: Int = 0,
    val box: Boolean = false, val values: Map<String, Double> = emptyMap(), val syncMs: Double = Double.NaN, val carSeconds: Double = 0.0,
    val guided: GuidedView? = null, val knocking: Double = 0.0, val ring: Extras.Ring? = null, val ringTried: Boolean = false,
    val marks: Int = 0, val lastMark: Marker? = null, val bars: DoubleArray? = null, val freeMb: Long = 0, val tempC: Double = Double.NaN,
    val moving: Boolean? = null, val movedPhone: Boolean = false, val sound: Boolean = false, val saving: T2? = null, val place: String = "",
)
class GuidedView(val name: T2, val how: T2, val say: T2, val phase: GuidedRunner.Phase, val left: Double, val seconds: Double, val missing: List<T2>, val part: Double, val index: Int, val count: Int,
                 val finished: Boolean, val manual: Boolean, val paused: Boolean, val side: List<Pair<T2, Double>>, val driving: Boolean)

/** One recording: sensors, sound, the box, the led tests. Each part writes as it comes and none waits for another. */
class Recording(private val app: ShakeApp, val plan: Plan) : SensorEventListener, BoxListener, GuidedRunner.Out {
    private val cfg = app.store.config
    val dir = SessionDir.create(app.store.root, System.currentTimeMillis())
    override val session get() = dir.id
    var live by mutableStateOf(LiveState()); private set
    /** The screen with the live bars asks for them; nobody else pays. */
    @Volatile var wantBars = false

    private val context: Context get() = app
    private val sensors = app.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    private val fast = HandlerThread("sensors", Process.THREAD_PRIORITY_URGENT_AUDIO).apply { start() }
    private val slow = HandlerThread("recording", Process.THREAD_PRIORITY_DEFAULT).apply { start() }
    private val tick = Handler(slow.looper)
    private val voice = Voice(app, cfg.ui.hebrew, cfg.ui.voice)
    private val mic = Mic(app, dir) { f -> dir.edit { it.copy(sounds = it.sounds + f) } }
    private val marks = Marks(app, cfg.ui.volumeKeyMarks, cfg.ui.mediaKeyMarks) { mark(it) }
    val voiceMissing get() = cfg.ui.voice && voice.hasLanguage == false

    private class Out(val writer: RawWriter, val columns: Int) { var n = 0; var last = 0L; var period = 0.0; @Volatile var hz = 0.0; var since = 0L; var count = 0 }
    private val outs = HashMap<Int, Out>()
    private val accelNow = LiveShake()
    private val car = LiveCar(cfg.car) { _, type, a, _ -> if (type == BOX_BUTTON) mark("box button", a) }
    private var gravityNow: FloatArray? = null

    private var runner: GuidedRunner? = null
    @Volatile private var place = plan.place
    private var placed: Placed? = null
    private var settleAt = SystemClock.elapsedRealtimeNanos() + 2_500_000_000
    private var stillSince = 0L
    private var movedFor = 0
    @Volatile private var movedPhone = false
    private var knockFrom = 0L
    private var ring: Extras.Ring? = null
    private var ringTried = false
    private var marksMade = 0
    private var lastMark: Marker? = null
    @Volatile private var gaps = 0
    private var beganNs = SystemClock.elapsedRealtimeNanos()
    @Volatile var stopping = false; private set
    private var said = HashSet<String>()
    private var freeMb = 0L
    private var tempC = Double.NaN
    private var bars: DoubleArray? = null
    private var gpsSpeed = Double.NaN
    private var gpsAt = 0L
    private var filter = -1

    /* ───── begin ───── */
    fun start() {
        val list = ArrayList<SensorInfo>()
        val r = cfg.record
        val us = if (r.accelHz > 0) 1_000_000 / r.accelHz else 0
        fun add(type: Int, key: String, columns: Int, period: Int, want: Boolean = true) {
            if (!want) return
            val s = sensors.getDefaultSensor(type) ?: return
            val o = Out(dir.writer(key, columns), columns)
            // A tenth of a second at a time: the sensor's own stamp says when it was, not the moment it comes.
            val ok = try { sensors.registerListener(this, s, period, 100_000, Handler(fast.looper)) } catch (_: SecurityException) { sensors.registerListener(this, s, maxOf(5000, period), 100_000, Handler(fast.looper)) }
            if (!ok) { o.writer.close(); dir.file("$key.raw").delete(); return }
            synchronized(outs) { outs[type] = o }
            list += SensorInfo(key, s.name, s.vendor, s.maximumRange.toDouble(), s.resolution.toDouble(), if (period > 0) 1e6 / period else if (s.minDelay > 0) 1e6 / s.minDelay else 0.0, s.fifoMaxEventCount)
        }
        add(Sensor.TYPE_ACCELEROMETER, "accel", 3, us)
        add(Sensor.TYPE_GYROSCOPE, "gyro", 3, us, r.gyro)
        add(Sensor.TYPE_ACCELEROMETER_UNCALIBRATED, "accel_raw", 6, us, r.uncalibrated)
        add(Sensor.TYPE_GYROSCOPE_UNCALIBRATED, "gyro_raw", 6, us, r.uncalibrated && r.gyro)
        add(Sensor.TYPE_MAGNETIC_FIELD, "magnet", 3, 0, r.magnetometer)
        add(Sensor.TYPE_PRESSURE, "baro", 1, 100_000, r.barometer)
        add(Sensor.TYPE_GRAVITY, "gravity", 3, 20_000)
        add(Sensor.TYPE_ROTATION_VECTOR, "rotation", 4, 20_000)
        val now = System.currentTimeMillis()
        val last = app.store.sessions.firstOrNull { it.info.kind != "replay" && !it.info.demo }?.info?.startWallMs ?: 0
        dir.save(SessionInfo(dir.id, now, beganNs, open = true, app = Store.VERSION, phone = Store.PHONE, android = Build.VERSION.RELEASE, sensors = list, config = cfg, title = plan.title, kind = plan.kind, repairs = app.store.diary.repairsSince(last)))
        if (cfg.record.gps) gps()
        quiet(true)
        app.box.watch()
        app.box.attach(this)
        health()
        tick.post(::beat)
    }

    /* ───── the sensors: as they come, with their own times ───── */
    /** The sensors' clock less the phone's boot clock where it is another one, else 0. Decided on the first readings, which are not kept. */
    @Volatile private var shift = Long.MIN_VALUE
    private var least = Long.MAX_VALUE
    private var seen = 0
    @Volatile private var clockStart = 0L
    private var leastLate = Long.MAX_VALUE

    override fun onAccuracyChanged(s: Sensor?, a: Int) {}
    override fun onSensorChanged(e: SensorEvent) {
        val late = SystemClock.elapsedRealtimeNanos() - e.timestamp
        if (shift == Long.MIN_VALUE) {
            least = minOf(least, late)
            if (e.sensor.type == Sensor.TYPE_ACCELEROMETER && ++seen >= 20) { clockStart = -least; shift = if (kotlin.math.abs(least) > 1_000_000_000) least else 0 }
            return
        }
        leastLate = minOf(leastLate, late)
        val t = e.timestamp + shift
        val o = synchronized(outs) { outs[e.sensor.type] } ?: return
        if (t <= o.last) return
        if (e.sensor.type == Sensor.TYPE_ACCELEROMETER) {
            if (o.last != 0L && o.period > 0 && t - o.last > (cfg.record.gapSamples + 0.5) * o.period) gaps++
            accelNow.add(t, e.values[0], e.values[1], e.values[2])
        } else if (e.sensor.type == Sensor.TYPE_GRAVITY) gravityNow = floatArrayOf(e.values[0], e.values[1], e.values[2])
        o.last = t
        o.writer.add(t, e.values)
        o.n++; o.count++
        if (o.since == 0L) { o.since = t; o.count = 0 } else if (t - o.since >= 1_000_000_000 && o.count > 0) { o.hz = o.count * 1e9 / (t - o.since); o.period = 1e9 / o.hz; o.since = t; o.count = 0 }
    }

    @SuppressLint("MissingPermission")
    private fun gps() {
        val m = app.getSystemService(Context.LOCATION_SERVICE) as LocationManager
        val both = cfg.record.gpsCoordinates
        val o = dir.writer("gps", if (both) 4 else 2)
        synchronized(outs) { outs[GPS] = Out(o, if (both) 4 else 2) }
        val l = object : LocationListener {
            override fun onLocationChanged(x: Location) {
                if (x.hasSpeed()) { gpsSpeed = x.speed * 3.6; gpsAt = SystemClock.elapsedRealtimeNanos() }
                o.add(x.elapsedRealtimeNanos, if (both) floatArrayOf(x.speed * 3.6f, x.accuracy, x.latitude.toFloat(), x.longitude.toFloat()) else floatArrayOf(x.speed * 3.6f, x.accuracy))
            }
            override fun onProviderDisabled(p: String) {}
            override fun onProviderEnabled(p: String) {}
            @Deprecated("Deprecated in Java") override fun onStatusChanged(p: String?, s: Int, b: android.os.Bundle?) {}
        }
        try { m.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000, 0f, l, slow.looper); gpsOff = { m.removeUpdates(l) } } catch (_: Exception) { flag("gps", "location is not allowed or not there") }
    }
    private var gpsOff: () -> Unit = {}

    /* ───── the box ───── */
    private class Boot(val pages: Link.Pages, val writer: CarWriter, val file: String)
    private val boots = HashMap<Long, Boot>()
    override fun from(boot: Long, firmware: String): Long = synchronized(boots) {
        boots.getOrPut(boot) {
            val name = if (boots.isEmpty()) "car.bin" else "car${boots.size + 1}.bin"
            if (boots.isNotEmpty()) flag("box", "the box restarted")
            dir.edit { it.copy(cars = it.cars + CarFile(name, boot, "stream", firmware)) }
            val w = CarWriter(dir.file(name), firmware)
            Boot(Link.Pages({ w.page(it) }, car), w, name)
        }.pages.next
    }
    override fun page(boot: Long, place: Long, page: ByteArray) {
        val b = synchronized(boots) { boots[boot] } ?: return
        b.pages.page(place, page)
        car.heard(SystemClock.elapsedRealtimeNanos())
    }
    override fun exchange(e: Exchange) { dir.add(e) }
    private fun value(key: String): Double {
        val now = SystemClock.elapsedRealtimeNanos()
        if (car.fresh(now)) { val v = car.value(key); if (!v.isNaN()) return v }
        return if (key == "speed" && now - gpsAt < 3_000_000_000) gpsSpeed else Double.NaN
    }

    /* ───── ten times a second ───── */
    private var beats = 0
    private fun beat() {
        if (stopping) return
        val now = SystemClock.elapsedRealtimeNanos()
        val fresh = car.fresh(now)
        val speed = value("speed")
        val g = runner
        g?.tick(now, ::value, fresh, voice.speaking)
        if (placed == null && now > settleAt) settle()
        if (knockFrom > 0 && now - knockFrom > KNOCK_S * 1_000_000_000L) knocked()
        sound(g)
        // Moved: only while the car stands where it stood when the phone was placed; another slope is no move.
        if (speed > 1 || !runner?.current?.test?.place.isNullOrEmpty()) { stillSince = 0; movedFor = 0 } else gravityNow?.let { a -> placed?.takeIf { stillSince != 0L && it.gravity.size == 3 && knockFrom == 0L }?.let { p ->
            val turned = Rotation.angle(p.gravity.toDoubleArray(), DoubleArray(3) { a[it].toDouble() })
            if (turned > cfg.record.movedDegrees) { if (++movedFor == 30) { movedPhone = true; flag("moved", "gravity turned ${"%.1f".format(java.util.Locale.ROOT, turned)}°") } } else movedFor = 0 } }
        if (beats % 10 == 9) { synchronized(outs) { outs.values.toList() }.forEach { try { it.writer.flush() } catch (e: java.io.IOException) { flag("storage", "could not write: ${e.message}") } }; synchronized(boots) { boots.values.toList() }.forEach { try { it.writer.flush() } catch (_: java.io.IOException) {} }; if (call()) flag("call", "a call") }
        if (beats % 100 == 99) health()
        if (wantBars && beats % 3 == 0) bars = bars(now)
        beats++
        live = LiveState(
            (now - beganNs) / 1e9, hz(Sensor.TYPE_ACCELEROMETER), hz(Sensor.TYPE_GYROSCOPE), gaps, fresh, if (fresh) cfg.car.signals.filter { it.live }.associate { it.key to value(it.key) } + ("load" to value("load")) else if (!speed.isNaN()) mapOf("speed" to speed) else emptyMap(),
            app.box.clock?.worstMs ?: Double.NaN, synchronized(boots) { boots.values.sumOf { it.pages.pages } } / 32.0, g?.let(::view), if (knockFrom > 0) KNOCK_S - (now - knockFrom) / 1e9 else 0.0, ring, ringTried, marksMade, lastMark,
            if (wantBars) bars else null, freeMb, tempC, if (speed.isNaN()) null else speed > cfg.ui.movingKmh, movedPhone, mic.on, null, place)
        if (cfg.record.maxMinutes > 0 && now - beganNs > cfg.record.maxMinutes * 60_000_000_000L) { flag("limit", "stopped by itself after ${cfg.record.maxMinutes} minutes"); context.startService(Intent(context, RecordingService::class.java).setAction(RecordingService.STOP)); return }
        tick.postDelayed(::beat, 100)
    }
    private fun hz(type: Int) = synchronized(outs) { outs[type]?.hz } ?: 0.0
    private fun view(g: GuidedRunner): GuidedView {
        val r = g.current ?: g.runs.last()
        val side = g.runs.size > 1 && g.runs.all { it.test.group == "driving" }
        return GuidedView(r.test.name, r.test.how, r.now.say, r.phase, r.left, r.now.seconds, r.missing, g.runs.sumOf { it.part } / g.runs.size, g.runs.indexOf(r), g.runs.size, g.finished, g.manual, g.paused,
            if (side) g.runs.map { it.test.name to it.part } else emptyList(), r.test.group == "driving")
    }
    private fun bars(now: Long): DoubleArray? {
        val a = accelNow.last(2.5)
        val r = car.recent("rpm", 4.0)
        if (r.n == 0 || !car.fresh(now)) return null
        val m = app.box.clock
        val out = Track(r.n + 1)
        for (i in 0 until r.n) out.add(if (m != null) m.toPhone(r.t[i].toDouble()) / 1000 else r.t[i] - car.last + car.heardNs / 1000, r.v[i])
        return LiveShake.orders(a, out, cfg.analysis.orders)
    }
    private fun sound(g: GuidedRunner?) {
        val wish = cfg.record.sound
        if (wish == "off") return mic.want(null)
        val r = g?.current
        if (r != null && r.test.sound && (r.phase == GuidedRunner.Phase.SETTLE || r.phase == GuidedRunner.Phase.MEASURE)) mic.want(r.test.id, r.now.label)
        else if (wish == "always") mic.want("free", "part${(SystemClock.elapsedRealtimeNanos() - beganNs) / 300_000_000_000L + 1}") else mic.want(null)
    }

    /* ───── where the phone lies ───── */
    /** Gravity over the last two seconds gives the car's axes; the phone's top points at the front of the car. */
    private fun settle() {
        val a = accelNow.last(2.0)
        val g = shake.core.Work.gravity(a, 0, a.n) ?: return
        val p = Placed(a.t[0], place, Rotation.fromGravity(g[0], g[1], g[2]).m.toList(), g.toList(), ring?.hz ?: Double.NaN, ring?.let { it.enough && it.hz >= cfg.record.mountMinHz } ?: false)
        placed = p; stillSince = a.t[0]; movedFor = 0; movedPhone = false
        dir.edit { it.copy(placed = it.placed + p) }
    }
    /** The phone was taken to another place: axes and mount are looked at again there. */
    fun moveTo(where: String) = tick.post { place = where; placed = null; ring = null; ringTried = false; settleAt = now() + 2_500_000_000 }
    /** The mount check by itself: five knocks beside the phone. */
    fun knock() = tick.post { if (knockFrom == 0L) { voice.say(T2("Knock ${cfg.record.knocks} times beside the phone", "נקוש ${cfg.record.knocks} פעמים ליד הטלפון")); knockFrom = SystemClock.elapsedRealtimeNanos() } }
    private fun knocked() {
        val from = knockFrom; val to = SystemClock.elapsedRealtimeNanos()
        knockFrom = 0
        dir.add(Segment("P2", "knocks", place, from, to))
        ringOf(from, to)
    }
    private fun ringOf(from: Long, to: Long) {
        val a = accelNow.last((to - from) / 1e9 + 0.5)
        ringTried = true
        ring = try { if (a.n < 200) null else Extras.ring(Analyzer(Recorded(cfg, accel = a)), a, a.from(from), a.from(to), cfg.record.knocks).takeIf { !it.hz.isNaN() } } catch (_: Exception) { null }
        placed = null
        settle()
    }

    /* ───── the led tests ───── */
    /** Which of its screens is up: outlives the activity. */
    var stage by mutableStateOf("checks")
    var passenger by mutableStateOf(false)
    /** From here on the phone lies where it will stay. */
    fun lead(tests: List<TestDef>) = tick.post { if (knockFrom == 0L) { placed = null; settleAt = now() + 2_200_000_000 }; runner = if (tests.isEmpty()) null else GuidedRunner(cfg, tests, place, this) }
    override fun say(text: T2) = voice.say(text)
    override fun segment(s: Segment) { dir.add(s); if (cfg.tests.firstOrNull { it.id == s.test }?.analysis == "knocks") tick.post { ringOf(s.startNs, s.endNs) } }
    private fun now() = SystemClock.elapsedRealtimeNanos()
    fun go() = tick.post { runner?.go() }
    fun pause() = tick.post { runner?.pause(now()) }
    fun skip() = tick.post { runner?.skip(now()) }
    fun again() = tick.post { runner?.again(now()) }
    fun endTests() = tick.post { runner?.stop(now()) }

    /* ───── marks and flags ───── */
    fun press(source: String) = marks.press(source)
    private fun mark(source: String, number: Int = 0) {
        val t = now()
        tick.post {
            presses = if (runner != null && t - pressAt < 1_200_000_000) presses + 1 else 1
            pressAt = t
            if (presses == 1) { val m = Marker(t, source); dir.add(m); marksMade++; lastMark = m; if (source != "box button") app.box.marker(marksMade) }
            else {
                // Two quick presses hold the test or let it go on, three skip it: the first was no mark then.
                if (presses == 2) lastMark?.let { dir.add(it.copy(type = "mistake", note = "a command to the app")); marksMade--; lastMark = null }
                tick.removeCallbacks(command); tick.postDelayed(command, 1200)
            }
        }
    }
    private var presses = 0
    private var pressAt = 0L
    private val command: Runnable = Runnable {
        val g = runner ?: return@Runnable
        if (presses > 2) { g.skip(now()); voice.say(T2("Skipped", "דילגתי")) } else { g.pause(now()); voice.say(if (g.paused) T2("Paused", "מושהה") else T2("Going on", "ממשיך")) }
    }
    /** What was felt, asked once the car stands. */
    fun felt(m: Marker, type: String) = tick.post { val x = m.copy(type = type); dir.add(x); if (lastMark?.tNs == m.tNs) lastMark = x }
    private fun flag(kind: String, text: String) { if (said.add("$kind$text".take(24))) dir.add(Flag(kind, now(), text, runner?.current?.test?.id.orEmpty())) }
    private fun call(): Boolean { val m = (app.getSystemService(Context.AUDIO_SERVICE) as AudioManager).mode; return m == AudioManager.MODE_RINGTONE || m == AudioManager.MODE_IN_CALL || m == AudioManager.MODE_IN_COMMUNICATION }

    /** Every ten seconds: the battery, the phone's temperature, the room left; and what is written goes to the flash. */
    private fun health() {
        val b = app.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        tempC = (b?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, -1) ?: -1).let { if (it > 0) it / 10.0 else Double.NaN }
        val pct = b?.let { 100f * it.getIntExtra(BatteryManager.EXTRA_LEVEL, 0) / maxOf(1, it.getIntExtra(BatteryManager.EXTRA_SCALE, 100)) } ?: Float.NaN
        freeMb = dir.dir.usableSpace / 1_000_000
        val therm = (app.getSystemService(Context.POWER_SERVICE) as PowerManager).currentThermalStatus
        val o = synchronized(outs) { outs.getOrPut(HEALTH) { Out(dir.writer("health", 4), 4) } }
        try { o.writer.add(now(), floatArrayOf(pct, tempC.toFloat(), freeMb.toFloat(), therm.toFloat())) } catch (_: java.io.IOException) {}
        if (tempC > cfg.record.hotPhoneC || therm >= PowerManager.THERMAL_STATUS_SEVERE) flag("hot", "phone at $tempC °C")
        if (freeMb < cfg.record.lowStorageMb) flag("storage", "only $freeMb MB left")
        val all = synchronized(outs) { outs.values.toList() }
        Thread({ for (x in all) try { x.writer.flush(true) } catch (_: Exception) {} }, "to-flash").start()
    }
    /** No calls ringing, no notifications, no key clicks: they shake the phone. Alarms and the voice stay. */
    private fun quiet(on: Boolean) {
        val n = app.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (!cfg.record.quietPhone || !n.isNotificationPolicyAccessGranted) return
        try { if (on) { filter = n.currentInterruptionFilter; if (filter == NotificationManager.INTERRUPTION_FILTER_ALL) n.setInterruptionFilter(NotificationManager.INTERRUPTION_FILTER_ALARMS) else filter = -1 } else if (filter != -1) n.setInterruptionFilter(filter) } catch (_: Exception) {}
    }

    /* ───── the end ───── */
    /** Waits for the last of everything; not on the main thread. */
    fun stop() {
        if (stopping) return
        stopping = true
        val end = now()
        fun saving(en: String, he: String) { live = LiveState((end - beganNs) / 1e9, saving = T2(en, he)) }
        saving("Saving", "שומר")
        val wait = java.util.concurrent.CountDownLatch(1)
        tick.removeCallbacksAndMessages(null)
        tick.post { runner?.takeIf { !it.finished }?.stop(end); wait.countDown() }
        wait.await(2, java.util.concurrent.TimeUnit.SECONDS)
        voice.close(); marks.close(); gpsOff()
        sensors.unregisterListener(this)
        mic.close()
        quiet(false)
        val had = synchronized(boots) { boots.values.any { it.pages.pages > 0 } }
        val old = !had && app.box.state == Box.State.OLD
        if (had) { saving("Last time checks with the box", "בדיקות זמן אחרונות מול הקופסה"); app.box.finish(); SystemClock.sleep(400) }
        app.box.detach()
        if (old) {
            saving("Fetching the black box", "מוריד את הקופסה השחורה")
            val f = dir.file("car.bin")
            if (app.box.download(f) { a, all -> if (all > 0) saving("Fetching the black box, ${100 * a / all} %", "מוריד את הקופסה השחורה, ${100 * a / all} %") }) dir.edit { it.copy(cars = it.cars + CarFile("car.bin", 0, "blackbox")) } else f.delete()
        }
        app.box.unwatch()
        synchronized(outs) { outs.values.forEach { try { it.writer.close() } catch (_: java.io.IOException) {} } }
        synchronized(boots) { boots.values.forEach { b -> try { b.writer.close() } catch (_: java.io.IOException) {}; if (b.pages.gone > 0) flag("box", "${b.pages.gone / 1024} KB of the car's data were gone before they could be fetched") } }
        val lateEnd = if (leastLate == Long.MAX_VALUE) 0 else -leastLate
        dir.edit { i -> i.copy(open = false, endNs = end, sensorClockStart = clockStart, sensorClockEnd = lateEnd, cars = i.cars.filter { dir.file(it.file).length() > shake.core.CanRec.HEADER }) }
        fast.quitSafely(); slow.quitSafely()
    }

    companion object {
        private const val GPS = -1
        private const val HEALTH = -2
        const val KNOCK_S = 10
        /** The box's marker pin, as its recording has it (master/src/PhoneLink.h). */
        const val BOX_BUTTON = 0x41
    }
}
