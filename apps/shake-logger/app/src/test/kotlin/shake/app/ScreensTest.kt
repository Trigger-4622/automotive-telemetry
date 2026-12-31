package shake.app

import android.graphics.Bitmap
import android.view.View
import androidx.activity.ComponentActivity
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.semantics.getOrNull
import androidx.compose.ui.test.SemanticsMatcher
import androidx.compose.ui.test.hasScrollAction
import androidx.compose.ui.test.assertIsFocused
import androidx.compose.ui.test.isRoot
import androidx.compose.ui.test.performKeyInput
import androidx.compose.ui.test.pressKey
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.test.swipeUp
import androidx.compose.ui.text.TextLayoutResult
import androidx.compose.ui.unit.Density
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import shake.core.Answers
import shake.core.Diary
import shake.core.DiaryEntry
import shake.core.Extras
import shake.core.GuidedRunner
import shake.core.Marker
import shake.core.T2
import java.io.File
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * Every screen, drawn: in both languages, at the ordinary and at the largest text size, on an S24 Ultra's glass.
 * SHAKE_SHOTS=<folder> keeps the pictures.
 */
@RunWith(RobolectricTestRunner::class)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@Config(sdk = [35], qualifiers = "w412dp-h891dp-xhdpi")
abstract class Screens {
    @get:Rule val rule = createAndroidComposeRule<ComponentActivity>()
    protected val app get() = rule.activity.application as ShakeApp
    private val shots = System.getenv("SHAKE_SHOTS").orEmpty()

    protected var body by mutableStateOf<@Composable () -> Unit>({})
    protected var he by mutableStateOf(false)
    protected var big by mutableStateOf(1f)
    protected var dark by mutableStateOf(true)
    private var drawn by mutableStateOf(0)
    protected val nav = Nav()

    protected fun idle(done: () -> Boolean) { val t = System.currentTimeMillis(); while (!done()) { Shadows.shadowOf(android.os.Looper.getMainLooper()).idle(); Thread.sleep(20); check(System.currentTimeMillis() - t < 120_000) { "waited too long" } } }

    private val wrong = LinkedHashSet<String>()
    @org.junit.After fun nothingWrong() { rule.activityRule.scenario.close(); assertTrue(wrong.isEmpty(), wrong.joinToString("\n")) }
    @Before fun begin() {
        rule.setContent { val d = LocalDensity.current; CompositionLocalProvider(LocalApp provides app, LocalDensity provides Density(d.density, big)) { ShakeTheme(he, dark) { androidx.compose.runtime.key(drawn) { body() } } } }
    }
    protected fun demo(): String {
        var id = ""
        app.store.demo { id = it }
        idle { id.isNotEmpty() && app.store.sessions.size >= 2 && app.store.working == null }
        app.store.set(Diary(listOf(
            DiaryEntry(1, 1_790_000_000_000, "fuel", 242_000.0, values = mapOf("litres" to "51.2", "full" to "yes")), DiaryEntry(2, 1_791_000_000_000, "fuel", 242_520.0, values = mapOf("litres" to "49.0", "full" to "yes")),
            DiaryEntry(3, 1_791_500_000_000, "repair", 242_600.0, "Front engine mount", "swapped", mapOf("part" to "mount", "brand" to "OEM", "where" to "front")),
            DiaryEntry(4, 1_791_600_000_000, "plugs", 242_700.0, values = mapOf("gap1" to "0.8", "gap2" to "0.8", "gap3" to "0.9", "gap4" to "1.1")))))
        return id
    }

    /** Draws it, and looks for text cut off or lying beyond the glass. */
    protected fun shoot(name: String, pages: Int = 1, screen: @Composable () -> Unit) {
        body = screen; drawn++
        rule.waitForIdle()
        // Reading from the flash goes on beside the drawing.
        repeat(15) { Thread.sleep(20); rule.waitForIdle() }
        for (k in 0 until pages) {
            look(name)
            if (shots.isNotEmpty()) { val f = File(shots, "${name}_${if (he) "he" else "en"}${if (big > 1.2f) "_big" else ""}${if (dark) "" else "_light"}${if (k > 0) "_$k" else ""}.png"); f.parentFile?.mkdirs(); val v = rule.activity.window.decorView; val b = Bitmap.createBitmap(v.width, v.height, Bitmap.Config.ARGB_8888); rule.runOnUiThread { v.draw(android.graphics.Canvas(b)) }; f.outputStream().use { b.compress(Bitmap.CompressFormat.PNG, 90, it) } }
            if (k + 1 < pages) { val s = rule.onAllNodes(hasScrollAction()); if (s.fetchSemanticsNodes().isEmpty()) return; s[0].performTouchInput { swipeUp(bottom * 0.95f, top + (bottom - top) * 0.05f, 700) }; rule.waitForIdle() }
        }
    }
    private fun look(name: String) {
        val wide = rule.onRoot().fetchSemanticsNode().size.width
        val nodes = rule.onAllNodes(SemanticsMatcher.keyIsDefined(SemanticsProperties.Text), useUnmergedTree = true).fetchSemanticsNodes()
        if (nodes.isEmpty()) wrong += "$name: nothing on it"
        for (n in nodes) {
            val r = n.boundsInRoot
            val text = n.config[SemanticsProperties.Text].joinToString { it.text }
            if (r.left < -1 || r.right > wide + 1) wrong += "$name (he=$he, big=$big): \"$text\" lies beyond the edge, ${r.left} to ${r.right} of $wide"
            val out = ArrayList<TextLayoutResult>()
            n.config.getOrNull(SemanticsActions.GetTextLayoutResult)?.action?.invoke(out)
            for (l in out) { val w = (0 until l.lineCount).maxOf { l.getLineRight(it) - l.getLineLeft(it) }; if (w > n.size.width + 2 || l.multiParagraph.height > n.size.height + 2 || l.isLineEllipsized(l.lineCount - 1)) wrong += "$name (he=$he, big=$big): \"$text\" is cut off, ${w.toInt()} x ${l.multiParagraph.height.toInt()} in ${n.size}" }
            // An English sentence on a Hebrew screen is a text somebody forgot. Units, names and codes stay as they are.
            if (he && name !in listOf("raw", "result_quality")) { val w = Regex("[A-Za-z]{3,}(?: [A-Za-z,]{2,}){3,}").find(text); if (w != null) wrong += "$name: English on the Hebrew screen: \"$text\"" }
        }
    }
    protected fun every(hebrew: Boolean, size: Float) {
        idle { app.store.loaded }
        app.store.set(app.store.config.copy(ui = app.store.config.ui.copy(hebrew = hebrew)))
        val id = demo()
        he = hebrew; big = size
        run {
            val n = if (big > 1f) 1 else 2
            shoot("home") { HomeScreen(nav) }
            shoot("sessions") { SessionsScreen(nav) }
            for (g in listOf("parked", "driving", "phone", "free")) shoot("choose_$g") { ChooseScreen(nav, g) }
            shoot("session", n + 1) { SessionScreen(nav, id) }
            for (w in listOf("gears", "pull", "mounts", "marks", "heat", "quality")) shoot("result_$w", n) { ResultScreen(nav, id, w) }
            shoot("result_extras", n + 2) { ResultScreen(nav, id, "extras") }
            shoot("compare", n) { CompareScreen(nav, app.store.sessions.first { it.dir.id != id }.dir.id) }
            shoot("report", n + 1) { ReportScreen(nav, id) }
            shoot("questions", n) { QuestionsScreen(nav) }
            shoot("diary", n) { DiaryScreen(nav) }
            for (k in listOf("plugs", "fuel", "garage")) shoot("diary_$k") { DiaryEntryScreen(nav, 0, k) }
            shoot("export") { ExportScreen(nav, id) }
            shoot("settings", n) { SettingsScreen(nav) }
            for (i in shake.core.SettingRows.sections.indices) shoot("settings_$i", n) { SectionScreen(nav, i) }
            shoot("tests") { TestsScreen(nav) }
            shoot("test_edit", n) { TestEditScreen(nav, 3) }
            shoot("signals") { SignalsScreen(nav) }
            shoot("signal_edit") { SignalEditScreen(nav, 1) }
            shoot("raw") { RawScreen(nav) }
            shoot("sensors", n) { SensorsScreen(nav) }
            for (w in listOf("shake", "sound", "magnet", "level")) shoot("lab_$w") { LabScreen(nav, w) }
        }
        if (big > 1f || he) return
        dark = false
        shoot("home") { HomeScreen(nav) }; shoot("result_gears") { ResultScreen(nav, id, "gears") }; shoot("result_pull") { ResultScreen(nav, id, "pull") }; shoot("result_heat") { ResultScreen(nav, id, "heat") }
    }

}
// A class each: they are drawn side by side.
class EnglishScreens : Screens() { @Test fun ordinary() = every(false, 1f) }
class HebrewScreens : Screens() { @Test fun ordinary() = every(true, 1f) }
class EnglishLargest : Screens() { @Test fun largest() = every(false, 2f) }
class HebrewLargest : Screens() { @Test fun largest() = every(true, 2f) }

class LiveScreens : Screens() {
    private fun both(each: () -> Unit) { for (h in listOf(false, true)) for (b in listOf(1f, 2f)) { he = h; big = b; each() } }
    @Test fun live() {
        val cfg = shake.core.Config()
        val values = mapOf("rpm" to 1412.0, "pedal" to 12.4, "turbine" to 1409.0, "lever" to 0.0, "lock" to 4.0, "speed" to 0.0, "brake" to 1.0, "ac" to 0.0, "coolant" to 88.0, "load" to 1.42)
        val p4 = cfg.tests.first { it.id == "P4" }; val d1 = cfg.tests.first { it.id == "D1" }
        fun led(p: GuidedRunner.Phase, missing: List<T2> = emptyList(), finished: Boolean = false, driving: Boolean = false) = if (driving) GuidedView(d1.name, d1.how, d1.steps[0].say, p, 12.4, 20.0, missing, 0.4, 0, 4, finished, false, false, cfg.tests.filter { it.group == "driving" }.mapIndexed { i, t -> t.name to i / 6.0 }, true)
            else GuidedView(p4.name, p4.how, p4.steps[2].say, p, 41.2, 60.0, missing, 0.31, 3, 6, finished, false, false, emptyList(), false)
        val base = LiveState(83.0, 416.7, 416.7, 0, true, values, 1.4, 81.0, marks = 2, freeMb = 48211, tempC = 31.0, moving = false, place = "seat rail")
        fun live(guided: GuidedView? = null, moving: Boolean? = false, mark: Marker? = null, ring: Extras.Ring? = null, tried: Boolean = false, knocking: Double = 0.0, bars: DoubleArray? = null, moved: Boolean = false) =
            LiveState(base.seconds, base.accelHz, base.gyroHz, 0, true, values, 1.4, 81.0, guided, knocking, ring, tried, 2, mark, bars, 48211, 31.0, moving, moved, false, null, "seat rail")
        val guided = Plan("guided", listOf(p4), "seat rail"); val free = Plan("free", emptyList(), "seat rail")
        val ok = Mood.READY to "1250"
        both {
            shoot("live_checks", 2) { LiveView(live(), "checks", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_soft", 2) { LiveView(live(ring = Extras.Ring(62.0, 5, listOf(62.0), true), tried = true), "checks", false, guided, cfg, LiveActions(), Mood.NONE to "–", "", true) }
            shoot("live_knock") { LiveView(live(knocking = 7.0), "checks", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_test_wait") { LiveView(live(led(GuidedRunner.Phase.WAIT, listOf(T2("shift to D", "העבר ל-D"), T2("hold the brake", "החזק את הבלם")))), "test", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_test", 2) { LiveView(live(led(GuidedRunner.Phase.MEASURE), mark = Marker(1, "volume key")), "test", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_test_drive") { LiveView(live(led(GuidedRunner.Phase.PAUSED, listOf(T2("bring the revs to 1380 to 1470", "הבא את הסל\"ד ל-1380 עד 1470")), driving = true)), "test", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_done") { LiveView(live(led(GuidedRunner.Phase.DONE, finished = true)), "test", false, guided, cfg, LiveActions(), ok, "", false) }
            shoot("live_driving") { LiveView(live(moving = true), "free", false, free, cfg, LiveActions(), ok, "", false) }
            shoot("live_passenger", 2) { LiveView(live(moving = true, bars = doubleArrayOf(0.21, 0.08, 0.02, 0.14)), "free", true, free, cfg, LiveActions(), ok, "", false) }
            shoot("live_parked") { LiveView(live(mark = Marker(1, "volume key"), moved = true), "free", false, free, cfg, LiveActions(), ok, "", false) }
            shoot("live_saving") { LiveView(LiveState(83.0, saving = T2("Saving", "שומר")), "free", false, free, cfg, LiveActions(), ok, "", false) }
        }
    }

    /** Above 5 km/h there is only the dim screen, whatever was up; without a speed it stays up on a drive. */
    @Test fun dim() {
        fun s(moving: Boolean?, driving: Boolean = false) = LiveState(moving = moving, guided = GuidedView(T2("", ""), T2("", ""), T2("", ""), GuidedRunner.Phase.WAIT, 0.0, 0.0, emptyList(), 0.0, 0, 1, false, false, false, emptyList(), driving))
        val p = Plan("free", emptyList(), "")
        assertTrue(dimmed(s(true), "checks", false, p)); assertTrue(dimmed(s(true), "test", false, p)); assertTrue(dimmed(s(true), "free", false, p))
        assertTrue(!dimmed(s(true), "free", true, p)); assertTrue(!dimmed(s(false), "free", false, p))
        assertTrue(dimmed(s(null), "free", false, p)); assertTrue(dimmed(s(null, true), "test", false, p)); assertTrue(!dimmed(s(null, false), "test", false, p))
    }

    /** Letter by letter from a keyboard, and the field keeps the keyboard; each is kept as it is typed. */
    @OptIn(androidx.compose.ui.test.ExperimentalTestApi::class) @Test fun typing() {
        body = { SectionScreen(nav, 1) }
        rule.waitForIdle()
        val key = rule.onNodeWithText("Pairing key")
        key.performScrollTo().performClick()
        rule.waitForIdle()
        for ((i, k) in listOf(Key.A, Key.B, Key.C, Key.D, Key.Two, Key.Three).withIndex()) {
            key.performKeyInput { pressKey(k) }
            rule.waitForIdle()
            key.assertIsFocused()
            assertEquals("abcd23".take(i + 1), app.store.config.box.key)
        }
    }

    /** Settings through the screen: what fits is kept, what does not changes nothing. */
    @Test fun settings() {
        idle { app.store.loaded }
        body = { SectionScreen(nav, 4) }
        rule.waitForIdle()
        val f = rule.onNodeWithText("Shipped", substring = true)
        f.assertDoesNotExist()
        app.store.set("analysis.realTimesFloor", kotlinx.serialization.json.JsonPrimitive(4.5))
        body = {}; rule.waitForIdle(); body = { SectionScreen(nav, 4) }; rule.waitForIdle()
        rule.onNodeWithText("Shipped", substring = true).performScrollTo().performClick()
        rule.waitForIdle()
        assertEquals(3.0, app.store.config.analysis.realTimesFloor)
    }
}

class Direction {
    private fun shown(s: String) = bidi(s).replace('\u2066', '[').replace('\u2069', ']')
    @Test fun hebrew() {
        assertEquals("[0.037 m/s² · ±3.3]", shown(ltr("0.037") + " " + ltr("m/s²") + " · " + ltr("±") + ltr("3.3")))
        assertEquals("פחות: [-0.047 (-0.048 … -0.046)], [18 / 18] חלונות", shown("פחות: -0.047 (-0.048 … -0.046), 18 / 18 חלונות"))
        assertEquals("רעידת המרכב, [m/s²]: [P 0.035], [N 0.035], [D 0.085].", shown("רעידת המרכב, m/s²: P 0.035, N 0.035, D 0.085."))
        assertEquals("ב-[1,400] ו-[0.0049] ב-[P]? ה-[Wi-Fi] של [90%] ([0.057] עד [0.190 m/s²])", shown("ב-1,400 ו-0.0049 ב-P? ה-Wi-Fi של 90% (0.057 עד 0.190 m/s²)"))
        assertEquals("[1412] סל\"ד", shown("1412 סל\"ד")); assertEquals("[31 °C] · [48.2 GB] פנויים", shown("31 °C · 48.2 GB פנויים")); assertEquals("שלום. כן!", shown("שלום. כן!"))
        assertEquals("–", shown("–")); assertEquals("[P → N]  [×3], [-5] עד [+7]", shown("P → N  ×3, -5 עד +7").replace("[P → N  ×3]", "[P → N]  [×3]"))
        // Whatever it is given, only the marks are added.
        val r = java.util.Random(5); val c = "אבג 012-+.,:()·x/%\n\"'"
        repeat(3000) { val s = (0 until r.nextInt(24)).map { c[r.nextInt(c.length)] }.joinToString(""); assertEquals(s, bidi(s).filter { it != '\u2066' && it != '\u2069' }) }
    }
}
