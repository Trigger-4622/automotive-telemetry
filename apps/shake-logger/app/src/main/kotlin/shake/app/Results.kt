package shake.app

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import shake.core.Analyzer
import shake.core.Answer
import shake.core.Answers
import shake.core.Change
import shake.core.Quality
import shake.core.Results
import shake.core.Summary
import shake.core.T2
import shake.core.Win
import java.util.Locale

/** Something read or worked out off the drawing thread: null until it is there. */
@Composable fun <T> rememberWork(vararg keys: Any?, work: () -> T): T? = produceState<T?>(null, *keys) { value = withContext(Dispatchers.IO) { work() } }.value
class Found<T>(val it: T?)
@Composable fun Wait() = Row(Modifier.fillMaxWidth().padding(24.dp), Arrangement.Center) { CircularProgressIndicator(color = LocalLook.current.accent) }

fun orderName(o: Double) = when (o) { 0.5 -> T2("once every two turns", "פעם בשני סיבובים"); 1.0 -> T2("once a turn", "פעם בסיבוב"); 1.5 -> T2("three times in two turns", "שלוש פעמים בשני סיבובים"); 2.0 -> T2("at every firing", "בכל הצתה"); else -> T2("$o times a turn", "$o פעמים בסיבוב") }
fun orderKey(o: Double) = ltr(if (o % 1 == 0.0) "%.0f".format(Locale.ROOT, o) else "$o")
@Composable fun orderLabel(o: Double) = t("Order ", "סדר ") + orderKey(o)
@Composable fun rests(w: Int, s: Double) = ltr("$w") + t(" windows, ", " חלונות, ") + num(s, 0) + " " + unit("s")

@Composable fun QualityLine(q: Quality) {
    if (q.good) Badge(Mood.READY, t("Good recording", "הקלטה טובה")) else if (q.sensors.isEmpty()) Badge(Mood.NONE, t("No phone data", "אין נתוני טלפון")) else { Badge(Mood.WARN, t("Read with care", "לקרוא בזהירות")); for (w in q.why) Soft("• " + t(w)) }
}

/* ───── one session ───── */
@Composable fun SessionScreen(nav: Nav, id: String) {
    val app = LocalApp.current; val store = app.store
    val row = store.row(id)
    val working = store.working?.takeIf { it.id == id || it.id.isEmpty() }
    val sum = rememberWork(id, row?.worked, working == null) { Found(if (working == null) store.summary(id) else null) }?.it
    var del by remember { mutableStateOf(false) }
    if (del) AlertDialog({ del = false }, title = { Text(t("Delete this session for good?", "למחוק את המפגש לתמיד?")) }, confirmButton = { TextButton({ del = false; store.delete(id); nav.back() }) { Text(t("Delete", "מחק"), style = Type.head, color = LocalLook.current.bad) } }, dismissButton = { TextButton({ del = false }) { Text(t("Keep it", "השאר"), style = Type.head) } }, containerColor = LocalLook.current.card)
    val addBox = rememberOpen(id) {}
    if (row == null) return Page(t("Session", "מפגש"), nav::back) { WorkingCard(store); if (store.loaded && working == null) Body(t("Not there any more.", "כבר לא קיים.")) }
    val i = row.info
    Page(i.title.ifEmpty { day(i.startWallMs) }, nav::back, bottom = {
        if (sum != null) Main(t("Export", "ייצא")) { nav.go(To.Export(id)) } else if (working == null) Main(t("Work it out", "חשב")) { store.analyse(id) }
    }) {
        WorkingCard(store, id)
        if (i.demo) Card(edge = LocalLook.current.warn) { Badge(Mood.WARN, t("Made up", "נתונים מומצאים")); Body(t("Nothing here was measured on a car.", "שום דבר כאן לא נמדד על רכב.")) }
        if (sum != null) {
            Card { QualityLine(sum.quality) }
            for (a in Answers.of(sum.results, store.config.analysis)) AnswerCard(a) { nav.go(To.Result(id, a.key)) }
            Tile(t("Heat map", "מפת חום"), if (sum.results.heat == null) t("Not recorded", "לא הוקלט") else t("Frequency against engine speed", "תדר מול סל\"ד")) { nav.go(To.Result(id, "heat")) }
            Tile(t("Before and after", "לפני ואחרי"), t("Against another session, window by window", "מול מפגש אחר, חלון מול חלון")) { nav.go(To.Compare(id)) }
            Tile(t("Drive report", "דוח נסיעה"), if (sum.report.isEmpty()) t("Needs car data", "נדרשים נתוני רכב") else ltr("${sum.report.count { it.recorded }}") + t(" of ", " מתוך ") + ltr("${sum.report.size}") + t(" lines recorded", " שורות הוקלטו")) { nav.go(To.Report(id)) }
            Tile(t("Extra tests", "בדיקות נוספות"), t("Starts, gear engagement, loads, bounce, sound, wheels", "התנעות, שילוב הילוכים, עומסים, הקפצה, קול, גלגלים")) { nav.go(To.Result(id, "extras")) }
            Tile(t("The recording itself", "ההקלטה עצמה"), t("Rates, gaps, clocks, flags", "קצבים, פערים, שעונים, דגלים")) { nav.go(To.Result(id, "quality")) }
        }
        if (i.kind != "replay" && i.cars.isEmpty() && working == null) Card { Text(t("No car data", "אין נתוני רכב"), style = Type.head); Body(t("Add the black box of the same drive, downloaded from the box's portal. The clocks are matched by the revs, as an estimate.", "הוסף את הקופסה השחורה של אותה נסיעה, שהורדה מהפורטל. השעונים יותאמו לפי הסל\"ד, כהערכה.")); Other(t("Add it", "הוסף")) { addBox() } }
        Details(id, i)
        Other(t("Work it out again", "חשב שוב"), Modifier.fillMaxWidth(), working == null) { store.analyse(id) }
        Other(t("Delete", "מחק"), Modifier.fillMaxWidth(), working == null) { del = true }
    }
}
@Composable fun AnswerCard(a: Answer, open: () -> Unit) = Card(onClick = open) { Text(t(a.title), style = Type.head); Body(t(a.text)); if (a.known) Soft(t(a.basis)) }

/** What only the driver knows: a name, notes, the mileage, what was repaired since. */
@Composable private fun Details(id: String, i: shake.core.SessionInfo) {
    val store = LocalApp.current.store
    var edit by remember(id) { mutableStateOf(false) }
    Card {
        Text(t("Details", "פרטים"), style = Type.head)
        if (!edit) {
            Pair(t("Recorded", "הוקלט"), day(i.startWallMs))
            if (i.endNs > i.startNs) Pair(t("Length", "אורך"), clock((i.endNs - i.startNs) / 1e9))
            for (p in i.placed.map { it.place }.distinct()) Pair(t("Phone", "טלפון"), t(placeName(p)))
            if (!i.km.isNaN()) Pair(t("Mileage", "קילומטראז'"), whole(i.km))
            if (i.repairs.isNotEmpty()) Pair(t("Repaired since the last one", "תוקן מאז הקודם"), i.repairs.joinToString("\n"))
            if (i.notes.isNotEmpty()) Body(i.notes)
            Other(t("Edit", "ערוך")) { edit = true }
        } else {
            var title by remember { mutableStateOf(i.title) }; var km by remember { mutableStateOf(if (i.km.isNaN()) "" else "%.0f".format(Locale.ROOT, i.km)) }; var notes by remember { mutableStateOf(i.notes) }; var rep by remember { mutableStateOf(i.repairs.joinToString("\n")) }
            Field(t("Name", "שם"), title) { title = it }
            Field(t("Mileage", "קילומטראז'"), km, number = true) { km = it }
            Field(t("Repaired since the last session, a line each", "תוקן מאז המפגש הקודם, שורה לכל אחד"), rep, lines = 2) { rep = it }
            Field(t("Notes", "הערות"), notes, lines = 3) { notes = it }
            Soft(t("Never write the car's number here: an export with it in would be refused.", "אל תכתוב כאן את מספר השלדה: ייצוא שמכיל אותו ייעצר."))
            Other(t("Save", "שמור")) { store.edit(id) { it.copy(title = title.trim(), km = km.replace(",", "").toDoubleOrNull() ?: Double.NaN, notes = notes.trim(), repairs = rep.lines().map { l -> l.trim() }.filter { l -> l.isNotEmpty() }) }; edit = false }
        }
    }
}

/* ───── one result, and the windows behind it ───── */
@Composable fun ResultScreen(nav: Nav, id: String, what: String) {
    val store = LocalApp.current.store
    val s = rememberWork(id) { Found(store.summary(id)) }
    val title = when (what) { "gears" -> t("Gears", "הילוכים"); "pull" -> t("Against engine speed", "מול סל\"ד"); "marks" -> t("What you marked", "מה שסימנת"); "mounts" -> t("Past the mounts", "מעבר לתושבות"); "heat" -> t("Heat map", "מפת חום"); "extras" -> t("Extra tests", "בדיקות נוספות"); else -> t("The recording itself", "ההקלטה עצמה") }
    Page(title, nav::back) {
        if (s == null) return@Page Wait()
        val x = s.it ?: return@Page Body(t("Not worked out yet.", "עוד לא חושב."))
        val a = store.config.analysis
        Answers.of(x.results, a).firstOrNull { it.key == what }?.let { Card { Text(t(it.title), style = Type.head); Body(t(it.text)) } }
        when (what) { "gears" -> Gears(x.results); "pull" -> Curves(x.results, false); "mounts" -> Curves(x.results, true); "marks" -> MarkList(x, store.dir(id)); "heat" -> HeatCard(x.results, a.orders); "extras" -> ExtraResults(x); else -> QualityCard(x) }
        if (what != "quality" && !x.quality.good) Card { QualityLine(x.quality) }
        for (n in x.results.notes) Soft("• " + noteText(n))
    }
}
@Composable fun noteText(n: String) = when (n) {
    "no phone data: engine figures only" -> t(n, "אין נתוני טלפון: רק נתוני המנוע"); "engine speed is an estimate from the shake: needs car data" -> t(n, "הסל\"ד הוא הערכה מתוך הרעידה: נדרשים נתוני רכב")
    "engine speed unknown: needs car data" -> t(n, "הסל\"ד לא ידוע: נדרשים נתוני רכב"); "phone and box clocks not matched" -> t(n, "שעוני הטלפון והקופסה לא סונכרנו"); "rough road" -> t(n, "כביש משובש"); else -> n
}
@Composable private fun OrderPicker(orders: List<Double>, at: Int, set: (Int) -> Unit) { Choices { for ((i, o) in orders.withIndex()) Choice(orderLabel(o), at == i) { set(i) } }; Soft(t("Shake that comes ", "רעידה שמגיעה ") + t(orderName(orders.getOrElse(at) { 0.5 })) + ".") }

@Composable private fun Gears(r: Results) {
    val rows = r.gears.sortedWith(compareBy({ it.place }, { it.ac }, { listOf("P", "R", "N", "D").indexOf(it.gear) }))
    if (rows.isEmpty()) return Body(t("Not recorded: warm idle in the gears (test P4).", "לא הוקלט: סרק חם בהילוכים (בדיקה P4)."))
    val orders = rows.firstOrNull { it.shake.isNotEmpty() }?.shake?.map { it.order } ?: emptyList()
    var at by remember { mutableIntStateOf(0) }; var pick by remember { mutableIntStateOf(-1) }; var ac by remember { mutableStateOf(rows.all { it.ac }) }
    val places = rows.map { it.place }.distinct(); var place by remember { mutableStateOf(places.first()) }
    if (places.size > 1) Choices { for (p in places) Choice(t(placeName(p)).ifEmpty { "–" }, place == p) { place = p; pick = -1 } }
    if (rows.any { it.ac } && rows.any { !it.ac }) Choices { Choice(t("A/C off", "מזגן כבוי"), !ac) { ac = false; pick = -1 }; Choice(t("A/C on", "מזגן פועל"), ac) { ac = true; pick = -1 } }
    val g = rows.filter { it.place == place && it.ac == ac }
    if (g.isEmpty()) return Body(t("Not recorded.", "לא הוקלט."))
    if (orders.isNotEmpty() && g.all { it.shake.size == orders.size }) {
        OrderPicker(orders, at) { at = it }
        Card { Text(t("Body shake, m/s²", "רעידת מרכב, m/s²"), style = Type.head); Columns(g.map { val q = it.shake[at]; Column1(it.gear, q.size, q.lo, q.hi, q.floor) }, LocalLook.current.order(at), pick, t("Body shake in each gear", "רעידת מרכב בכל הילוך")) { pick = it }; Soft(t("Bar: the middle window. Line: its 90 % range. Dashed: the noise there. Tap a gear for its windows.", "עמודה: החלון האמצעי. קו: טווח 90%. מקווקו: הרעש שם. הקש על הילוך לחלונות שלו.")) }
    }
    if (g.any { it.engine != null }) Card { Text(t("The engine's own unevenness, ± rpm", "אי-האחידות של המנוע עצמו, ± סל\"ד"), style = Type.head); val e = g.filter { it.engine != null }; Columns(e.map { val q = it.engine!!; Column1(it.gear, q.size, q.lo, q.hi, q.floor) }, LocalLook.current.soft, -1, t("Engine unevenness in each gear", "אי-אחידות המנוע בכל הילוך")) { n -> pick = g.indexOf(e[n]) }; Soft(t("Once every two turns, in the same seconds, from the car's own engine speed.", "פעם בשני סיבובים, באותן שניות, מהסל\"ד של הרכב.")) }
    for (x in g) Card { Pair(t("Gear ", "הילוך ") + ltr(x.gear), num(x.rpm, 0) + " " + unit("rpm"), true); for (q in x.shake) Pair(orderLabel(q.order), num(q.size, 3) + (if (q.real) "" else t(" (noise)", " (רעש)"))); x.engine?.let { Pair(t("Engine", "מנוע"), ltr("±") + num(it.size, 2) + " " + unit("rpm")) }; Soft(rests(x.windows, x.seconds)) }
    val sel = g.getOrNull(pick)
    if (sel != null) WindowsCard(r.windows.filter { it.kind == "idle" && it.gear == sel.gear && it.ac == sel.ac && it.place == sel.place }, t("Windows behind ", "החלונות מאחורי ") + ltr(sel.gear))
}

/** Every window a figure rests on. */
@Composable fun WindowsCard(w: List<Win>, title: String) = Card {
    Text(title, style = Type.head)
    val first = w.minOfOrNull { it.tUs } ?: return@Card Soft(t("None.", "אין."))
    Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) { for (h in listOf(t("At", "זמן"), unit("rpm"), orderKey(0.5) + " m/s²", "± " + unit("rpm"))) Soft(h) }
    for (x in w.take(60)) Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) { Text(clock((x.tUs - first) / 1e6), style = Type.small); Text(num(x.rpm, 0), style = Type.small); Text(num(x.shake.firstOrNull() ?: Double.NaN, 3), style = Type.small); Text(num(x.ripple, 1), style = Type.small) }
    if (w.size > 60) Soft(t("and ", "ועוד ") + ltr("${w.size - 60}") + t(" more, in the export", ", בייצוא"))
}

@Composable private fun Curves(r: Results, pass: Boolean) {
    val names = mapOf("pull" to t("Gentle pull", "האצה עדינה"), "light" to t("Light pedal", "דוושה קלה"), "sweep" to t("Revs in P", "סל\"ד ב-P"))
    if (r.curves.isEmpty()) return Body(t("Not recorded: a gentle pull with the converter locked (tests D1 to D4), or the sweep in P (P6).", "לא הוקלט: האצה עדינה כשהממיר נעול (בדיקות D1 עד D4), או עלייה ב-P (P6)."))
    var kind by remember { mutableStateOf(r.curves.first().kind) }
    val c = r.curves.first { it.kind == kind }
    Choices { for (x in r.curves) Choice(names[x.kind] ?: x.kind, kind == x.kind) { kind = x.kind } }
    val l = LocalLook.current; val x = c.points.map { it.rpm }
    var pick by remember(kind) { mutableIntStateOf(-1) }
    if (pass) {
        val p = c.points.filter { !it.passThrough.isNaN() }
        if (p.isEmpty()) Body(t("Needs both the phone and the car's data.", "נדרשים גם הטלפון וגם נתוני הרכב."))
        else Card { Text(t("Body shake for each rpm of engine surge", "רעידת מרכב על כל סל\"ד של גל מנוע"), style = Type.head); Lines(listOf(Series("", l.accent, p.map { it.rpm }, p.map { it.passThrough }, p.map { it.passLo }, p.map { it.passHi })), "rpm", "m/s²", t("Pass-through against engine speed", "מעבר מול סל\"ד"), 4) }
    } else {
        val n = c.points.maxOfOrNull { it.shake.size } ?: 0
        // Each order in a chart of its own scale would hide which is the largest: all four on one.
        if (n > 0) Card { Text(t("Body shake, m/s²", "רעידת מרכב, m/s²"), style = Type.head); val pts = c.points.filter { it.shake.size == n }
            Lines((0 until n).map { i -> Series(orderLabel(pts[0].shake[i].order), l.order(i), pts.map { it.rpm }, pts.map { it.shake[i].size }, pts.map { it.shake[i].lo }, pts.map { it.shake[i].hi }) }, "rpm", "m/s²", t("Body shake at each order against engine speed", "רעידת מרכב בכל סדר מול סל\"ד")) }
        if (c.points.any { it.engine != null }) Card { Text(t("The engine's surge, ± rpm", "הגל של המנוע, ± סל\"ד"), style = Type.head); Lines(listOf(Series("", l.soft, x, c.points.map { it.engine?.size ?: Double.NaN }, c.points.map { it.engine?.lo ?: Double.NaN }, c.points.map { it.engine?.hi ?: Double.NaN })), "rpm", "rpm", t("Engine surge against engine speed", "גל המנוע מול סל\"ד"), 1) }
    }
    Card { Text(t("Every step", "כל צעד"), style = Type.head)
        for ((i, p) in c.points.withIndex()) Column(Modifier.fillMaxWidth().clickable { pick = i }.padding(vertical = 4.dp)) { Pair(num(p.rpm, 0) + " " + unit("rpm"), if (pass) num(p.passThrough, 4) else (p.shake.firstOrNull()?.let { num(it.size, 3) + " " + ltr("m/s²") } ?: "") + (p.engine?.let { " · " + ltr("±") + num(it.size, 1) } ?: "")); Soft(rests(p.windows, p.seconds)) } }
    c.points.getOrNull(pick)?.let { p -> WindowsCard(r.windows.filter { it.kind == kind && kotlin.math.abs(it.rpm - p.rpm) <= 25.01 }, t("Windows behind ", "החלונות מאחורי ") + num(p.rpm, 0)) }
}

@Composable private fun HeatCard(r: Results, orders: List<Double>) { val h = r.heat; if (h == null || h.rpms.isEmpty()) Body(t("Not recorded: needs the phone's data and an engine speed.", "לא הוקלט: נדרשים נתוני טלפון וסל\"ד.")) else Card { Heat(h, orders, t("Shake by frequency and engine speed", "רעידה לפי תדר וסל\"ד")) } }

@Composable private fun MarkList(x: Summary, dir: shake.core.SessionDir) {
    val m = x.results.markers
    if (m.isEmpty()) return Body(t("Press a volume key when you feel it, also with the screen off.", "לחץ על מקש עוצמה כשאתה מרגיש, גם כשהמסך כבוי."))
    val first = rememberWork(dir.id) { dir.info().startNs } ?: 0L
    val names = mapOf("steady" to t("A steady flutter", "רעד רציף"), "knock" to t("Single knocks", "מכות בודדות"), "both" to t("Both at once", "שניהם יחד"), "unclear" to t("Unclear", "לא ברור"))
    for (k in m) Card {
        Pair(names[k.kind] ?: k.kind, if (first > 0) clock((k.tNs - first) / 1e9) else "", true)
        if (k.said.isNotEmpty()) Soft(t("You said: ", "אמרת: ") + (FELT.firstOrNull { it.first == k.said }?.second?.let { t(it) } ?: k.said))
        if (k.order > 0) Pair(orderLabel(k.order), num(k.size, 3) + " " + ltr("m/s²") + t(", noise ", ", רעש ") + num(k.floor, 3))
        if (!k.rpm.isNaN()) Pair(unit("rpm"), num(k.rpm, 0)); if (!k.speed.isNaN()) Pair(unit("km/h"), num(k.speed, 0))
        for (s in k.spikes.take(6)) Pair(t("Knock ", "מכה ") + num((s.tNs - k.tNs) / 1e9, 1) + " " + unit("s"), num(s.size, 2) + " " + ltr("m/s²") + ", " + num(s.ms, 0) + " " + unit("ms"))
    }
    Soft(t("From 10 s before each mark to 5 s after it.", "מ-10 שניות לפני כל סימון עד 5 שניות אחריו."))
}

@Composable fun QualityCard(x: Summary) {
    Card { QualityLine(x.quality)
        Pair(t("Clocks", "שעונים"), when (x.results.sync) { "measured" -> t("measured, within ", "נמדדו, עד ") + num(x.results.syncWorstMs, 1) + " " + unit("ms"); "estimated" -> t("estimated from the revs", "הוערכו לפי הסל\"ד"); "phone" -> t("phone only", "טלפון בלבד"); else -> t("not matched", "לא סונכרנו") })
        Pair(t("Engine speed from", "סל\"ד מתוך"), when (x.results.rpmFrom) { "car" -> t("the car", "הרכב"); "estimate" -> t("the shake, an estimate", "הרעידה, הערכה"); else -> t("nothing", "כלום") })
        x.ring?.let { Pair(t("Mount rings at", "הקיבוע מצלצל ב-"), num(it.hz, 0) + " Hz") }
        if (!x.results.road.isNaN()) Pair(t("Road roughness", "גסות הכביש"), num(x.results.road, 2) + " " + ltr("m/s²")) }
    for (q in x.quality.sensors) Card { Text(if (q.key == "accel") t("Accelerometer", "מד תאוצה") else t("Gyroscope", "ג'ירוסקופ"), style = Type.head); Pair(t("Samples", "דגימות"), whole(q.samples.toDouble())); Pair(t("Samples a second", "דגימות בשנייה"), num(q.hz, 1)); Pair(t("Gaps", "פערים"), ltr("${q.gaps}") + if (q.gaps > 0) t(", longest ", ", הארוך ") + num(q.longestGapMs, 1) + " " + unit("ms") else ""); Pair(t("Uneven", "אי-אחידות"), num(q.unevenPercent, 1) + ltr("%")); if (q.clipped > 0) Pair(t("At the sensor's limit", "בקצה טווח החיישן"), ltr("${q.clipped}")) }
    if (x.quality.flags.isNotEmpty()) Card { Text(t("Flags", "דגלים"), style = Type.head); for (f in x.quality.flags.take(40)) Soft("• " + ltr(f.text) + if (f.test.isNotEmpty()) " (" + ltr(f.test) + ")" else "") }
}

private fun <T> middle(e: List<T>, f: (T) -> Double) = shake.core.Stats.median(e.map(f).filter { !it.isNaN() }.toDoubleArray())
@Composable private fun ExtraResults(x: Summary) {
    var any = false
    @Composable fun part(en: String, he: String, show: Boolean, c: @Composable () -> Unit) { if (show) { any = true; Card { Text(t(en, he), style = Type.head); c() } } }
    val r = x.results
    part("Starts", "התנעות", x.starts.isNotEmpty()) { for (s in x.starts) { Pair(t("Coolant ", "מי קירור ") + num(s.coolant, 0) + ltr("°C"), num(s.crankS, 2) + " " + unit("s") + t(" at ", " ב-") + num(s.crankRpm, 0) + " " + unit("rpm")); Soft(t("first peak ", "שיא ראשון ") + num(s.firstPeak, 0) + t(", after 10 s ", ", אחרי 10 שנ' ") + num(s.rpmAfter10s, 0) + " " + unit("rpm")) } }
    part("Cranking, by the magnetic field", "התנעה, לפי השדה המגנטי", x.cranks.isNotEmpty()) { for (k in x.cranks) { Pair(num(k.rpm, 0) + " " + unit("rpm"), k.places.joinToString("  ") { ltr("%+.0f%%".format(Locale.ROOT, it)) }) }; Soft(t("Each place in the firing order against the average dip. Which cylinder it is cannot be told without cylinder 1's spark.", "כל מקום בסדר ההצתה מול השקע הממוצע. אי אפשר לומר איזה צילינדר זה בלי הניצוץ של צילינדר 1.")) }
    part("Going into gear", "שילוב הילוך", x.engagements.isNotEmpty()) { for ((k, e) in x.engagements.groupBy { it.from to it.to }) { Pair(ltr("${k.first} → ${k.second}") + "  " + ltr("×${e.size}"), num(middle(e) { it.thump }, 2) + " " + ltr("m/s²") + middle(e) { it.turbineS }.let { if (it.isNaN()) "" else ", " + num(it, 2) + " " + unit("s") }) }; Soft(t("The largest thump, and how long the gearbox input took to come down.", "המכה הגדולה ביותר, וכמה זמן לקח לכניסת הגיר לרדת.")) }
    part("Loads at idle", "עומסים בסרק", x.loads.isNotEmpty()) { for ((k, e) in x.loads.groupBy { it.what to it.on }) { Pair(k.first + (if (k.second) t(" on", " נדלק") else t(" off", " נכבה")) + "  " + ltr("×${e.size}"), num(middle(e) { it.drop }, 0) + " " + unit("rpm") + ", " + num(middle(e) { it.recoverS }, 1) + " " + unit("s")) }; Soft(t("How far idle went at first, and how long until it stood again.", "כמה הסרק זז בהתחלה, וכמה זמן עד שהתייצב.")) }
    part("Coasting with no fuel", "גלישה בלי דלק", x.coast?.engine != null) { val c = x.coast!!; Pair(t("Engine", "מנוע"), ltr("±") + num(c.engine!!.size, 2) + " " + unit("rpm")); for (o in c.body) Pair(orderLabel(o.order), num(o.size, 3) + if (o.real) "" else t(" (noise)", " (רעש)")); Soft(ltr("${c.windows}") + t(" windows", " חלונות")) }
    part("Converter lets go", "שחרור הממיר", x.releases.isNotEmpty()) { for ((b, e) in x.releases.groupBy { it.braking }) Pair(if (b) t("Braking", "בבלימה") else t("Not braking", "בלי בלימה"), num(shake.core.Stats.median(e.map { it.speed }.toDoubleArray()), 0) + " " + unit("km/h") + "  " + ltr("×${e.size}")) }
    part("Braking shake at the wheels' rhythm", "רעידה בבלימה בקצב הגלגלים", x.judder.isNotEmpty()) { for (j in x.judder) Pair(num(j.speed, 0) + " " + unit("km/h"), num(j.turn, 3) + " / " + num(j.twice, 3) + t(", beside ", ", ליד ") + num(j.beside, 3)); Soft(t("Once and twice a wheel turn, m/s², and beside it.", "פעם ופעמיים בסיבוב גלגל, m/s², ולידו.")) }
    part("Wheels against speed", "גלגלים מול מהירות", r.wheels.isNotEmpty()) { val l = LocalLook.current; val w = r.wheels.sortedBy { it.speed }; Lines(listOf(Series(t("Once a turn", "פעם בסיבוב"), l.order(0), w.map { it.speed }, w.map { it.turn }), Series(t("Twice a turn", "פעמיים בסיבוב"), l.order(2), w.map { it.speed }, w.map { it.twice }), Series(t("Beside them", "לידם"), l.soft, w.map { it.speed }, w.map { it.beside })), "km/h", "m/s²", t("Shake at the wheels' rhythm against speed", "רעידה בקצב הגלגלים מול מהירות")) }
    part("Bounce", "הקפצה", x.bounces.isNotEmpty()) { for (b in x.bounces) Pair(ltr(b.b.corner), num(b.b.hz, 2) + " Hz, " + t("each swing keeps ", "כל תנודה שומרת ") + num(100 * kotlin.math.exp(-2 * Math.PI * b.b.damping / kotlin.math.sqrt(1 - (b.b.damping * b.b.damping).coerceAtMost(0.98))), 0) + ltr("%")); Soft(t("Compare left with right on the same axle.", "השווה שמאל לימין באותו סרן.")) }
    part("Single jolts", "מכות בודדות", x.corners.any { it.spikes.isNotEmpty() }) { for (c in x.corners) Pair(ltr("${c.test} ${c.label} ${c.round}"), ltr("${c.spikes.size}") + (c.spikes.maxOfOrNull { it.size }?.let { t(", largest ", ", הגדולה ") + num(it, 1) + " " + ltr("m/s²") } ?: "")) }
    part("Sound", "קול", x.sounds.isNotEmpty()) { for (s in x.sounds) { val k = s.ticking; Pair(ltr("${s.test} ${s.label}"), if (k == null) t("spectrum only", "ספקטרום בלבד") else num(k.tick, 1) + ltr("%") + if (k.tickReal) "" else t(" (noise)", " (רעש)")) }; Soft(t("How much the 2 to 10 kHz loudness swings once every two turns. For information only.", "כמה העוצמה ב-2 עד 10 kHz מתנדנדת פעם בשני סיבובים. למידע בלבד.")) }
    if (!any) Body(t("None of them were recorded.", "אף אחת מהן לא הוקלטה."))
}

/* ───── before and after ───── */
@Composable fun CompareScreen(nav: Nav, id: String) {
    val store = LocalApp.current.store
    val others = store.sessions.filter { it.dir.id != id && it.worked }
    val me = store.row(id)?.info
    var with by remember { mutableStateOf(others.firstOrNull { me != null && it.info.startWallMs < me.startWallMs && it.info.demo == me.demo }?.dir?.id ?: others.firstOrNull()?.dir?.id ?: "") }
    val c = store.config.analysis
    val res = rememberWork(id, with) { if (with.isEmpty()) Found(null) else { val a = store.summary(with); val b = store.summary(id); Found(if (a == null || b == null) null else { val old = (store.row(with)?.info?.startWallMs ?: 0) <= (me?.startWallMs ?: 0); (if (old) a to b else b to a).let { (x, y) -> Triple(Analyzer.compare(x.results, y.results, c), x.session, y.session) } }) } }
    Page(t("Before and after", "לפני ואחרי"), nav::back) {
        if (others.isEmpty()) return@Page Card { Body(t("Another worked-out session is needed.", "נדרש עוד מפגש מחושב.")) }
        Head(t("Against", "מול"))
        Choices { for (o in others.take(12)) Choice(o.info.title.ifEmpty { day(o.info.startWallMs) }, with == o.dir.id) { with = o.dir.id } }
        if (res == null) return@Page Wait()
        val x = res.it ?: return@Page Body(t("One of them does not read.", "אחד מהם לא נקרא."))
        Card { Pair(t("Before", "לפני"), name(store, x.second)); Pair(t("After", "אחרי"), name(store, x.third)); store.row(x.third)?.info?.repairs?.takeIf { it.isNotEmpty() }?.let { Pair(t("Repaired between", "תוקן ביניהם"), it.joinToString("\n")) } }
        if (x.first.isEmpty()) Body(t("Nothing in both that matches: the same gear or revs, A/C and phone place, at least ${c.minWindows} windows each.", "אין בשניהם מצב תואם: אותו הילוך או סל\"ד, מזגן ומקום טלפון, לפחות ${c.minWindows} חלונות בכל אחד."))
        val clear = x.first.filter { it.clear }
        if (x.first.isNotEmpty()) Card { Body(if (clear.isEmpty()) t("No clear change anywhere: every range includes zero.", "אין שינוי ברור בשום מקום: כל הטווחים כוללים אפס.") else ltr("${clear.size}") + t(" of ", " מתוך ") + ltr("${x.first.size}") + t(" comparisons changed clearly.", " השוואות השתנו בבירור.")) }
        for ((k, list) in x.first.groupBy { it.what }) ChangeCard(k, list)
        if (x.first.isNotEmpty()) Soft(t("The line is the 90 % range of the change, found by drawing whole windows again; the middle is no change.", "הקו הוא טווח 90% של השינוי, מדגימה חוזרת של חלונות שלמים; האמצע הוא ללא שינוי."))
    }
}
private fun name(s: Store, id: String) = s.row(id)?.info?.let { it.title.ifEmpty { day(it.startWallMs) } } ?: id
@Composable private fun state(k: String): String {
    val i = k.lastIndexOf(": "); val what = if (k.substring(i + 2) == "engine") t("engine's unevenness, rpm", "אי-אחידות המנוע, סל\"ד") else t("body shake, m/s²", "רעידת מרכב, m/s²")
    if (!LocalHe.current) return k.substring(0, i).replaceFirstChar { it.uppercase() } + ": " + what
    return k.substring(0, i).split(", ").joinToString(", ") { when (it) { "idle" -> "סרק"; "pull" -> "האצה"; "light" -> "דוושה קלה"; "sweep" -> "עלייה ב-P"; "A/C on" -> "מזגן פועל"; in ALL_PLACES.map { p -> p.first } -> placeName(it).he; else -> ltr(it) } } + ": " + what
}
@Composable private fun ChangeCard(k: String, list: List<Change>) = Card {
    Text(state(k), style = Type.head)
    for (c in list) { val reach = list.maxOf { maxOf(kotlin.math.abs(it.lo), kotlin.math.abs(it.hi)) }.coerceAtLeast(1e-6); val d = if (k.endsWith("engine")) 2 else 3
        Pair(orderLabel(c.order), num(c.before, d) + " → " + num(c.after, d)); Whisker(c.change, c.lo, c.hi, reach, c.clear)
        Soft(if (c.clear) (if (c.change < 0) t("Less: ", "פחות: ") else t("More: ", "יותר: ")) + ltr("%+.${d}f (%+.${d}f … %+.${d}f)".format(Locale.ROOT, c.change, c.lo, c.hi)) + ", " + ltr("${c.windowsBefore} / ${c.windowsAfter}") + t(" windows", " חלונות") else t("No clear change", "אין שינוי ברור") + ", " + ltr("${c.windowsBefore} / ${c.windowsAfter}") + t(" windows", " חלונות")) }
}

/* ───── drive report ───── */
@Composable fun ReportScreen(nav: Nav, id: String) {
    val store = LocalApp.current.store
    val list = store.sessions
    val got = rememberWork(id, list.size) {
        val s = store.summary(id); val me = store.row(id)?.info
        // This car's own earlier values, oldest first.
        val old = list.filter { it.worked && it.info.demo == me?.demo && it.info.startWallMs <= (me?.startWallMs ?: 0) }.take(12).reversed().mapNotNull { store.summary(it.dir.id) }
        val past = HashMap<String, List<Double>>()
        s?.report?.forEach { l -> past[l.key] = old.mapNotNull { o -> o.report.firstOrNull { it.key == l.key && it.recorded }?.value } }
        Found(s) to past
    }
    var all by remember { mutableStateOf(false) }
    Page(t("Drive report", "דוח נסיעה"), nav::back, scroll = false) {
        if (got == null) return@Page Wait()
        val s = got.first.it
        if (s == null || s.report.isEmpty()) return@Page Card { Body(t("Needs car data.", "נדרשים נתוני רכב.")) }
        LazyColumn(Modifier.fillMaxSize(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            item { Column(verticalArrangement = Arrangement.spacedBy(8.dp)) { Soft(t("Measured, with what held at the time. No limits: compare with this car's own earlier drives. The line shows them.", "מדידות, עם התנאים ששררו. אין גבולות: השווה לנסיעות קודמות של הרכב הזה. הקו מציג אותן.")); Toggle(t("Show what was not recorded", "הצג גם מה שלא הוקלט"), all) { all = it } } }
            for ((g, lines) in s.report.filter { all || it.recorded }.groupBy { it.group.en }) { item(key = g) { Head(t(lines[0].group)) }
                items(lines, key = { "$g ${it.key}" }) { l -> Card {
                    val name = t(l.name)
                    if (l.recorded) Pair(name, num(l.value, if (kotlin.math.abs(l.value) >= 100) 0 else if (kotlin.math.abs(l.value) < 2) 2 else 1) + " " + (if (l.unit.isEmpty()) "" else unit(l.unit)), true) else Pair(name, t("not recorded", "לא הוקלט"))
                    Soft(t(l.whileT) + if (l.recorded) " · " + num(l.seconds, 0) + " " + (if (l.counted) t("readings", "קריאות") else unit("s")) else "")
                    if (l.note.isNotEmpty()) Soft(ltr(l.note))
                    val p = got.second[l.key] ?: emptyList(); if (l.recorded && p.size > 1) Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(10.dp), Alignment.CenterVertically) { Spark(p, name, Modifier.weight(1f)); Soft(ltr("${p.size}") + t(" drives", " נסיעות")) }
                } } }
            if (s.releases.isEmpty() && s.starts.isEmpty()) return@LazyColumn
        }
    }
}

/* ───── open questions ───── */
@Composable fun QuestionsScreen(nav: Nav) {
    val app = LocalApp.current; val store = app.store
    val real = store.sessions.filter { it.worked && !it.info.demo }
    val cards = rememberWork(real.size, store.diary, store.config) { shake.core.Cards.all(real.take(30).mapNotNull { r -> store.summary(r.dir.id)?.let { r.dir to it } }, store.diary, store.config) }
    Page(t("Open questions", "שאלות פתוחות"), nav::back) {
        Soft(t("What was measured for each, and what it would go with. Never a verdict.", "מה נמדד לכל אחת, ולמה זה מתאים. אף פעם לא פסק דין."))
        if (cards == null) return@Page Wait()
        for (c in cards) Card {
            Text(t(c.q.title), style = Type.head)
            Soft(t("Could be: ", "ייתכן: ") + t(c.q.causes))
            if (c.facts.isEmpty()) Body(t("Nothing recorded for it yet.", "עוד לא הוקלט לזה דבר."))
            for (f in c.facts) { Body("• " + t(f.text)); f.fits?.let { Soft(t("would go with: ", "מתאים ל: ") + t(it)) } }
            if (c.done.isNotEmpty()) Soft(t("Tests done: ", "בדיקות שבוצעו: ") + c.done.joinToString(", ") { ltr("${it.first.id} (${it.second.toInt()} s)") })
            val n = c.next
            if (n != null) { Pair(t("Next", "הבאה"), ltr(n.id) + " " + t(n.name)); Soft(t(n.how)); Other(t("Record it", "הקלט אותה")) { nav.go(To.Choose(n.group)) } } else Soft(t(c.nextWhy))
        }
    }
}
