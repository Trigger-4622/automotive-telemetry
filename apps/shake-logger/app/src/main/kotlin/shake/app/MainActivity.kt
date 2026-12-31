package shake.app

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.view.KeyEvent
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.toArgb

/** The screens, by name. */
sealed interface To {
    data object Home : To
    data object Sessions : To
    data class Choose(val group: String) : To
    data class Session(val id: String) : To
    data class Result(val id: String, val what: String) : To
    data class Report(val id: String) : To
    data class Compare(val id: String) : To
    data class Export(val id: String) : To
    data object Questions : To
    data object Diary : To
    data class DiaryEntry(val id: Long, val kind: String) : To
    data object Settings : To
    data class Section(val index: Int) : To
    data object Tests : To
    data class Test(val index: Int) : To
    data object Signals : To
    data class Signal(val index: Int) : To
    data object Raw : To
    data object Sensors : To
    data class Lab(val what: String) : To
}

/** Where the driver is in the app, and how to go elsewhere. Kept by the app: a turned phone changes nothing. */
class Nav {
    val stack = mutableStateListOf<To>(To.Home)
    fun go(t: To) { if (stack.last() != t) stack.add(t) }
    fun back() { if (stack.size > 1) stack.removeAt(stack.size - 1) }
    fun home(then: To? = null) { stack.clear(); stack.add(To.Home); if (then != null) stack.add(then) }
}
val LocalApp = staticCompositionLocalOf<ShakeApp> { error("no app") }
val LocalAsk = staticCompositionLocalOf<(List<String>, () -> Unit) -> Unit> { { _, then -> then() } }

class MainActivity : ComponentActivity() {
    private val app get() = application as ShakeApp
    private var then: (() -> Unit)? = null
    private val asking = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { then?.invoke(); then = null }

    /** Asks for what is not given yet. Whatever the answer, the app goes on with what it has. */
    private fun ask(names: List<String>, next: () -> Unit) {
        val need = names.filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        if (need.isEmpty()) next() else { then = next; asking.launch(need.toTypedArray()) }
    }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        enableEdgeToEdge(SystemBarStyle.dark(DARK.ground.toArgb()), SystemBarStyle.dark(DARK.ground.toArgb()))
        app.finished = { id -> app.nav.home(To.Session(id)); app.store.analyse(id) }
        setContent {
            val ui = app.store.config.ui
            DisposableEffect(ui.dark) { val s = if (ui.dark) SystemBarStyle.dark(DARK.ground.toArgb()) else SystemBarStyle.light(LIGHT.ground.toArgb(), LIGHT.ground.toArgb()); enableEdgeToEdge(s, s); onDispose {} }
            CompositionLocalProvider(LocalApp provides app, LocalAsk provides ::ask) { ShakeTheme(ui.hebrew, ui.dark, ui.textScale) { Root(app) } }
            val r = app.recording
            // The driver looks at a led test from a distance; a free recording may go dark.
            LaunchedEffect(r, r?.stage) { if (r != null && (r.stage != "free" || r.passenger)) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
        }
    }
    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        val r = app.recording
        if (r != null && app.store.config.ui.volumeKeyMarks && (e.keyCode == KeyEvent.KEYCODE_VOLUME_DOWN || e.keyCode == KeyEvent.KEYCODE_VOLUME_UP)) { if (e.action == KeyEvent.ACTION_DOWN && e.repeatCount == 0) r.press("volume key"); return true }
        return super.dispatchKeyEvent(e)
    }
    override fun onNewIntent(i: Intent) { super.onNewIntent(i); setIntent(i) }
    override fun onStart() { super.onStart(); app.store.refresh() }

    companion object {
        /** What a recording wants to be allowed: the phone asks the first time only. */
        fun wanted(c: shake.core.Config) = buildList {
            if (c.record.sound != "off") add(Manifest.permission.RECORD_AUDIO)
            if (Build.VERSION.SDK_INT >= 33) add(Manifest.permission.POST_NOTIFICATIONS)
            if (c.record.gps) { add(Manifest.permission.ACCESS_COARSE_LOCATION); add(Manifest.permission.ACCESS_FINE_LOCATION) }
        }
    }
}

/** What is on the screen now. A recording takes all of it until it is stopped. */
@Composable fun Root(app: ShakeApp) {
    val nav = app.nav
    val r = app.recording
    if (r != null) { BackHandler {}; return LiveRoot(r) }
    BackHandler(nav.stack.size > 1) { nav.back() }
    Show(nav.stack.last(), nav)
}
@Composable fun Show(at: To, nav: Nav) = when (at) {
    To.Home -> HomeScreen(nav)
    To.Sessions -> SessionsScreen(nav)
    is To.Choose -> ChooseScreen(nav, at.group)
    is To.Session -> SessionScreen(nav, at.id)
    is To.Result -> ResultScreen(nav, at.id, at.what)
    is To.Report -> ReportScreen(nav, at.id)
    is To.Compare -> CompareScreen(nav, at.id)
    is To.Export -> ExportScreen(nav, at.id)
    To.Questions -> QuestionsScreen(nav)
    To.Diary -> DiaryScreen(nav)
    is To.DiaryEntry -> DiaryEntryScreen(nav, at.id, at.kind)
    To.Settings -> SettingsScreen(nav)
    is To.Section -> SectionScreen(nav, at.index)
    To.Tests -> TestsScreen(nav)
    is To.Test -> TestEditScreen(nav, at.index)
    To.Signals -> SignalsScreen(nav)
    is To.Signal -> SignalEditScreen(nav, at.index)
    To.Raw -> RawScreen(nav)
    To.Sensors -> SensorsScreen(nav)
    is To.Lab -> LabScreen(nav, at.what)
}
