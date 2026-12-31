package shake.app

import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode

/** The app itself, started as a tap on its icon starts it, on the oldest Android it says it runs on and on the newest there is here. */
@RunWith(RobolectricTestRunner::class)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class StartTest {
    @get:Rule val rule = createAndroidComposeRule<MainActivity>()
    private fun opens() { rule.waitForIdle(); rule.onNodeWithText("Start a guided session").assertExists(); rule.activityRule.scenario.recreate(); rule.waitForIdle(); rule.onNodeWithText("Start a guided session").assertExists() }

    @Test @Config(sdk = [29]) fun android10() = opens()
    @Test @Config(sdk = [33]) fun android13() = opens()
    @Test @Config(sdk = [36]) fun android16() = opens()
}

/** The page that says why the app stopped comes up by itself, with nothing of the app's behind it. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [29, 36])
class TroubleTest {
    @Test fun says() {
        val c = org.robolectric.RuntimeEnvironment.getApplication()
        val text = TroubleActivity.text(IllegalStateException("no such sensor"), "main")
        for (word in listOf("Shake Logger", "Android", "main", "no such sensor", "StartTest.kt")) kotlin.test.assertTrue(word in text, word)
        val a = org.robolectric.Robolectric.buildActivity(TroubleActivity::class.java, android.content.Intent(c, TroubleActivity::class.java).putExtra("text", text)).setup().get()
        val seen = StringBuilder()
        fun walk(v: android.view.View) { if (v is android.widget.TextView) seen.append(v.text).append('\n'); if (v is android.view.ViewGroup) for (i in 0 until v.childCount) walk(v.getChildAt(i)) }
        walk(a.window.decorView)
        kotlin.test.assertTrue("no such sensor" in seen && "Share" in seen && "Open the app again" in seen, seen.toString())
    }
}
