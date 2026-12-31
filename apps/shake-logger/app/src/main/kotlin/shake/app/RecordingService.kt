package shake.app

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.graphics.drawable.Icon
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager

/** Keeps the recording alive with the screen off. */
class RecordingService : Service() {
    private var wake: PowerManager.WakeLock? = null
    private val app get() = application as ShakeApp

    override fun onBind(intent: Intent?): IBinder? = null
    override fun onStartCommand(intent: Intent?, flags: Int, id: Int): Int {
        when (intent?.action) {
            START -> begin()
            MARK -> app.recording?.press("notification")
            STOP -> end()
            // Restarted by the system after the app was killed: there is nothing left to go on with. The next start recovers it.
            else -> if (app.recording == null) stopSelf()
        }
        return START_NOT_STICKY
    }

    private fun begin() {
        if (app.recording != null) return
        val plan = app.plan ?: return stopSelf()
        app.plan = null
        val cfg = app.store.config
        show()
        wake = (getSystemService(Context.POWER_SERVICE) as PowerManager).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "shake:recording").apply { setReferenceCounted(false); acquire((if (cfg.record.maxMinutes > 0) cfg.record.maxMinutes + 10 else 24 * 60) * 60_000L) }
        val r = Recording(app, plan)
        app.recording = r
        r.start()
    }
    private fun show() {
        val he = app.store.config.ui.hebrew
        val m = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        m.createNotificationChannel(NotificationChannel(CHANNEL, if (he) "הקלטה" else "Recording", NotificationManager.IMPORTANCE_LOW).apply { setSound(null, null); enableVibration(false) })
        fun to(action: String, n: Int) = PendingIntent.getService(this, n, Intent(this, RecordingService::class.java).setAction(action), PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP), PendingIntent.FLAG_IMMUTABLE)
        val icon = Icon.createWithResource(this, R.drawable.icon_small)
        val n = Notification.Builder(this, CHANNEL).setSmallIcon(icon).setContentTitle(if (he) "מקליט רעידות" else "Recording the shake").setContentIntent(open).setOngoing(true).setOnlyAlertOnce(true).setUsesChronometer(true).setVisibility(Notification.VISIBILITY_PUBLIC)
            .addAction(Notification.Action.Builder(icon, if (he) "הרגשתי" else "I felt it", to(MARK, 1)).build()).addAction(Notification.Action.Builder(icon, if (he) "עצור" else "Stop", to(STOP, 2)).build())
            .apply { if (Build.VERSION.SDK_INT >= 31) setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE) }.build()
        val c = app.store.config
        var type = 0
        if (Build.VERSION.SDK_INT >= 34) type = ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
        if (Build.VERSION.SDK_INT >= 30 && c.record.sound != "off" && Mic.allowed(this)) type = type or ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE
        if (c.record.gps && checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED) type = type or ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION
        if (type != 0) startForeground(1, n, type) else startForeground(1, n)
    }
    private fun end() {
        val r = app.recording ?: return stopSelf()
        if (r.stopping) return
        Thread({
            r.stop()
            Handler(Looper.getMainLooper()).post {
                app.recording = null
                app.store.refresh()
                app.finished?.invoke(r.dir.id)
                wake?.let { if (it.isHeld) it.release() }; wake = null
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
            }
        }, "stop").start()
    }
    override fun onDestroy() { wake?.let { if (it.isHeld) it.release() }; super.onDestroy() }

    companion object {
        const val START = "start"
        const val STOP = "stop"
        const val MARK = "mark"
        private const val CHANNEL = "recording"
        fun start(app: ShakeApp, plan: Plan) { app.plan = plan; app.startForegroundService(Intent(app, RecordingService::class.java).setAction(START)) }
        fun stop(app: ShakeApp) { app.startService(Intent(app, RecordingService::class.java).setAction(STOP)) }
    }
}
