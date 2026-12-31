package shake.app

import android.app.Activity
import android.app.NotificationManager
import android.content.Context
import android.content.Intent
import android.provider.Settings
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import shake.core.Config
import shake.core.GuidedRunner
import shake.core.Marker
import shake.core.T2
import shake.core.TestDef

/** What the live screens can ask for; the recording does it. A drawing of a screen in a test does nothing. */
open class LiveActions {
    open fun knock() {}; open fun begin(tests: List<TestDef>) {}; open fun stage(s: String) {}; open fun go() {}; open fun pause() {}; open fun skip() {}; open fun again() {}; open fun end() {}
    open fun stop() {}; open fun mark() {}; open fun felt(m: Marker, type: String) {}; open fun move(place: String) {}; open fun passenger(on: Boolean) {}
}

@Composable fun LiveRoot(r: Recording) {
    val app = LocalApp.current
    val act = remember(r) { object : LiveActions() {
        override fun knock() { r.knock() }
        override fun begin(tests: List<TestDef>) { r.lead(tests); r.stage = if (tests.isEmpty()) "free" else "test" }
        override fun stage(s: String) { r.stage = s }
        override fun go() { r.go() }
        override fun pause() { r.pause() }
        override fun skip() { r.skip() }
        override fun again() { r.again() }
        override fun end() { r.endTests() }
        override fun stop() { RecordingService.stop(app) }
        override fun mark() { r.press("screen") }
        override fun felt(m: Marker, type: String) { r.felt(m, type) }
        override fun move(place: String) { r.moveTo(place) }
        override fun passenger(on: Boolean) { r.passenger = on }
    } }
    val s = r.live
    LiveView(s, r.stage, r.passenger, r.plan, app.store.config, act, boxLine(app.box), boxFix(app.box), r.voiceMissing) { r.wantBars = it }
}

/** The dim screen comes with the car's movement, and without any speed at all when a drive is what was asked for. */
fun dimmed(s: LiveState, stage: String, passenger: Boolean, plan: Plan): Boolean =
    s.saving == null && !passenger && (s.moving ?: ((stage == "test" && s.guided?.driving == true && s.guided.finished.not()) || stage == "free"))

@Composable fun LiveView(s: LiveState, stage: String, passenger: Boolean, plan: Plan, cfg: Config, act: LiveActions, box: Pair<Mood, String>, fix: String, voiceMissing: Boolean, bars: (Boolean) -> Unit = {}) {
    val dim = dimmed(s, stage, passenger, plan)
    Brightness(if (dim) 0.02f else -1f)
    var sure by remember { mutableStateOf(false) }
    if (sure) AlertDialog({ sure = false }, title = { Text(t("Stop the recording?", "לעצור את ההקלטה?")) }, confirmButton = { TextButton({ sure = false; act.stop() }) { Text(t("Stop and save", "עצור ושמור"), style = Type.head) } }, dismissButton = { TextButton({ sure = false }) { Text(t("Go on recording", "המשך להקליט"), style = Type.head) } }, containerColor = LocalLook.current.card)
    val stop = { sure = true }
    when {
        s.saving != null -> SavingScreen(s)
        dim -> DrivingScreen(s, act)
        passenger -> PassengerScreen(s, cfg, act, bars, stop)
        stage == "checks" -> ChecksScreen(s, plan, cfg, act, box, fix, voiceMissing, stop)
        stage == "test" -> TestScreen(s, cfg, act, stop)
        else -> ParkedScreen(s, cfg, act, stop)
    }
}
@Composable private fun Brightness(v: Float) {
    val w = (LocalContext.current as? Activity)?.window ?: return
    DisposableEffect(v) { w.attributes = w.attributes.apply { screenBrightness = v }; onDispose { w.attributes = w.attributes.apply { screenBrightness = -1f } } }
}

@Composable private fun SavingScreen(s: LiveState) = Page(t("Saving", "שומר")) { Card { Body(t(s.saving!!)); Soft(t("Leave the ignition on until this is done.", "השאר סוויץ' פתוח עד שזה מסתיים.")) } }

/* ───── checks ───── */
@Composable fun ChecksScreen(s: LiveState, plan: Plan, cfg: Config, act: LiveActions, box: Pair<Mood, String>, fix: String, voiceMissing: Boolean, stop: () -> Unit) {
    val c = cfg.record
    val context = LocalContext.current
    val own = plan.tests.any { it.place.isNotEmpty() }
    val ring = s.ring
    val good = ring != null && ring.enough && ring.hz >= c.mountMinHz
    Page(t("Checks", "בדיקות מקדימות"), action = { Soft(clock(s.seconds)) }, bottom = {
        val ready = good || own
        if (s.knocking > 0) { Main(t("Knock now", "נקוש עכשיו") + " · " + num(s.knocking, 0), false) {} }
        else if (!s.ringTried && !own) Main(t("Check the mount: 5 knocks", "בדיקת הקיבוע: 5 נקישות").replace("5", "${c.knocks}")) { act.knock() }
        else Main(if (plan.tests.isEmpty()) t("Go on: drive when ready", "המשך: סע כשנוח") else if (ready) t("Start the tests", "התחל את הבדיקות") else t("Start anyway", "התחל בכל זאת")) { act.begin(plan.tests) }
        if (s.ringTried && s.knocking <= 0 && !own) Other(t("Knock again", "נקוש שוב"), Modifier.fillMaxWidth()) { act.knock() }
        Other(t("Stop", "עצור"), Modifier.fillMaxWidth(), onClick = stop)
    }) {
        if (own) Card { Text(t("Phone: ", "טלפון: ") + t(placeName(s.place)), style = Type.head); Body(t(plan.tests.first().how)) }
        else Card {
            Text(t("Fix the phone", "קבע את הטלפון") + (if (s.place.isEmpty()) "" else " · " + t(placeName(s.place))), style = Type.head)
            Body(t("Tape or clamp it to bare metal, its top towards the front of the car. Then knock on the metal beside it.", "הדבק או הצמד אותו למתכת חשופה, כשראשו לכיוון חזית הרכב. אחר כך נקוש על המתכת לידו."))
            Soft(t("Flight mode with Wi-Fi left on keeps calls away.", "מצב טיסה עם Wi-Fi דלוק מונע שיחות."))
        }
        if (!own) Check(if (ring == null) (if (s.ringTried) Mood.WARN else Mood.NONE) else if (good) Mood.READY else Mood.WARN, t("Mount", "קיבוע"),
            when { ring != null -> t("rings at ", "מצלצל ב-") + num(ring.hz, 0) + " Hz, " + ltr("${ring.knocks}") + t(" knocks", " נקישות"); s.ringTried -> t("No knocks were felt", "לא הורגשו נקישות"); else -> t("Not checked yet", "עוד לא נבדק") },
            when { ring == null && s.ringTried -> t("Knock harder, right beside the phone, a second apart.", "נקוש חזק יותר, ממש ליד הטלפון, פעם בשנייה."); ring != null && !ring.enough -> t("Too few clear knocks: knock again.", "מעט מדי נקישות ברורות: נקוש שוב."); ring != null && !good -> t("Too soft: under ", "רך מדי: מתחת ל-") + num(c.mountMinHz, 0) + t(" Hz the mount's own ringing mixes with the shake. Clamp it harder; the session is not marked good.", " Hz הצלצול של הקיבוע מתערבב ברעידה. הדק אותו; המפגש לא יסומן כטוב."); else -> "" })
        Check(if (s.accelHz <= 0) Mood.NONE else if (s.accelHz < c.lowRateHz) Mood.WARN else Mood.READY, t("Sensor rate", "קצב החיישן"), num(s.accelHz, 0) + t(" samples a second, gyroscope ", " דגימות בשנייה, ג'ירוסקופ ") + num(s.gyroHz, 0) + (if (s.gaps > 0) ", " + ltr("${s.gaps}") + t(" gaps", " פערים") else ""), if (s.accelHz > 0 && s.accelHz < c.lowRateHz) t("Too slow. In Android's settings, switch the microphone access on: with it off the sensors are slowed.", "איטי מדי. בהגדרות אנדרואיד הפעל את הגישה למיקרופון: כשהיא כבויה החיישנים מואטים.") else "")
        Check(box.first, t("Box", "הקופסה"), box.second, fix)
        Check(if (s.syncMs.isNaN()) Mood.NONE else if (s.syncMs <= cfg.box.syncMaxMs) Mood.READY else Mood.WARN, t("Clock match", "סנכרון שעונים"), if (s.syncMs.isNaN()) t("Not measured", "לא נמדד") else t("within ", "עד ") + num(s.syncMs, 1) + " " + unit("ms"),
            if (s.syncMs.isNaN()) t("Without it, blip the throttle three times (test P3): the revs are matched instead, as an estimate.", "בלי זה, לחץ על הגז שלוש פעמים (בדיקה P3): הסל\"ד יותאם במקום, כהערכה.") else if (s.syncMs > cfg.box.syncMaxMs) t("Keep the phone nearer the box.", "קרב את הטלפון לקופסה.") else "")
        val cool = s.values["coolant"] ?: Double.NaN
        Check(if (cool.isNaN()) Mood.NONE else if (cool >= cfg.analysis.warmC) Mood.READY else Mood.WARN, t("Coolant", "מי קירור"), if (cool.isNaN()) (if (s.box) t("The car has not said it yet", "הרכב עוד לא שידר") else t("Not known without the box", "לא ידוע בלי הקופסה")) else num(cool, 0) + " " + ltr("°C"), if (cool < cfg.analysis.warmC) t("Warm the engine up first: ", "חמם קודם את המנוע: ") + num(cfg.analysis.warmC, 0) + " " + ltr("°C") else if (cool.isNaN()) t("Drive ten minutes first, so that the engine is warm.", "סע קודם עשר דקות, כדי שהמנוע יהיה חם.") else "")
        if (cfg.record.sound != "off") Check(if (Mic.allowed(context)) Mood.READY else Mood.NONE, t("Sound", "קול"), if (Mic.allowed(context)) t("Recorded in the tests that need it", "מוקלט בבדיקות שצריכות") else t("The microphone is not allowed", "אין הרשאה למיקרופון"), if (Mic.allowed(context)) "" else t("Allow it in Android's settings for this app, or go on without.", "אשר בהגדרות אנדרואיד לאפליקציה, או המשך בלי."))
        if (voiceMissing) Check(Mood.WARN, t("Voice", "קול מנחה"), t("The phone has no voice for this language", "אין בטלפון קול בשפה הזו"), t("Install one in Android's text-to-speech settings, or follow the screen.", "התקן קול בהגדרות הטקסט לדיבור של אנדרואיד, או עקוב אחרי המסך."), t("Open them", "פתח אותן") to { try { context.startActivity(Intent("com.android.settings.TTS_SETTINGS")) } catch (_: Exception) {} })
        val hot = s.tempC > c.hotPhoneC; val low = s.freeMb in 1 until c.lowStorageMb.toLong()
        Check(if (hot || low) Mood.WARN else Mood.READY, t("Phone", "הטלפון"), num(s.tempC, 0) + " " + ltr("°C") + " · " + megabytes(s.freeMb * 1_000_000) + t(" free", " פנויים"), if (hot) t("Let it cool: heat slows the sensors.", "תן לו להתקרר: חום מאט את החיישנים.") else if (low) t("Delete old sessions first.", "מחק קודם מפגשים ישנים.") else "")
        if (c.quietPhone) { val n = context.getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager; if (n != null && !n.isNotificationPolicyAccessGranted) Check(Mood.WARN, t("Quiet phone", "טלפון שקט"), t("Notifications can shake the phone", "התראות עלולות להרעיד את הטלפון"), t("Allow Do Not Disturb for this app: it is switched on while recording and put back after.", "אשר לאפליקציה 'נא לא להפריע': יופעל בזמן הקלטה ויוחזר אחריה."), t("Allow it", "אשר") to { try { context.startActivity(Intent(Settings.ACTION_NOTIFICATION_POLICY_ACCESS_SETTINGS)) } catch (_: Exception) {} }) }
    }
}

/* ───── a led test ───── */
@Composable fun TestScreen(s: LiveState, cfg: Config, act: LiveActions, stop: () -> Unit) {
    val g = s.guided ?: return Page(t("Tests", "בדיקות")) { Body(t("A moment", "רגע")) }
    if (g.finished) return FinishedScreen(s, cfg, act, stop)
    val l = LocalLook.current
    val measuring = g.phase == GuidedRunner.Phase.MEASURE
    Page(t(g.name), action = { Soft(ltr("${g.index + 1}/${g.count}")) }, bottom = {
        if (!s.box && !g.manual) Main(t("Start: it is so", "התחל: זה המצב")) { act.go() }
        else Main(if (g.paused) t("Go on", "המשך") else t("Pause", "השהה")) { act.pause() }
        Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(10.dp)) { Other(t("Again", "שוב"), Modifier.weight(1f)) { act.again() }; Other(t("Skip", "דלג"), Modifier.weight(1f)) { act.skip() }; Other(t("Stop", "עצור"), Modifier.weight(1f)) { act.end() } }
    }) {
        Text(t(g.say), Modifier.fillMaxWidth().padding(top = 8.dp), style = Type.title, textAlign = TextAlign.Center)
        val left = kotlin.math.ceil(g.left).toInt()
        val about = t("seconds left", "שניות נותרו")
        Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(ltr("$left"), Modifier.semantics { contentDescription = "$left $about" }, style = TextStyle(fontSize = 120.sp, lineHeight = 124.sp, fontWeight = FontWeight.Bold), color = if (measuring) l.accent else l.soft)
            val word = when (g.phase) { GuidedRunner.Phase.MEASURE -> t("Counting", "סופר"); GuidedRunner.Phase.SETTLE -> t("Settling", "מתייצב"); GuidedRunner.Phase.WAIT -> t("Waiting", "ממתין"); GuidedRunner.Phase.PAUSED -> t("On hold", "בהמתנה"); GuidedRunner.Phase.DONE -> t("Done", "הסתיים") }
            Text(word, style = Type.head, color = if (measuring) l.accent else l.soft)
        }
        if (g.missing.isNotEmpty() && !measuring) Card(edge = l.warn) { for (m in g.missing.take(3)) Text(t(m).replaceFirstChar { it.uppercase() }, style = Type.head) }
        Bar(g.part.toFloat())
        if (g.side.isNotEmpty()) Card { for ((n, p) in g.side) { Pair(t(n), num(100 * p, 0) + ltr("%")); Bar(p.toFloat()) } }
        Values(s, cfg)
        if (s.movedPhone) Card(edge = l.warn) { Badge(Mood.WARN, t("The phone moved", "הטלפון זז")); Body(t("Fix it again; the session says so.", "קבע אותו שוב; זה נרשם במפגש.")) }
        FeltCard(s, act)
        Soft(t(g.how))
        Soft(t("Volume key: once marks what you feel, twice pauses, three times skips.", "מקש עוצמה: פעם אחת מסמן, פעמיים משהה, שלוש פעמים מדלג."))
    }
}
@Composable private fun FinishedScreen(s: LiveState, cfg: Config, act: LiveActions, stop: () -> Unit) {
    val other = PLACES.first { it.first != s.place }
    Page(t("These tests are done", "הבדיקות הסתיימו"), action = { Soft(clock(s.seconds)) }, bottom = { Main(t("Stop and work it out", "עצור וחשב")) { act.stop() } }) {
        FeltCard(s, act)
        if (s.place in PLACES.map { it.first }) Card {
            Text(t("Same tests, other place", "אותן בדיקות, מקום אחר"), style = Type.head)
            Body(t("Move the phone: ", "העבר את הטלפון: ") + t(other.second) + ". " + t("Its mount is checked again there.", "הקיבוע ייבדק שם שוב."))
            Other(t("I moved it", "העברתי"), Modifier.fillMaxWidth()) { act.move(other.first); act.stage("checks") }
        }
        val drive = cfg.tests.filter { it.group == "driving" }
        if (s.guided?.driving != true && drive.isNotEmpty()) Card {
            Text(t("Go on to the driving tests", "המשך לבדיקות הנסיעה"), style = Type.head)
            Body(t("The phone on the seat rail. The voice says what is wanted; every stretch that qualifies counts.", "הטלפון על מסילת המושב. הקול אומר מה נדרש; כל קטע שמתאים נספר."))
            Other(t("Start them", "התחל אותן"), Modifier.fillMaxWidth()) { act.begin(drive) }
        }
        Card { Text(t("Or keep recording", "או המשך להקליט"), style = Type.head); Body(t("Drive on and mark what you feel.", "המשך לנסוע וסמן מה שאתה מרגיש.")); Other(t("Record freely", "הקלט חופשי"), Modifier.fillMaxWidth()) { act.begin(emptyList()) } }
    }
}

/** The car's values as they come. */
/** A signal's reading as the driver knows it: P, locked, on; else the figure. */
@Composable fun words(c: shake.core.CarConfig, key: String, u: String, v: Double): String = when (key) {
    "lever" -> when (v.toInt()) { c.leverP -> "P"; c.leverR -> "R"; c.leverN -> "N"; c.leverD -> "D"; else -> "?" }
    "lock" -> when (v.toInt()) { c.lockOpen -> t("open", "פתוח"); c.lockSlip -> t("slipping", "מחליק"); c.lockLocked -> t("locked", "נעול"); else -> "?" }
    "brake", "ac" -> if (v > 0) t("on", "פועל") else t("off", "כבוי")
    else -> num(v, if (key in listOf("rpm", "turbine", "coolant")) 0 else 1) + if (u.isEmpty()) "" else " " + unit(u)
}
@Composable fun Values(s: LiveState, cfg: Config) {
    if (s.values.isEmpty()) return
    val c = cfg.car
    Card {
        for (d in c.signals.filter { it.live }) { val v = s.values[d.key] ?: Double.NaN; if (v.isNaN()) continue
            Pair(t(d.name), words(c, d.key, d.unit, v)) }
        s.values["load"]?.takeIf { !it.isNaN() }?.let { Pair(t(c.ratios.firstOrNull { r -> r.key == "load" }?.name ?: T2("Load index", "מדד עומס")), num(it, 2)) }
    }
}

/** Asked when the car stands: what the last mark was. */
@Composable fun FeltCard(s: LiveState, act: LiveActions) {
    val m = s.lastMark ?: return
    if (m.type.isNotEmpty()) return
    Card(edge = LocalLook.current.accent) {
        Text(t("What did you feel?", "מה הרגשת?"), style = Type.head)
        Choices { for ((k, n) in FELT) Choice(t(n), false) { act.felt(m, k) } }
    }
}
val FELT = listOf("flutter" to T2("Flutter", "רעד מהיר"), "single knock" to T2("Single knock", "מכה בודדת"), "shake" to T2("Shake", "רעידה"), "noise" to T2("Noise", "רעש"), "mistake" to T2("A mistake", "טעות"))

/* ───── standing, in a free recording ───── */
@Composable fun ParkedScreen(s: LiveState, cfg: Config, act: LiveActions, stop: () -> Unit) = Page(t("Recording", "מקליט"), action = { Text(clock(s.seconds), Modifier.padding(end = 8.dp), style = Type.head) }, bottom = { Main(t("Stop", "עצור"), danger = true) { stop() } }) {
    FeltCard(s, act)
    Card { Pair(t("Marks", "סימונים"), ltr("${s.marks}"), true); Pair(t("Samples a second", "דגימות בשנייה"), num(s.accelHz, 0)); Pair(t("From the box", "מהקופסה"), if (s.box) clock(s.carSeconds) else t("nothing now", "כלום כרגע")) }
    Other(t("I felt it", "הרגשתי"), Modifier.fillMaxWidth().height(90.dp)) { act.mark() }
    Values(s, cfg)
    if (s.movedPhone) Card(edge = LocalLook.current.warn) { Badge(Mood.WARN, t("The phone moved", "הטלפון זז")); Body(t("Fix it again; the session says so.", "קבע אותו שוב; זה נרשם במפגש.")) }
    Other(t("Checks", "בדיקות מקדימות"), Modifier.fillMaxWidth()) { act.stage("checks") }
}

/* ───── driving ───── */
@Composable fun DrivingScreen(s: LiveState, act: LiveActions) {
    var ask by remember { mutableStateOf(false) }
    if (ask) AlertDialog({ ask = false }, title = { Text(t("I am a passenger, not driving", "אני נוסע ולא נוהג")) }, text = { Body(t("The live view is for someone else than the driver.", "התצוגה החיה מיועדת למי שאינו הנהג.")) }, confirmButton = { TextButton({ ask = false; act.passenger(true) }) { Text(t("Yes, not driving", "כן, לא נוהג"), style = Type.head) } }, dismissButton = { TextButton({ ask = false }) { Text(t("Back", "חזרה"), style = Type.head) } }, containerColor = DARK.card, titleContentColor = DARK.ink, textContentColor = DARK.ink)
    val grey = Color(0xFF5B6A74)
    Box(Modifier.fillMaxSize().background(Color.Black).windowInsetsPadding(WindowInsets.safeDrawing).padding(20.dp)) {
        Column(Modifier.align(Alignment.Center), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Text(t("Recording", "מקליט"), style = Type.head, color = grey)
            Text(clock(s.seconds), style = TextStyle(fontSize = 54.sp, lineHeight = 60.sp, fontWeight = FontWeight.Medium), color = grey)
            Text(ltr("${s.marks}") + " " + t("marks", "סימונים"), style = Type.head, color = grey)
        }
        TextButton({ ask = true }, Modifier.align(Alignment.BottomCenter)) { Text(t("Passenger", "נוסע"), style = Type.body, color = grey) }
    }
}
@Composable fun PassengerScreen(s: LiveState, cfg: Config, act: LiveActions, bars: (Boolean) -> Unit, stop: () -> Unit) {
    DisposableEffect(Unit) { bars(true); onDispose { bars(false) } }
    Page(t("Live", "חי"), action = { Text(clock(s.seconds), Modifier.padding(end = 8.dp), style = Type.head) }, bottom = {
        Main(t("I felt it", "הרגשתי") + if (s.marks > 0) " · " + ltr("${s.marks}") else "") { act.mark() }
        Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(10.dp)) { Other(t("Dim it", "עמעם"), Modifier.weight(1f)) { act.passenger(false) }; Other(t("Stop", "עצור"), Modifier.weight(1f), onClick = stop) }
    }) {
        s.guided?.takeIf { !it.finished }?.let { g -> Card { Text(t(g.name), style = Type.head); Body(t(g.say)); Bar(g.part.toFloat()) } }
        Card { LiveBars(cfg.analysis.orders, s.bars); if (s.bars == null) Soft(t("The bars need the engine speed from the box.", "העמודות צריכות את סל\"ד המנוע מהקופסה.")) else Soft(t("Against the most seen so far.", "ביחס לשיא שנראה עד כה.")) }
        Values(s, cfg)
    }
}
