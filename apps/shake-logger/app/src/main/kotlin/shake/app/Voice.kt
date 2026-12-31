package shake.app

import android.content.Context
import android.media.AudioAttributes
import android.os.Bundle
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import shake.core.T2
import java.util.Locale

/** Speaks first and is then silent: the speaker shakes the phone. */
class Voice(context: Context, private val hebrew: Boolean, private val on: Boolean) {
    @Volatile private var ready = false
    @Volatile private var open = 0
    @Volatile private var saidAt = 0L
    private var number = 0
    private var early: T2? = null
    /** Null until it is known; then whether the phone has a voice for the language. */
    @Volatile var hasLanguage: Boolean? = null; private set
    /** Speaking, or about to. A voice that never reports its end is not waited for longer than 15 s. */
    val speaking get() = open > 0 && System.nanoTime() - saidAt < 15_000_000_000

    private val tts: TextToSpeech? = if (!on) null else TextToSpeech(context.applicationContext) { status -> if (status == TextToSpeech.SUCCESS) begin() else hasLanguage = false }
    private fun begin() {
        val t = tts ?: return
        val want = if (hebrew) Locale.forLanguageTag("he-IL") else Locale.US
        val ok = try { t.setLanguage(want) >= TextToSpeech.LANG_AVAILABLE } catch (_: Exception) { false }
        hasLanguage = ok
        t.setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ASSISTANCE_NAVIGATION_GUIDANCE).setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build())
        t.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
            override fun onStart(id: String?) {}
            override fun onDone(id: String?) = end()
            @Deprecated("Deprecated in Java") override fun onError(id: String?) = end()
            override fun onError(id: String?, code: Int) = end()
            override fun onStop(id: String?, interrupted: Boolean) = end()
        })
        ready = ok
        early?.let { early = null; say(it) }
    }
    private fun end() { open = maxOf(0, open - 1) }
    @Synchronized fun say(text: T2) {
        if (!on) return
        if (!ready) { if (hasLanguage == null) early = text; return }
        open = 1; saidAt = System.nanoTime()
        if (tts?.speak(text[hebrew], TextToSpeech.QUEUE_FLUSH, Bundle(), "p${number++}") != TextToSpeech.SUCCESS) open = 0
    }
    fun close() { try { tts?.stop(); tts?.shutdown() } catch (_: Exception) {} }
}
