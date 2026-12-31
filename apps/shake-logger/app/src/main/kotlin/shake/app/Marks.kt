package shake.app

import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.VolumeProvider
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.view.KeyEvent

/** "I felt it" without looking: the volume keys, also with the screen off, and a headset's or the steering wheel's button. */
class Marks(context: Context, volume: Boolean, media: Boolean, private val mark: (String) -> Unit) {
    private var last = 0L
    /** One press is one mark, however many events the phone makes of it, also of one held down. */
    fun press(source: String) { val now = System.nanoTime(); val new = now - last > 250_000_000; last = now; if (new) mark(source) }

    private val session: MediaSession? = if (!volume && !media) null else MediaSession(context, "shake").apply {
        if (volume) setPlaybackToRemote(object : VolumeProvider(VOLUME_CONTROL_RELATIVE, 10, 5) { override fun onAdjustVolume(direction: Int) { if (direction != 0) press("volume key") } })
        if (media) setCallback(object : MediaSession.Callback() {
            override fun onMediaButtonEvent(intent: Intent): Boolean {
                @Suppress("DEPRECATION") val e = intent.getParcelableExtra<KeyEvent>(Intent.EXTRA_KEY_EVENT) ?: return false
                if (e.action == KeyEvent.ACTION_DOWN && e.repeatCount == 0) press("media button")
                return true
            }
            override fun onPlay() = press("media button")
            override fun onPause() = press("media button")
            override fun onSkipToNext() = press("media button")
            override fun onSkipToPrevious() = press("media button")
        })
        setPlaybackState(PlaybackState.Builder().setActions(PlaybackState.ACTION_PLAY or PlaybackState.ACTION_PAUSE or PlaybackState.ACTION_PLAY_PAUSE or PlaybackState.ACTION_SKIP_TO_NEXT or PlaybackState.ACTION_SKIP_TO_PREVIOUS).setState(PlaybackState.STATE_PLAYING, 0, 1f).build())
        isActive = true
    }
    init { if (media) quiet() }
    /** Buttons go to whoever last played something: half a second of nothing makes that this app. */
    private fun quiet() = try {
        val n = 24_000
        val t = AudioTrack.Builder().setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(AudioFormat.Builder().setSampleRate(48_000).setEncoding(AudioFormat.ENCODING_PCM_16BIT).setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build())
            .setTransferMode(AudioTrack.MODE_STATIC).setBufferSizeInBytes(2 * n).build()
        t.write(ShortArray(n), 0, n)
        t.setNotificationMarkerPosition(n - 1)
        t.setPlaybackPositionUpdateListener(object : AudioTrack.OnPlaybackPositionUpdateListener { override fun onMarkerReached(a: AudioTrack) = a.release(); override fun onPeriodicNotification(a: AudioTrack) {} })
        t.play()
    } catch (_: Exception) {}
    fun close() { session?.isActive = false; session?.release() }
}
