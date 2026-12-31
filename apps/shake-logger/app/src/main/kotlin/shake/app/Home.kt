package shake.app

import android.net.Uri
import android.os.StatFs
import android.provider.OpenableColumns
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import shake.core.T2
import shake.core.TestDef

/** Where a phone may lie. The key is what the export says; the tests' own places are in the settings. */
val PLACES = listOf("seat rail" to T2("Driver's seat rail", "מסילת מושב הנהג"), "gearbox tunnel" to T2("Floor beside the gearbox tunnel", "הרצפה ליד מנהרת הגיר"))
val ALL_PLACES = PLACES + listOf("battery" to T2("On the battery", "על המצבר"), "tailpipe" to T2("Beside the tailpipe", "ליד המפלט"), "engine left" to T2("Left side of the engine", "צד שמאל של המנוע"), "engine right" to T2("Right side of the engine", "צד ימין של המנוע"))
fun placeName(p: String) = ALL_PLACES.firstOrNull { it.first == p }?.second ?: T2(p, p)
val GROUPS = listOf("parked" to T2("Parked tests", "בדיקות בעמידה"), "driving" to T2("Driving tests", "בדיקות בנסיעה"), "extra" to T2("Extra tests", "בדיקות נוספות"), "phone" to T2("Phone sensor tests", "בדיקות עם חיישני הטלפון"))

@Composable fun boxLine(b: Box): Pair<Mood, String> = when (b.state) {
    Box.State.OFF -> Mood.NONE to t("Switched off in the settings", "כבוי בהגדרות")
    Box.State.NO_WIFI -> Mood.NONE to t("Not on its Wi-Fi", "לא מחובר ל-Wi-Fi שלה")
    Box.State.JOINING -> Mood.WARN to t("Joining its Wi-Fi", "מתחבר ל-Wi-Fi שלה")
    Box.State.SEARCHING -> Mood.WARN to t("On its Wi-Fi, no answer yet", "מחובר ל-Wi-Fi, עוד אין תשובה")
    Box.State.OLD -> Mood.WARN to t("Its phone link is off, or its firmware has none: the black box is fetched at the end", "ה-Phone link כבוי או שאינו בקושחה: הקופסה השחורה תורד בסוף")
    Box.State.NO_KEY -> Mood.WARN to t("The pairing key is missing", "חסר מפתח צימוד")
    Box.State.WRONG_KEY -> Mood.BAD to t("The pairing key is wrong", "מפתח הצימוד שגוי")
    Box.State.LINKED -> if (b.status?.noBox == true) Mood.BAD to t("Connected, but its black box is off", "מחובר, אבל הקופסה השחורה כבויה")
        else if (b.status?.held == true) Mood.WARN to t("Connected: it is saving an event of its own first", "מחובר: היא שומרת קודם אירוע משלה")
        else Mood.READY to t("Connected", "מחובר") + (b.status?.let { " · " + ltr("${it.canPerS}") + t(" frames a second", " הודעות בשנייה") } ?: "")
}
@Composable fun boxFix(b: Box): String = when (b.state) {
    Box.State.NO_WIFI -> t("Join the box's Wi-Fi, or enter its name in the settings and the app joins it.", "התחבר ל-Wi-Fi של הקופסה, או הזן את שמו בהגדרות והאפליקציה תתחבר.")
    Box.State.NO_KEY, Box.State.WRONG_KEY -> t("Copy the key from the box's portal: Settings, Phone link.", "העתק את המפתח מהפורטל של הקופסה: Settings, Phone link.")
    Box.State.SEARCHING -> t("In the box's portal, switch the phone link on.", "בפורטל של הקופסה, הפעל את Phone link.")
    Box.State.LINKED -> if (b.status?.noBox == true) t("In the box's portal: Settings, Advanced, Black box. It needs a module with PSRAM.", "בפורטל של הקופסה: Settings, Advanced, Black box. דרוש רכיב עם PSRAM.")
        else if (b.status?.held == true) t("It goes on by itself once the car has stood still for a few seconds.", "היא ממשיכה לבד אחרי שהרכב עומד כמה שניות.") else ""
    Box.State.OLD -> t("In the box's portal, switch the phone link on. Or keep the ignition on until the black box is fetched: its last 15 minutes.", "בפורטל של הקופסה, הפעל את Phone link. או השאר סוויץ' פתוח עד סוף ההורדה. נשמרות רק 15 הדקות האחרונות.")
    else -> ""
}

@Composable fun WorkingCard(store: Store, id: String? = null) {
    val w = store.working ?: return
    if (id != null && w.id != id) return
    if (w.failed != null) Card(edge = LocalLook.current.bad) { Badge(Mood.BAD, t(w.what)); Body(w.failed); Other(t("Close", "סגור")) { store.dismiss() } }
    else Card { Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) { CircularProgressIndicator(color = LocalLook.current.accent); Body(t(w.what)) } }
}

@Composable fun HomeScreen(nav: Nav) {
    val app = LocalApp.current; val store = app.store
    DisposableEffect(Unit) { app.box.watch(); onDispose { app.box.unwatch() } }
    val free = remember(store.sessions) { StatFs(store.root.path).availableBytes }
    Page(t("Shake Logger", "מד רעידות"), bottom = { Main(t("Start a guided session", "התחל מפגש מודרך")) { nav.go(To.Choose("parked")) } }) {
        if (store.recovered.isNotEmpty()) Card(edge = LocalLook.current.warn) {
            Badge(Mood.WARN, t("A recording was cut off and is saved", "הקלטה נקטעה ונשמרה"))
            Body(t("It ended without Stop. What was written is all there.", "היא הסתיימה בלי עצירה. כל מה שנכתב נשמר."))
            Other(t("Open it", "פתח אותה")) { val id = store.recovered.first(); store.recovered = emptyList(); nav.go(To.Session(id)); if (store.summary(id) == null) store.analyse(id) }
        }
        WorkingCard(store)
        Card {
            val (m, s) = boxLine(app.box)
            Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) { Text(t("The box", "הקופסה"), style = Type.head); Badge(m, if (m == Mood.READY) t("Connected", "מחובר") else null) }
            Body(s)
            val fix = boxFix(app.box); if (fix.isNotEmpty()) Soft(fix)
            app.box.status?.minutes?.let { Pair(t("Kept on the box", "נשמר בקופסה"), t("about ", "כ-") + num(it, 0) + " " + unit("min")) }
            if (app.box.state in listOf(Box.State.NO_WIFI, Box.State.NO_KEY, Box.State.WRONG_KEY)) Other(t("Set up the box", "הגדרת הקופסה")) { nav.go(To.Section(1)) }
            Pair(t("Free on the phone", "פנוי בטלפון"), megabytes(free) + " · " + t("about ", "כ-") + num(free / 140e6, 0) + t(" hours", " שעות"))
        }
        Tile(t("Free recording", "הקלטה חופשית"), t("Record a drive. Mark what you feel with a volume key.", "הקלט נסיעה. סמן מה שאתה מרגיש עם מקש העוצמה.")) { nav.go(To.Choose("free")) }
        Tile(t("Sessions", "מפגשים"), if (store.sessions.isEmpty()) t("None yet", "עוד אין") else ltr("${store.sessions.size}") + " · " + t("last ", "אחרון ") + day(store.sessions.first().info.startWallMs)) { nav.go(To.Sessions) }
        Tile(t("Open questions", "שאלות פתוחות"), t("What is known so far, and what to record next.", "מה ידוע עד עכשיו, ומה להקליט הלאה.")) { nav.go(To.Questions) }
        Tile(t("Diary", "יומן"), t("Plugs, repairs, fuel, garage results, photos.", "מצתים, תיקונים, דלק, תוצאות מוסך, תמונות.")) { nav.go(To.Diary) }
        Tile(t("Sensors and instruments", "חיישנים ומכשירי מדידה"), t("Live spectrum, sound, magnetic field, level.", "ספקטרום חי, קול, שדה מגנטי, פלס.")) { nav.go(To.Sensors) }
        Tile(t("Settings", "הגדרות"), t("Language, box, car, tests, every threshold.", "שפה, קופסה, רכב, בדיקות, כל הספים.")) { nav.go(To.Settings) }
    }
}

/** Which tests, and where the phone lies. */
@Composable fun ChooseScreen(nav: Nav, group: String) {
    val app = LocalApp.current; val cfg = app.store.config; val ask = LocalAsk.current
    if (group == "free") return FreeScreen(nav)
    val picked = remember { mutableStateListOf<String>().apply { addAll(cfg.tests.filter { it.group == "parked" }.map { it.id }) } }
    var shown by remember { mutableStateOf(group) }
    var place by remember { mutableStateOf(PLACES[0].first) }
    val list = cfg.tests.filter { it.group == shown }
    fun flip(d: TestDef) {
        if (d.id in picked) picked.remove(d.id) else {
            // Parked and driving tests are led differently, and a test with a place of its own goes alone.
            val clash = picked.mapNotNull { id -> cfg.tests.firstOrNull { it.id == id } }.filter { (it.group == "driving") != (d.group == "driving") || it.place != d.place }
            picked.removeAll(clash.map { it.id }.toSet()); picked.add(d.id)
        }
    }
    val tests = cfg.tests.filter { it.id in picked }
    Page(t("Guided session", "מפגש מודרך"), nav::back, bottom = {
        Main(t("Go on to the checks", "המשך לבדיקות המקדימות") + if (tests.isEmpty()) "" else " · " + ltr("${tests.size}"), tests.isNotEmpty()) {
            ask(MainActivity.wanted(cfg)) { RecordingService.start(app, Plan("guided", tests, tests.first().place.ifEmpty { place })); nav.home() }
        }
    }) {
        Card(edge = LocalLook.current.warn) {
            Badge(Mood.WARN, t("Safety", "בטיחות"))
            Body(if (shown == "driving" || tests.any { it.group == "driving" }) t("Dry, smooth, quiet road. Nothing needs a touch while the car moves: the voice leads, and the volume key marks.", "כביש יבש, חלק ושקט. אין צורך לגעת בטלפון בזמן נסיעה: הקול מנחה, ומקש העוצמה מסמן.")
                else t("Outdoors only: exhaust gas kills. Handbrake on, foot on the brake, nobody in front of or behind the car.", "רק בחוץ: גזי פליטה הורגים. בלם יד משוך, רגל על הבלם, אף אחד מלפנים או מאחור."))
        }
        Choices { for ((k, n) in GROUPS) Choice(t(n), shown == k) { shown = k } }
        for (d in list) Card(onClick = { flip(d) }, edge = if (d.id in picked) LocalLook.current.accent else null) {
            Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) { Text((if (d.id in picked) "✓ " else "") + ltr(d.id) + "  " + t(d.name), Modifier.weight(1f), style = Type.head); Soft(clock(d.steps.sumOf { it.seconds } * d.repeat)) }
            Soft(t(d.how))
            if (d.needsBox) Soft(t("Counts by itself only with the box.", "נספר מעצמו רק עם הקופסה."))
            if (d.place.isNotEmpty()) Soft(t("Phone: ", "טלפון: ") + t(placeName(d.place)))
        }
        if (tests.none { it.place.isNotEmpty() }) {
            Head(t("Where the phone lies", "איפה הטלפון מונח"))
            Choices { for ((k, n) in PLACES) Choice(t(n), place == k) { place = k } }
            Soft(t("Run the parked tests on the seat rail, then again beside the tunnel. Drive with it on the seat rail.", "הרץ את הבדיקות בעמידה על מסילת המושב, ואז שוב ליד המנהרה. בנסיעה: על מסילת המושב."))
        }
    }
}
@Composable private fun FreeScreen(nav: Nav) {
    val app = LocalApp.current; val cfg = app.store.config; val ask = LocalAsk.current
    var place by remember { mutableStateOf(PLACES[0].first) }
    Page(t("Free recording", "הקלטה חופשית"), nav::back, bottom = { Main(t("Go on to the checks", "המשך לבדיקות המקדימות")) { ask(MainActivity.wanted(cfg)) { RecordingService.start(app, Plan("free", emptyList(), place)); nav.home() } } }) {
        Card { Body(t("Records until you stop it, with the screen off too. A volume key, a headset button or the box's button marks what you feel; you are asked what it was once the car stands.", "מקליט עד שתעצור, גם כשהמסך כבוי. מקש עוצמה, כפתור אוזנייה או כפתור הקופסה מסמנים מה שהרגשת; כשהרכב עומד תישאל מה זה היה.")) }
        Head(t("Where the phone lies", "איפה הטלפון מונח"))
        Choices { for ((k, n) in PLACES) Choice(t(n), place == k) { place = k } }
        Soft(t("Sound: ", "קול: ") + t(shake.core.SettingRows.all.first { it.path == "record.sound" }.choices.first { it.first == cfg.record.sound }.second) + ". " + t("Changed in the settings.", "ניתן לשינוי בהגדרות."))
    }
}

fun kindName(i: shake.core.SessionInfo) = when { i.demo -> T2("Demonstration", "הדגמה"); i.kind == "replay" -> T2("Recording opened", "הקלטה שנפתחה"); i.kind == "free" -> T2("Free recording", "הקלטה חופשית"); else -> T2("Guided session", "מפגש מודרך") }

@Composable fun SessionsScreen(nav: Nav) {
    val app = LocalApp.current; val store = app.store
    val open = rememberOpen(null) { nav.go(To.Session(it)) }
    Page(t("Sessions", "מפגשים"), nav::back, scroll = false, bottom = { Main(t("Open a recording of the box's", "פתח הקלטה של הקופסה")) { open() } }) {
        WorkingCard(store)
        LazyColumn(Modifier.fillMaxSize(), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            if (store.loaded && store.sessions.isEmpty()) item { Card { Body(t("Nothing is recorded yet.", "עוד לא הוקלט דבר.")); Soft(t("The demonstration shows every screen with made-up data: a weak cylinder and a soft mount, and the same car after a repair.", "ההדגמה מציגה את כל המסכים עם נתונים מומצאים: צילינדר חלש ותושבת רכה, ואותו רכב אחרי תיקון.")) } }
            items(store.sessions, key = { it.dir.id }) { r ->
                Card(onClick = { nav.go(To.Session(r.dir.id)) }) {
                    Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) { Text(r.info.title.ifEmpty { day(r.info.startWallMs) }, Modifier.weight(1f), style = Type.head); Soft(megabytes(r.bytes)) }
                    Soft(t(kindName(r.info)) + (if (r.info.title.isNotEmpty()) " · " + day(r.info.startWallMs) else "") + (if (r.info.endNs > r.info.startNs) " · " + clock((r.info.endNs - r.info.startNs) / 1e9) else "") + if (r.worked) "" else " · " + t("not worked out yet", "עוד לא חושב"))
                }
            }
            item { Other(t("Make the demonstration", "צור הדגמה"), Modifier.fillMaxWidth(), store.working == null) { store.demo { nav.go(To.Session(it)) } } }
        }
    }
}

/** Picks a file of the box's: the black box or a raw recording. */
@Composable fun rememberOpen(into: String?, done: (String) -> Unit): () -> Unit {
    val c = LocalContext.current; val store = LocalApp.current.store
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { u: Uri? ->
        if (u != null) {
            val name = try { c.contentResolver.query(u, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { if (it.moveToFirst()) it.getString(0) else null } } catch (_: Exception) { null } ?: "recording"
            store.open(name, { c.contentResolver.openInputStream(u) ?: throw java.io.IOException("the file does not open") }, into, done)
        }
    }
    return { pick.launch(arrayOf("*/*")) }
}
