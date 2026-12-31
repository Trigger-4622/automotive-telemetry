@file:Suppress("DEPRECATION")

package shake.app

import android.app.Activity
import android.app.Application
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Process
import android.view.WindowInsets
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.system.exitProcess

/**
 * What went wrong, when the app stops by itself: on a page of its own, in a process of its own and with nothing of
 * the app's in it, so that it also comes up when the app cannot start at all. It is sent nowhere unless shared by hand.
 */
class TroubleActivity : Activity() {
    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        val text = intent.getStringExtra(TEXT) ?: "?"
        val pad = (20 * resources.displayMetrics.density).toInt()
        val column = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        fun line(s: String, size: Float) = column.addView(TextView(this).apply { this.text = s; textSize = size; setTextIsSelectable(true); setPadding(0, 0, 0, pad / 2) })
        fun button(s: String, then: () -> Unit) = column.addView(Button(this).apply { this.text = s; isAllCaps = false; setOnClickListener { then() } })
        line("Shake Logger stopped · האפליקציה נעצרה", 20f)
        line("What was recorded is kept. Send this text to find out why.\nמה שהוקלט נשמר. שלח את הטקסט הזה כדי לברר למה.", 15f)
        button("Share · שתף") { startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, text), null)) }
        button("Open the app again · פתח שוב") { startActivity(Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)); finish() }
        line(text, 12f)
        val page = ScrollView(this).apply { addView(column) }
        page.setOnApplyWindowInsetsListener { v, i ->
            val (top, bottom) = if (Build.VERSION.SDK_INT >= 30) i.getInsets(WindowInsets.Type.systemBars()).let { it.top to it.bottom } else i.systemWindowInsetTop to i.systemWindowInsetBottom
            v.setPadding(pad, pad + top, pad, pad + bottom); i
        }
        setContentView(page)
    }

    companion object {
        private const val TEXT = "text"
        private const val PROCESS = ":trouble"
        /** Whether this is the page's own process, where nothing of the app is to be started. */
        fun here(): Boolean = Application.getProcessName().endsWith(PROCESS)

        fun text(e: Throwable, thread: String) = "${Store.VERSION}, ${Store.PHONE}, Android ${Build.VERSION.RELEASE} (${Build.VERSION.SDK_INT}), $thread\n\n" + e.stackTraceToString().take(12_000)

        /** From here on, whatever stops the app says so. */
        fun watch(c: Context) {
            val before = Thread.getDefaultUncaughtExceptionHandler()
            Thread.setDefaultUncaughtExceptionHandler { t, e ->
                try { c.startActivity(Intent(c, TroubleActivity::class.java).putExtra(TEXT, text(e, t.name)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)) }
                catch (_: Throwable) { before?.uncaughtException(t, e) }
                Process.killProcess(Process.myPid()); exitProcess(10)
            }
        }
    }
}
