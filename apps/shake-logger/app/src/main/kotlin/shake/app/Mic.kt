package shake.app

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaRecorder
import android.os.Process
import android.os.SystemClock
import shake.core.SessionDir
import shake.core.SoundFile
import java.io.BufferedOutputStream
import java.io.FileOutputStream

/** The microphone, only while a test wants it: 48 kHz, 16 bit, one channel, with no help from the phone's own filters. */
class Mic(private val context: Context, private val dir: SessionDir, private val done: (SoundFile) -> Unit) {
    private class Take(val test: String, val label: String) { @Volatile var run = true; var thread: Thread? = null }
    private var take: Take? = null
    private val names = HashMap<String, Int>()
    val on get() = take != null
    @Volatile var level = 0f; private set
    @Volatile var trouble: String? = null; private set

    /** What is to be recorded now; null: nothing. Called over and over, acts on a change. */
    @Synchronized fun want(test: String?, label: String = "") {
        val t = take
        if (t != null && (t.test != test || t.label != label)) { t.run = false; take = null }
        if (test == null || take != null || !allowed(context)) return
        val n = Take(test, label)
        take = n
        n.thread = Thread({ record(n) }, "mic").apply { start() }
    }
    fun close() { val t = synchronized(this) { val x = take; x?.run = false; take = null; x }; try { t?.thread?.join(2000) } catch (_: InterruptedException) {} }

    @SuppressLint("MissingPermission")
    private fun record(t: Take) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO)
        val source = source(context)
        val min = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
        val rec = try { AudioRecord(source, RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, maxOf(min, RATE * 2)) } catch (e: Exception) { trouble = e.message; return }
        if (rec.state != AudioRecord.STATE_INITIALIZED) { rec.release(); trouble = "the microphone did not open"; return }
        val base = "audio_${safe(t.test)}_${safe(t.label)}"
        val n = synchronized(names) { names.merge(base, 1, Int::plus)!! }
        val file = if (n == 1) "$base.pcm" else "${base}_$n.pcm"
        var start = 0L
        var frames = 0L
        try {
            rec.startRecording()
            val asked = SystemClock.elapsedRealtimeNanos()
            val stamp = AudioTimestamp()
            val b = ShortArray(RATE / 20)
            val bytes = ByteArray(b.size * 2)
            BufferedOutputStream(FileOutputStream(dir.file(file)), 1 shl 16).use { out ->
                while (t.run) {
                    val k = rec.read(b, 0, b.size)
                    if (k <= 0) { trouble = "the microphone stopped ($k)"; break }
                    frames += k
                    // The first frame's time, from the clock the sensors use; asked again until it is known.
                    if ((start == 0L || frames < RATE) && rec.getTimestamp(stamp, AudioTimestamp.TIMEBASE_BOOTTIME) == AudioRecord.SUCCESS && stamp.framePosition > 0) start = stamp.nanoTime - stamp.framePosition * 1_000_000_000 / RATE
                    var top = 0
                    for (i in 0 until k) { val v = b[i].toInt(); bytes[2 * i] = v.toByte(); bytes[2 * i + 1] = (v shr 8).toByte(); if (v > top) top = v else if (-v > top) top = -v }
                    level = top / 32768f
                    out.write(bytes, 0, 2 * k)
                }
            }
            if (start == 0L) start = asked
        } catch (e: Exception) { trouble = e.message } finally { try { rec.stop() } catch (_: Exception) {}; rec.release(); level = 0f }
        if (frames > RATE / 2) done(SoundFile(file, t.test, t.label, start, RATE, if (source == MediaRecorder.AudioSource.UNPROCESSED) "unprocessed" else "voice recognition")) else dir.file(file).delete()
    }

    companion object {
        const val RATE = 48000
        fun safe(x: String) = x.replace(Regex("[^A-Za-z0-9]+"), "-").trim('-').ifEmpty { "x" }
        fun allowed(c: Context) = c.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        /** With no automatic gain: as it comes where the phone offers that, else the source meant for speech recognition. */
        fun source(c: Context) = if ((c.getSystemService(Context.AUDIO_SERVICE) as AudioManager).getProperty(AudioManager.PROPERTY_SUPPORT_AUDIO_SOURCE_UNPROCESSED) == "true") MediaRecorder.AudioSource.UNPROCESSED else MediaRecorder.AudioSource.VOICE_RECOGNITION
    }
}
