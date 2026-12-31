package shake.app

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.jsonPrimitive
import shake.core.Cond
import shake.core.Config
import shake.core.SettingRow
import shake.core.SettingRows
import shake.core.SignalDef
import shake.core.Step
import shake.core.T2
import shake.core.TestDef
import java.util.Locale

@Composable fun SettingsScreen(nav: Nav) {
    val app = LocalApp.current; val store = app.store
    var sure by remember { mutableStateOf(false) }
    Page(t("Settings", "הגדרות"), nav::back) {
        val u = store.config.ui
        Card { Toggle("עברית / Hebrew", u.hebrew) { store.set(store.config.copy(ui = u.copy(hebrew = it))) } }
        for ((i, s) in SettingRows.sections.withIndex()) Tile(t(s.first), s.second.take(3).map { t(it.name) }.joinToString(", ") + (if (s.second.size > 3) "…" else "")) { nav.go(To.Section(i)) }
        Tile(t("Tests", "בדיקות"), ltr("${store.config.tests.size}") + t(" tests. Change any of them, or add your own.", " בדיקות. שנה כל אחת, או הוסף משלך.")) { nav.go(To.Tests) }
        Tile(t("Car signals", "אותות הרכב"), t("Where each value sits in the car's frames.", "איפה כל ערך יושב בהודעות של הרכב.")) { nav.go(To.Signals) }
        Tile(t("All settings as text", "כל ההגדרות כטקסט"), t("Everything in one document: copy it, change it, paste it.", "הכול במסמך אחד: העתק, שנה, הדבק.")) { nav.go(To.Raw) }
        Other(if (sure) t("Press again: every setting goes back, the box's key stays", "לחץ שוב: כל ההגדרות חוזרות, מפתח הקופסה נשאר") else t("Back to the shipped settings", "חזרה להגדרות המקוריות"), Modifier.fillMaxWidth()) { if (sure) { store.set(Config(ui = u, box = store.config.box)); sure = false } else sure = true }
        Soft(Store.VERSION)
        Soft(t("Nothing leaves this phone unless you share an export. The app opens connections to the box only.", "שום דבר לא יוצא מהטלפון אלא אם תשתף ייצוא. האפליקציה מתחברת רק לקופסה."))
    }
}

/** One group of settings; each is written the moment it makes sense. */
@Composable fun SectionScreen(nav: Nav, index: Int) {
    val app = LocalApp.current; val store = app.store
    val (name, rows) = SettingRows.sections[index]
    Page(t(name), nav::back) {
        if (rows.any { it.path == "box.key" }) Card { val (m, s) = boxLine(app.box); Badge(m, s); Soft(t("The name and password are those of the box's own Wi-Fi. The pairing key stands in its portal under Settings, Phone link. All three stay on this phone and are in no export.", "השם והסיסמה הם של ה-Wi-Fi של הקופסה. מפתח הצימוד נמצא בפורטל שלה תחת Settings, Phone link. שלושתם נשארים בטלפון ואינם בשום ייצוא.")) }
        for (r in rows) SettingField(r)
        if (rows.any { it.path == "record.gps" }) { val ask = LocalAsk.current; if (store.config.record.gps) Other(t("Allow location", "אשר מיקום")) { ask(listOf(android.Manifest.permission.ACCESS_COARSE_LOCATION, android.Manifest.permission.ACCESS_FINE_LOCATION)) {} } }
        if (rows.any { it.path == "box.key" }) Other(t("Try the connection", "נסה את החיבור"), Modifier.fillMaxWidth()) { app.box.again(); app.box.join() }
    }
    if (rows.any { it.path == "box.key" }) androidx.compose.runtime.DisposableEffect(Unit) { app.box.watch(); onDispose { app.box.unwatch() } }
}
@Composable private fun SettingField(r: SettingRow) {
    val store = LocalApp.current.store
    val now = remember(store.config, r.path) { Config.at(store.config, r.path) } ?: return
    val shipped = remember(r.path) { Config.at(Config(), r.path) }
    val label = t(r.name) + if (r.unit.isEmpty()) "" else " (" + unit(r.unit) + ")"
    fun put(v: JsonElement) = try { store.set(r.path, v) } catch (_: Exception) {}
    fun show(e: JsonElement?) = when (e) { null -> ""; is JsonArray -> e.joinToString(", ") { it.jsonPrimitive.content }; else -> { val d = e.jsonPrimitive.doubleOrNull; if (!e.jsonPrimitive.isString && d != null) plain(d) else e.jsonPrimitive.contentOrNull ?: "" } }
    when (r.kind) {
        SettingRow.Kind.SWITCH -> Toggle(label, now.jsonPrimitive.booleanOrNull == true) { put(JsonPrimitive(it)) }
        SettingRow.Kind.CHOICE -> { Body(label); Choices { for ((k, n) in r.choices) Choice(t(n), now.jsonPrimitive.contentOrNull == k) { put(JsonPrimitive(k)) } } }
        else -> {
            var text by remember(r.path) { mutableStateOf(show(now)) }
            val number = r.kind == SettingRow.Kind.NUMBER || r.kind == SettingRow.Kind.WHOLE
            fun value(s: String): JsonElement? = when (r.kind) {
                SettingRow.Kind.NUMBER -> s.replace(',', '.').trim().toDoubleOrNull()?.takeIf { it in r.lo..r.hi }?.let { JsonPrimitive(it) }
                SettingRow.Kind.WHOLE -> s.trim().toLongOrNull()?.takeIf { it >= r.lo && it <= r.hi }?.let { JsonPrimitive(it) }
                SettingRow.Kind.NUMBERS -> s.split(',', ' ').filter { it.isNotBlank() }.map { it.toDoubleOrNull() }.takeIf { l -> l.isNotEmpty() && l.none { it == null } }?.let { l -> JsonArray(l.map { JsonPrimitive(it) }) }
                else -> JsonPrimitive(s.trim())
            }
            val bad = value(text) == null
            Field(label, text, secret = r.kind == SettingRow.Kind.SECRET, number = number, bad = bad, left = r.kind == SettingRow.Kind.NUMBERS || r.path.startsWith("box.")) { text = it; value(it)?.let(::put) }
            if (bad && number) Soft(t("From ", "מ-") + ltr(plain(r.lo)) + t(" to ", " עד ") + ltr(plain(r.hi)))
            if (now != shipped && r.kind != SettingRow.Kind.SECRET && !r.path.startsWith("box.")) Other(t("Shipped: ", "מקורי: ") + ltr(show(shipped))) { shipped?.let { put(it); text = show(it) } }
        }
    }
}
fun plain(d: Double) = if (d == Math.rint(d) && kotlin.math.abs(d) < 1e12) "%.0f".format(Locale.ROOT, d) else "$d"

/* ───── the tests ───── */
@Composable fun TestsScreen(nav: Nav) {
    val store = LocalApp.current.store
    Page(t("Tests", "בדיקות"), nav::back, bottom = { Main(t("Add a test of my own", "הוסף בדיקה משלי")) {
        val c = store.config; var n = 1; while (c.tests.any { it.id == "M$n" }) n++
        store.set(c.copy(tests = c.tests + TestDef("M$n", "extra", T2("My test $n", "הבדיקה שלי $n"), T2("", ""), listOf(Step(T2("Hold it so", "שמור על המצב"), 30.0, emptyList(), "hold", "hold")), own = true, analysis = "free")))
        nav.go(To.Test(c.tests.size))
    } }) { for ((k, n) in GROUPS) { Head(t(n)); for ((i, d) in store.config.tests.withIndex()) if (d.group == k) Tile(ltr(d.id) + "  " + t(d.name), clock(d.steps.sumOf { it.seconds } * d.repeat) + " · " + if (d.steps.size == 1) t("one step", "שלב אחד") else ltr("${d.steps.size}") + t(" steps", " שלבים")) { nav.go(To.Test(i)) } } }
}
val OPS = listOf("=", "!=", "<", "<=", ">", ">=", "in")
@Composable fun TestEditScreen(nav: Nav, index: Int) {
    val store = LocalApp.current.store
    val d = store.config.tests.getOrNull(index) ?: return Page(t("Test", "בדיקה"), nav::back) {}
    val he = LocalHe.current
    fun save(x: TestDef) = store.set(store.config.copy(tests = store.config.tests.mapIndexed { i, o -> if (i == index) x else o }))
    fun text(o: T2, s: String) = if (he) o.copy(he = s, en = o.en.ifBlank { s }) else o.copy(en = s, he = o.he.ifBlank { s })
    fun step(i: Int, s: Step) = save(d.copy(steps = d.steps.mapIndexed { k, o -> if (k == i) s else o }))
    val shipped = shake.core.TestList.all.firstOrNull { it.id == d.id }
    Page(ltr(d.id) + "  " + t(d.name), nav::back) {
        Typed(t("Name", "שם"), t(d.name), "name$index") { save(d.copy(name = text(d.name, it))) }
        Typed(t("How it is done", "איך עושים"), t(d.how), "how$index", 3) { save(d.copy(how = text(d.how, it))) }
        Choices { for ((k, n) in GROUPS) Choice(t(n), d.group == k) { save(d.copy(group = k)) } }
        NumberField(t("Times", "חזרות"), d.repeat.toDouble(), "rep$index", 1.0, 50.0) { save(d.copy(repeat = it.toInt())) }
        NumberField(t("Settle before counting, s", "התייצבות לפני הספירה, שנ'"), d.settle, "set$index", 0.0, 60.0) { save(d.copy(settle = it)) }
        Toggle(t("Record sound", "הקלט קול"), d.sound) { save(d.copy(sound = it)) }
        for ((i, s) in d.steps.withIndex()) Card {
            Text(t("Step ", "שלב ") + ltr("${i + 1}"), style = Type.head)
            Typed(t("Say", "לומר"), t(s.say), "say$index.$i") { step(i, s.copy(say = text(s.say, it))) }
            NumberField(t("Seconds", "שניות"), s.seconds, "sec$index.$i", 1.0, 3600.0) { step(i, s.copy(seconds = it)) }
            Choices { Choice(t("Count while it holds", "ספור כל עוד מתקיים"), s.kind == "hold") { step(i, s.copy(kind = "hold")) }; Choice(t("Count from the start on", "ספור מההתחלה"), s.kind == "event") { step(i, s.copy(kind = "event")) } }
            for ((k, c) in s.conds.withIndex()) CondEditor(c, "$index.$i.$k", { x -> step(i, s.copy(conds = s.conds.mapIndexed { q, o -> if (q == k) x else o })) }) { step(i, s.copy(conds = s.conds.filterIndexed { q, _ -> q != k })) }
            Other(t("Add a condition", "הוסף תנאי")) { step(i, s.copy(conds = s.conds + Cond("speed", "<", 0.1))) }
            if (d.steps.size > 1) Other(t("Remove this step", "הסר שלב זה")) { save(d.copy(steps = d.steps.filterIndexed { q, _ -> q != i })) }
        }
        Other(t("Add a step", "הוסף שלב"), Modifier.fillMaxWidth()) { save(d.copy(steps = d.steps + Step(T2("Hold it so", "שמור על המצב"), 30.0, emptyList(), "hold", "step${d.steps.size + 1}"))) }
        if (shipped != null && shipped != d) Other(t("Back to the shipped test", "חזרה לבדיקה המקורית"), Modifier.fillMaxWidth()) { save(shipped); nav.back() }
        if (shipped == null) Other(t("Delete this test", "מחק בדיקה זו"), Modifier.fillMaxWidth()) { nav.back(); store.set(store.config.copy(tests = store.config.tests.filterIndexed { i, _ -> i != index })) }
    }
}
@Composable private fun CondEditor(c: Cond, key: String, change: (Cond) -> Unit, remove: () -> Unit) {
    val car = LocalApp.current.store.config.car
    var open by remember(key) { mutableStateOf(false) }
    val names = car.signals.filter { it.live }.map { it.key to it.name } + car.ratios.map { it.key to it.name }
    Card(onClick = { open = !open }) {
        Body((names.firstOrNull { it.first == c.signal }?.second?.let { t(it) } ?: ltr(c.signal)) + "  " + when { c.op == "in" -> plain(c.value) + " – " + plain(c.hi); c.signal in listOf("lever", "lock", "brake", "ac") -> (if (c.op == "=") "" else c.op + " ") + words(car, c.signal, "", c.value); else -> "${c.op} ${plain(c.value)}" })
        if (!open) return@Card
        Choices { for ((k, n) in names) Choice(t(n), c.signal == k) { change(c.copy(signal = k, fix = null)) } }
        Choices { for (o in OPS) Choice(if (o == "in") t("between", "בין") else ltr(o), c.op == o) { change(c.copy(op = o, hi = if (o == "in" && c.hi < c.value) c.value else c.hi)) } }
        NumberField(t("Value", "ערך"), c.value, "v$key", -1e6, 1e6) { change(c.copy(value = it)) }
        if (c.op == "in") NumberField(t("Up to", "עד"), c.hi, "h$key", -1e6, 1e6) { change(c.copy(hi = it)) }
        Other(t("Remove", "הסר"), onClick = remove)
    }
}
@Composable fun Typed(label: String, value: String, key: String, lines: Int = 1, change: (String) -> Unit) { var s by remember(key) { mutableStateOf(value) }; Field(label, s, lines = lines) { s = it; change(it) } }
@Composable fun NumberField(label: String, value: Double, key: String, lo: Double, hi: Double, change: (Double) -> Unit) { var s by remember(key) { mutableStateOf(plain(value)) }; val v = s.replace(',', '.').trim().toDoubleOrNull()?.takeIf { it in lo..hi }; Field(label, s, number = true, bad = v == null) { x -> s = x; x.replace(',', '.').trim().toDoubleOrNull()?.takeIf { it in lo..hi }?.let(change) } }

/* ───── the car's signals ───── */
@Composable fun SignalsScreen(nav: Nav) {
    val store = LocalApp.current.store
    Page(t("Car signals", "אותות הרכב"), nav::back, scroll = false, bottom = { Main(t("Add a signal", "הוסף אות")) { val c = store.config.car; store.set(store.config.copy(car = c.copy(signals = c.signals + SignalDef("signal${c.signals.size + 1}", T2("Signal ${c.signals.size + 1}", "אות ${c.signals.size + 1}"), 0x100, 0, 8)))); nav.go(To.Signal(c.signals.size)) } }) {
        LazyColumn(Modifier.fillMaxSize(), verticalArrangement = Arrangement.spacedBy(10.dp)) { itemsIndexed(store.config.car.signals) { i, s -> Tile(t(s.name), ltr("0x%03X  bit %d, %d bits  × %s".format(Locale.ROOT, s.id, s.start, s.bits, plain(s.scale)) + if (s.offset != 0.0) " %+.4g".format(Locale.ROOT, s.offset) else "")) { nav.go(To.Signal(i)) } } }
    }
}
@Composable fun SignalEditScreen(nav: Nav, index: Int) {
    val store = LocalApp.current.store; val car = store.config.car
    val s = car.signals.getOrNull(index) ?: return Page(t("Signal", "אות"), nav::back) {}
    val he = LocalHe.current
    fun save(x: SignalDef) { if (x.start + (if (x.bigEndian) 0 else x.bits) <= 64 && x.lastByte < 8) store.set(store.config.copy(car = car.copy(signals = car.signals.mapIndexed { i, o -> if (i == index) x else o }))) }
    val shipped = shake.core.Defaults.signals.firstOrNull { it.key == s.key }
    Page(t(s.name), nav::back) {
        Typed(t("Name", "שם"), t(s.name), "sn$index") { save(s.copy(name = if (he) s.name.copy(he = it) else s.name.copy(en = it))) }
        Soft(t("Used in the app as ", "באפליקציה: ") + ltr(s.key))
        var id by remember(index) { mutableStateOf("%03X".format(s.id)) }; val ok = id.trim().removePrefix("0x").toIntOrNull(16)?.takeIf { it in 0..0x1FFFFFFF }
        Field(t("Identifier, hexadecimal", "מזהה, הקסדצימלי"), id, bad = ok == null, left = true) { x -> id = x; x.trim().removePrefix("0x").toIntOrNull(16)?.takeIf { it in 0..0x1FFFFFFF }?.let { save(s.copy(id = it)) } }
        NumberField(t("First bit", "ביט ראשון"), s.start.toDouble(), "st$index", 0.0, 63.0) { save(s.copy(start = it.toInt())) }
        NumberField(t("Bits", "ביטים"), s.bits.toDouble(), "bi$index", 1.0, 32.0) { save(s.copy(bits = it.toInt())) }
        NumberField(t("Times", "כפול"), s.scale, "sc$index", -1e6, 1e6) { save(s.copy(scale = it)) }
        NumberField(t("Plus", "ועוד"), s.offset, "of$index", -1e6, 1e6) { save(s.copy(offset = it)) }
        Toggle(t("Can be negative", "יכול להיות שלילי"), s.signed) { save(s.copy(signed = it)) }
        Toggle(t("High byte first", "בית גבוה ראשון"), s.bigEndian) { save(s.copy(bigEndian = it)) }
        Toggle(t("Show while recording", "הצג בזמן הקלטה"), s.live) { save(s.copy(live = it)) }
        if (shipped != null && shipped != s) Other(t("Back to the shipped one", "חזרה למקורי"), Modifier.fillMaxWidth()) { save(shipped); nav.back() }
        if (shipped == null) Other(t("Delete", "מחק"), Modifier.fillMaxWidth()) { nav.back(); store.set(store.config.copy(car = car.copy(signals = car.signals.filterIndexed { i, _ -> i != index }))) }
    }
}

/* ───── all of it as text ───── */
@Composable fun RawScreen(nav: Nav) {
    val store = LocalApp.current.store
    // The box's keys are left out of the text, and kept when it comes back.
    var text by remember { mutableStateOf(Config.text(store.config.withoutSecrets())) }
    var said by remember { mutableStateOf<T2?>(null) }
    val l = LocalLook.current
    Page(t("All settings as text", "כל ההגדרות כטקסט"), nav::back, bottom = {
        said?.let { Body(t(it)) }
        Main(t("Use this", "השתמש בזה")) { said = try { val c = Config.parse(text); val b = store.config.box; store.set(c.copy(box = c.box.copy(ssid = c.box.ssid.ifEmpty { b.ssid }, password = c.box.password.ifEmpty { b.password }, key = c.box.key.ifEmpty { b.key }))); T2("Taken.", "נקלט.") } catch (e: Exception) { T2("Not taken: ${e.message?.take(160)}", "לא נקלט: ${e.message?.take(160)}") } }
    }) {
        Soft(t("Long press to select, copy or paste. What does not read changes nothing. The box's keys are not shown.", "לחיצה ארוכה לבחירה, העתקה או הדבקה. מה שלא נקרא לא משנה דבר. מפתחות הקופסה אינם מוצגים."))
        androidx.compose.runtime.CompositionLocalProvider(androidx.compose.ui.platform.LocalLayoutDirection provides androidx.compose.ui.unit.LayoutDirection.Ltr) {
            BasicTextField(text, { text = it; said = null }, Modifier.fillMaxWidth(), textStyle = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 16.sp, color = l.ink, textDirection = TextDirection.Ltr), cursorBrush = SolidColor(l.accent))
        }
    }
}
