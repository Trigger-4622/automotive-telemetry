package shake.app

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.media.AudioFormat
import android.media.AudioRecord
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import shake.core.LiveShake
import shake.core.Rotation
import kotlin.math.atan2
import kotlin.math.sqrt

/** What the phone has, and what it says now. */
@Composable fun SensorsScreen(nav: Nav) {
    val c = LocalContext.current; val app = LocalApp.current
    val m = c.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    DisposableEffect(Unit) { app.box.watch(); onDispose { app.box.unwatch() } }
    Page(t("Sensors and instruments", "חיישנים ומכשירי מדידה"), nav::back) {
        Tile(t("Vibration spectrum", "ספקטרום רעידות"), t("How strong at each frequency, and the engine speed it would mean.", "כמה חזק בכל תדר, ואיזה סל\"ד זה אומר.")) { nav.go(To.Lab("shake")) }
        Tile(t("Sound spectrum", "ספקטרום קול"), t("The loudest tones, for a whine, a hiss or a tick.", "הצלילים החזקים, ליללה, לשריקה או לתקתוק.")) { nav.go(To.Lab("sound")) }
        Tile(t("Magnetic field", "שדה מגנטי"), t("Finds the starter's current and other strong currents.", "מוצא את זרם המתנע וזרמים חזקים אחרים.")) { nav.go(To.Lab("magnet")) }
        Tile(t("Level", "פלס"), t("Tilt of whatever the phone lies on, to a tenth of a degree.", "הטיה של המשטח שהטלפון מונח עליו, בעשירית מעלה.")) { nav.go(To.Lab("level")) }
        Head(t("In this phone", "בטלפון הזה"))
        for ((type, n) in listOf(Sensor.TYPE_ACCELEROMETER to t("Accelerometer", "מד תאוצה"), Sensor.TYPE_GYROSCOPE to t("Gyroscope", "ג'ירוסקופ"), Sensor.TYPE_MAGNETIC_FIELD to t("Magnetometer", "מגנטומטר"), Sensor.TYPE_PRESSURE to t("Barometer", "ברומטר"))) {
            val s = m.getDefaultSensor(type)
            Card { Text2(n, if (s == null) Mood.NONE else Mood.READY)
                if (s != null) { Soft(ltr("${s.vendor} ${s.name}")); Pair(t("Fastest", "הכי מהיר"), if (s.minDelay > 0) num(1e6 / s.minDelay, 0) + " Hz" else "–"); Pair(t("Range", "טווח"), num(s.maximumRange.toDouble(), 0)); Pair(t("Finest step", "צעד קטן ביותר"), num(s.resolution.toDouble(), 5)) } }
        }
        Card { Text2(t("Microphone", "מיקרופון"), if (Mic.allowed(c)) Mood.READY else Mood.NONE); Soft(if (Mic.source(c) == android.media.MediaRecorder.AudioSource.UNPROCESSED) t("Unprocessed: no filter and no automatic gain.", "ללא עיבוד: בלי סינון ובלי הגברה אוטומטית.") else t("This phone does not offer unprocessed sound; the speech-recognition source is used, which has no automatic gain.", "הטלפון לא מציע קול ללא עיבוד; נעשה שימוש במקור של זיהוי דיבור, בלי הגברה אוטומטית.")) }
        Head(t("On the box", "על הקופסה"))
        val (mood, line) = boxLine(app.box)
        Check(mood, t("The car's data", "נתוני הרכב"), line, boxFix(app.box))
        app.box.status?.let { Card { Pair(t("Frames a second", "הודעות בשנייה"), ltr("${it.canPerS}")); Pair(t("Lost since it started", "אבדו מאז שהופעלה"), ltr("${it.lost}")); Pair(t("Bus errors since", "שגיאות קו מאז"), ltr("${it.errors}")); Pair(t("Free memory", "זיכרון פנוי"), ltr("${it.heap / 1024} KB")) } }
        for (x in listOf(t("Battery voltage, fast", "מתח מצבר, מהיר"), t("Cylinder 1 spark", "ניצוץ צילינדר 1"), t("Accelerometers across a mount", "מדי תאוצה משני צידי תושבת"))) Check(Mood.NONE, x, t("Not fitted", "לא מותקן"), t("Needs wiring you have to approve first.", "דורש חיווט שצריך לאשר קודם."))
    }
}
@Composable private fun Text2(n: String, m: Mood) = androidx.compose.foundation.layout.Row(Modifier.fillMaxWidth(), androidx.compose.foundation.layout.Arrangement.SpaceBetween) { androidx.compose.material3.Text(n, style = Type.head); Badge(m) }

/** One sensor into a ring, only while the screen is up. */
@Composable private fun rememberSensor(type: Int): LiveShake {
    val c = LocalContext.current
    val live = remember(type) { LiveShake() }
    DisposableEffect(type) {
        val m = c.getSystemService(Context.SENSOR_SERVICE) as SensorManager
        val l = object : SensorEventListener { override fun onSensorChanged(e: SensorEvent) = live.add(e.timestamp, e.values[0], e.values.getOrElse(1) { 0f }, e.values.getOrElse(2) { 0f }); override fun onAccuracyChanged(s: Sensor?, a: Int) {} }
        val s = m.getDefaultSensor(type)
        if (s != null) try { m.registerListener(l, s, SensorManager.SENSOR_DELAY_FASTEST) } catch (_: SecurityException) { m.registerListener(l, s, 5000) }
        onDispose { m.unregisterListener(l) }
    }
    return live
}

@Composable fun LabScreen(nav: Nav, what: String) = when (what) { "shake" -> ShakeLab(nav); "sound" -> SoundLab(nav); "magnet" -> MagnetLab(nav); else -> LevelLab(nav) }

@Composable private fun ShakeLab(nav: Nav) {
    val live = rememberSensor(Sensor.TYPE_ACCELEROMETER)
    var to by remember { mutableStateOf(120.0) }
    var hold by remember { mutableStateOf(false) }
    var s by remember { mutableStateOf<LiveShake.Companion.Spectrum?>(null) }
    LaunchedEffect(hold) { while (!hold) { s = withContext(Dispatchers.Default) { LiveShake.spectrum(live.last(8.0), to) }; delay(400) } }
    Page(t("Vibration spectrum", "ספקטרום רעידות"), nav::back, bottom = { Main(if (hold) t("Go on", "המשך") else t("Hold", "הקפא")) { hold = !hold } }) {
        Choices { for (x in listOf(30.0, 60.0, 120.0, 240.0)) Choice(ltr("%.0f Hz".format(x)), to == x) { to = x } }
        val x = s
        if (x == null) Card { Body(t("Listening for a few seconds.", "מקשיב כמה שניות.")) } else SpectrumCard(x, to)
        Soft(t("The last 8 seconds, all three axes together, m/s². Lay the phone flat on what shakes.", "8 השניות האחרונות, כל שלושת הצירים יחד, m/s². הנח את הטלפון שטוח על מה שרועד."))
    }
}
@Composable fun SpectrumCard(x: LiveShake.Companion.Spectrum, to: Double) {
    Card { Spectrum(x.binHz, x.size, x.peaks, to, about = t("Vibration at each frequency; strongest at ", "רעידה בכל תדר; הכי חזק ב-") + (x.peaks.firstOrNull()?.let { num(it.hz) } ?: "–") + " Hz") }
    for (p in x.peaks.filter { it.hz < to }.take(3)) Card { Pair(num(p.hz) + " Hz", num(p.size, 3) + " " + ltr("m/s²"), true)
        // What that frequency would be on this engine: a sum for the reader, not a finding.
        Soft(t("As once every two turns: ", "כפעם בשני סיבובים: ") + whole(p.hz * 120) + t(" rpm; once a turn: ", " סל\"ד; פעם בסיבוב: ") + whole(p.hz * 60) + t("; at every firing: ", "; בכל הצתה: ") + whole(p.hz * 30)) }
}
@Composable private fun SoundLab(nav: Nav) {
    val c = LocalContext.current; val ask = LocalAsk.current
    var ok by remember { mutableStateOf(Mic.allowed(c)) }
    var to by remember { mutableStateOf(4000.0) }
    var hold by remember { mutableStateOf(false) }
    var s by remember { mutableStateOf<LiveShake.Companion.Spectrum?>(null) }
    LaunchedEffect(ok, hold) { if (ok && !hold) withContext(Dispatchers.IO) { listen(c) { x -> s = LiveShake.spectrum(x, Mic.RATE) } } }
    Page(t("Sound spectrum", "ספקטרום קול"), nav::back, bottom = { if (!ok) Main(t("Allow the microphone", "אשר את המיקרופון")) { ask(listOf(android.Manifest.permission.RECORD_AUDIO)) { ok = Mic.allowed(c) } } else Main(if (hold) t("Go on", "המשך") else t("Hold", "הקפא")) { hold = !hold } }) {
        Choices { for (x in listOf(500.0, 1000.0, 4000.0, 12000.0)) Choice(ltr("%.0f Hz".format(x)), to == x) { to = x } }
        val x = s
        if (x == null) Card { Body(if (Mic.allowed(androidx.compose.ui.platform.LocalContext.current)) t("Listening.", "מקשיב.") else t("The microphone is not allowed", "אין הרשאה למיקרופון")) } else {
            Card { Spectrum(x.binHz, x.size, x.peaks, to, about = t("Loudness at each frequency", "עוצמה בכל תדר")) }
            Card { for (p in x.peaks.filter { it.hz < to }.take(5)) Pair(num(p.hz, 0) + " Hz", t("as once a turn: ", "כפעם בסיבוב: ") + whole(p.hz * 60) + " " + unit("rpm")) }
        }
        Soft(t("Nothing is kept from this screen.", "דבר לא נשמר מהמסך הזה."))
    }
}
@android.annotation.SuppressLint("MissingPermission")
private suspend fun listen(c: Context, each: (ShortArray) -> Unit) {
    val rec = try { AudioRecord(Mic.source(c), Mic.RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, Mic.RATE * 2) } catch (_: Exception) { return }
    if (rec.state != AudioRecord.STATE_INITIALIZED) { rec.release(); return }
    val ring = ShortArray(32768); val b = ShortArray(8192); var had = 0
    try { rec.startRecording(); while (true) { val k = rec.read(b, 0, b.size); if (k <= 0) break; System.arraycopy(ring, k, ring, 0, ring.size - k); System.arraycopy(b, 0, ring, ring.size - k, k); had += k; if (had >= ring.size) each(ring); delay(1) } } finally { try { rec.stop() } catch (_: Exception) {}; rec.release() }
}
@Composable private fun MagnetLab(nav: Nav) {
    val live = rememberSensor(Sensor.TYPE_MAGNETIC_FIELD)
    var now by remember { mutableStateOf(Double.NaN) }; var high by remember { mutableStateOf(0.0) }; var zero by remember { mutableStateOf(0.0) }
    var line by remember { mutableStateOf<List<Double>>(emptyList()) }; var hz by remember { mutableStateOf(0.0) }
    LaunchedEffect(Unit) { while (true) { val a = live.last(10.0); if (a.n > 1) { val v = DoubleArray(a.n) { sqrt((a.x[it] * a.x[it] + a.y[it] * a.y[it] + a.z[it] * a.z[it]).toDouble()) }; now = v.last(); high = maxOf(high, kotlin.math.abs(now - zero)); val st = maxOf(1, a.n / 200); line = v.filterIndexed { i, _ -> i % st == 0 }; hz = a.rate }; delay(100) } }
    Page(t("Magnetic field", "שדה מגנטי"), nav::back, bottom = { Main(t("Set to zero here", "אפס כאן")) { zero = now; high = 0.0 } }) {
        Card { Pair(t("Now", "עכשיו"), num(now - zero, 0) + " µT", true); Pair(t("Furthest since zero", "הכי רחוק מאז האיפוס"), num(high, 0) + " µT"); Pair(t("Samples a second", "דגימות בשנייה"), num(hz, 0)) }
        if (line.size > 2) Card { Lines(listOf(Series("", LocalLook.current.accent, line.indices.map { 10.0 * it / (line.size - 1) }, line.map { it - zero })), "s", "µT", t("The field over the last ten seconds", "השדה בעשר השניות האחרונות"), 0, zero = false) }
        Soft(t("Beside a cable, the field follows its current. Where it moves most when the starter turns is the place for test S1.", "ליד כבל, השדה עוקב אחרי הזרם. המקום שבו הוא זז הכי הרבה כשהמתנע מסתובב הוא המקום לבדיקה S1."))
    }
}
@Composable private fun LevelLab(nav: Nav) {
    val live = rememberSensor(Sensor.TYPE_ACCELEROMETER)
    var g by remember { mutableStateOf(DoubleArray(3)) }; var zero by remember { mutableStateOf<DoubleArray?>(null) }
    LaunchedEffect(Unit) { while (true) { val a = live.last(1.0); shake.core.Work.gravity(a, 0, a.n)?.let { g = it }; delay(150) } }
    fun side(v: DoubleArray) = Math.toDegrees(atan2(v[0], v[2]))
    fun front(v: DoubleArray) = Math.toDegrees(atan2(v[1], v[2]))
    val z = zero; val a = side(g) - (z?.let(::side) ?: 0.0); val b = front(g) - (z?.let(::front) ?: 0.0)
    val l = LocalLook.current
    Page(t("Level", "פלס"), nav::back, bottom = { Main(if (z == null) t("Set to zero here", "אפס כאן") else t("Take the zero off", "בטל איפוס")) { zero = if (z == null) g.copyOf() else null } }) {
        Card {
            Canvas(Modifier.fillMaxWidth().height(260.dp)) {
                val r = size.minDimension / 2 * 0.92f; val m = center
                for (k in 1..3) drawCircle(l.line, r * k / 3, m, style = androidx.compose.ui.graphics.drawscope.Stroke(1.5.dp.toPx()))
                drawLine(l.line, Offset(m.x - r, m.y), Offset(m.x + r, m.y), 1.dp.toPx()); drawLine(l.line, Offset(m.x, m.y - r), Offset(m.x, m.y + r), 1.dp.toPx())
                val x = (a / 6).coerceIn(-1.0, 1.0).toFloat() * r; val y = (b / 6).coerceIn(-1.0, 1.0).toFloat() * r
                drawCircle(if (sqrt(a * a + b * b) < 0.2) l.good else l.accent, 16.dp.toPx(), Offset(m.x + x, m.y - y))
            }
            Pair(t("Side to side", "מצד לצד"), num(a) + ltr("°"), true); Pair(t("Front to back", "מלפנים לאחור"), num(b) + ltr("°"), true)
            if (z != null) Pair(t("From the zero", "מהאיפוס"), num(Rotation.angle(z, g)) + ltr("°"))
        }
        Soft(t("Rings: 2, 4 and 6 degrees. For an engine against the body: zero it on the body, then lay it on the engine.", "טבעות: 2, 4 ו-6 מעלות. למנוע מול המרכב: אפס על המרכב, ואז הנח על המנוע."))
    }
}
