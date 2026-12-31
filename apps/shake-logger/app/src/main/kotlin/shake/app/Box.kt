package shake.app

import android.content.Context
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.WifiManager
import android.net.wifi.WifiNetworkSpecifier
import android.os.Process
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import shake.core.CanRec
import shake.core.ClockMap
import shake.core.Config
import shake.core.Exchange
import shake.core.Link
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.net.ConnectException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.Inet4Address
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.URL

/** Who wants what the box sends. */
interface BoxListener {
    /** Where to go on from in this boot's stream; [Link.NOW]: from now. */
    fun from(boot: Long, firmware: String): Long
    fun page(boot: Long, place: Long, page: ByteArray)
    fun exchange(e: Exchange)
    val session: String
}

/**
 * The way to the box, and the only thing in this app that opens a socket: always on the box's own Wi-Fi, always
 * to the address in the settings. The phone never waits for it: whatever happens here, the recording goes on.
 */
class Box(private val context: Context, private val config: () -> Config) {
    enum class State { OFF, NO_WIFI, JOINING, SEARCHING, OLD, NO_KEY, WRONG_KEY, LINKED }

    var state by mutableStateOf(State.OFF); private set
    var status by mutableStateOf<Link.Status?>(null); private set
    var firmware by mutableStateOf(""); private set
    /** From the exchanges of this boot so far. */
    @Volatile var clock: ClockMap? = null; private set
    @Volatile var boot = 0L; private set
    val linked get() = state == State.LINKED

    private val cm = context.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
    private val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
    private var watchers = 0
    @Volatile private var running = false
    @Volatile private var net: Network? = null
    @Volatile private var listener: BoxListener? = null
    @Volatile private var socket: Socket? = null
    @Volatile private var out: OutputStream? = null
    private var passive: ConnectivityManager.NetworkCallback? = null
    private var asked: ConnectivityManager.NetworkCallback? = null
    @Volatile private var askedFor = false
    private var lock: WifiManager.WifiLock? = null
    private val exchanges = ArrayList<Exchange>()

    /** A screen or a recording that wants to know. The box is looked for on the Wi-Fi the phone is on; nothing is joined. */
    @Synchronized fun watch() {
        if (watchers++ > 0) return
        if (!config().box.use) { state = State.OFF; return }
        running = true
        state = State.NO_WIFI
        val c = object : ConnectivityManager.NetworkCallback() {
            override fun onLinkPropertiesChanged(n: Network, p: LinkProperties) { if (net == null && near(p)) found(n) }
            override fun onLost(n: Network) = gone(n)
        }
        passive = c
        try { cm.registerNetworkCallback(NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build(), c) } catch (_: Exception) { passive = null }
        Thread({ loop() }, "box").start()
    }
    @Synchronized fun unwatch() {
        if (watchers == 0 || --watchers > 0) return
        running = false; askedFor = false
        for (c in listOfNotNull(passive, asked)) try { cm.unregisterNetworkCallback(c) } catch (_: Exception) {}
        passive = null; asked = null; net = null
        hangUp()
        lock?.let { if (it.isHeld) it.release() }; lock = null
        state = State.OFF; status = null
    }
    /** After a change of the settings. */
    fun again() { val n = synchronized(this) { val w = watchers; while (watchers > 0) unwatch(); w }; repeat(n) { watch() } }

    /** Joins the box's Wi-Fi: Android asks once, and then remembers. */
    @Synchronized fun join() {
        val b = config().box
        if (!running || askedFor || net != null || !b.joinFromApp || b.ssid.isBlank()) return
        askedFor = true
        state = State.JOINING
        val spec = WifiNetworkSpecifier.Builder().setSsid(b.ssid).apply { if (b.password.length >= 8) setWpa2Passphrase(b.password) }.build()
        val c = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(n: Network) = found(n)
            override fun onLost(n: Network) { gone(n); if (listener != null) reask() }
            override fun onUnavailable() { synchronized(this@Box) { askedFor = false; asked = null }; if (net == null && running) state = State.NO_WIFI }
        }
        asked = c
        try { cm.requestNetwork(NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).setNetworkSpecifier(spec).build(), c, 60_000) }
        catch (_: Exception) { askedFor = false; asked = null; state = State.NO_WIFI }
    }
    /** The Wi-Fi went while recording: asked for again, quietly, for as long as it takes. */
    private fun reask() { synchronized(this) { asked?.let { try { cm.unregisterNetworkCallback(it) } catch (_: Exception) {} }; asked = null; askedFor = false }; Thread({ SystemClock.sleep(3000); if (running && listener != null) join() }, "box-again").start() }

    private fun near(p: LinkProperties): Boolean {
        val want = config().box.host.split('.').mapNotNull { it.toIntOrNull() }
        if (want.size != 4) return false
        return p.linkAddresses.any { a -> val b = (a.address as? Inet4Address)?.address ?: return@any false; (0..2).all { (b[it].toInt() and 255) == want[it] } }
    }
    @Suppress("DEPRECATION")
    private fun found(n: Network) {
        net = n
        if (state != State.LINKED) state = State.SEARCHING
        if (lock == null) lock = wifi.createWifiLock(if (android.os.Build.VERSION.SDK_INT >= 34) WifiManager.WIFI_MODE_FULL_LOW_LATENCY else WifiManager.WIFI_MODE_FULL_HIGH_PERF, "shake:box").apply { setReferenceCounted(false); acquire() }
    }
    private fun gone(n: Network) { if (net == n) { net = null; hangUp(); if (running) state = State.NO_WIFI } }
    private fun hangUp() { val s = socket; socket = null; out = null; if (s != null) Thread { try { s.close() } catch (_: IOException) {} }.start() }

    /** Pages, and the time, from now on go to [l]. */
    fun attach(l: BoxListener) { synchronized(exchanges) { exchanges.clear() }; clock = null; listener = l; join(); if (linked) sendStart(l) }
    fun detach() { send(Link.message('E')); listener = null }
    fun marker(what: Int) { Thread { send(Link.marker(what)) }.start() }
    private fun sendStart(l: BoxListener) = Thread { send(Link.start(l.from(boot, firmware), l.session)) }.start()
    private fun send(b: ByteArray) { val o = out ?: return; try { synchronized(o) { o.write(b); o.flush() } } catch (_: IOException) { hangUp() } }

    private fun loop() {
        while (running) {
            val n = net
            if (n == null) { SystemClock.sleep(300); continue }
            val b = config().box
            if (b.key.isBlank()) { state = State.NO_KEY; SystemClock.sleep(1000); continue }
            var let = false
            try {
                val s = n.socketFactory.createSocket()
                s.connect(InetSocketAddress(n.getByName(b.host), b.port), 3000)
                s.tcpNoDelay = true
                s.soTimeout = 5000
                socket = s
                val i = s.getInputStream(); val o = s.getOutputStream()
                var no = false
                val p = Link.Parser { type, body ->
                    when (type) {
                        'H' -> { val h = Link.hello(body); firmware = h.firmware; if (h.boot != boot) { boot = h.boot; synchronized(exchanges) { exchanges.clear() }; clock = null }; o.write(Link.answer(b.key, h.random)); o.flush() }
                        'O' -> { let = true; out = o; state = State.LINKED; listener?.let { sendStart(it) }; Thread({ times(n, s) }, "box-time").start() }
                        'P' -> if (body.size == 8 + CanRec.PAGE) listener?.page(boot, CanRec.u64(body, 0), body.copyOfRange(8, body.size))
                        'I' -> status = Link.status(body)
                        'G' -> {}
                        'N' -> no = true
                    }
                }
                val buf = ByteArray(16_384)
                while (running && socket === s) { val k = i.read(buf); if (k < 0) break; p.feed(buf, k) }
                if (no && running && socket === s) { state = State.WRONG_KEY; SystemClock.sleep(3000) }
            } catch (e: ConnectException) { state = if (portal(n) != null) State.OLD else State.SEARCHING } catch (_: SocketTimeoutException) { if (!let) state = State.SEARCHING } catch (_: IOException) { if (!let) state = State.SEARCHING } catch (_: RuntimeException) { state = State.SEARCHING }
            hangUp()
            status = null
            if (running) { if (let && net != null) state = State.SEARCHING; SystemClock.sleep(if (let) 500 else 2000) }
        }
    }

    /* ───── the time ───── */
    private var lastNow = 0
    /** The first round, then a few every few seconds; [finish] asks for the last. */
    private fun times(n: Network, s: Socket) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
        val b = config().box
        try {
            DatagramSocket().use { d ->
                n.bindSocket(d)
                d.connect(InetSocketAddress(n.getByName(b.host), b.port))
                var had = false
                while (running && socket === s) {
                    if (listener != null) { round(d, if (had) b.syncEvery else b.syncStart); had = true } else had = false
                    val until = SystemClock.elapsedRealtime() + if (listener != null) (b.syncEveryS * 1000).toLong() else 300
                    while (running && socket === s && SystemClock.elapsedRealtime() < until) { if (lastNow > 0) { round(d, lastNow); lastNow = 0 }; SystemClock.sleep(50) }
                }
            }
        } catch (_: IOException) {}
    }
    /** The last checks of a recording. Waits for them, two seconds at most. */
    fun finish() { if (!linked) return; lastNow = config().box.syncEnd; val t = SystemClock.elapsedRealtime(); while (lastNow > 0 && linked && SystemClock.elapsedRealtime() - t < 2000) SystemClock.sleep(20) }

    private fun round(d: DatagramSocket, count: Int) {
        val into = ByteArray(64)
        d.soTimeout = 150
        repeat(count) {
            val t1 = SystemClock.elapsedRealtimeNanos()
            val q = Link.timeQuestion(t1)
            try {
                d.send(DatagramPacket(q, q.size))
                while (true) {
                    val a = DatagramPacket(into, into.size)
                    d.receive(a)
                    val t4 = SystemClock.elapsedRealtimeNanos()
                    val e = Link.timeAnswer(into, a.length, t4) ?: continue
                    if (e.t1 != t1) continue                                // a late answer to an earlier question
                    if (e.boot == boot) { synchronized(exchanges) { exchanges += e }; listener?.exchange(e) }
                    break
                }
            } catch (_: SocketTimeoutException) {}
            SystemClock.sleep(20)
        }
        val b = config().box
        clock = synchronized(exchanges) { ClockMap.fit(exchanges, b.syncKeep).lastOrNull() }
    }

    /* ───── a box without the phone link ───── */
    /** The portal's own answer, when there is one: how long the box has been up. */
    private fun portal(n: Network): String? = try {
        val c = n.openConnection(URL("http://${config().box.host}/api/live")) as HttpURLConnection
        c.connectTimeout = 3000; c.readTimeout = 4000
        c.inputStream.use { it.readBytes() }.let { String(it) }.takeIf { "uptime" in it }
    } catch (_: Exception) { null }
    /** The black box, as the portal's own download gives it. */
    fun download(to: File, how: (Long, Long) -> Unit): Boolean {
        val n = net ?: return false
        return try {
            val c = n.openConnection(URL("http://${config().box.host}/api/rawrec/bb")) as HttpURLConnection
            c.connectTimeout = 5000; c.readTimeout = 15_000
            if (c.responseCode != 200) return false
            val all = c.contentLengthLong
            var had = 0L
            c.inputStream.use { i -> to.outputStream().use { o -> val b = ByteArray(16_384); while (true) { val k = i.read(b); if (k < 0) break; o.write(b, 0, k); had += k; how(had, all) } } }
            had > CanRec.HEADER + CanRec.PAGE
        } catch (_: Exception) { to.length() > 256 * 1024 }                 // what came of it reads by itself
    }
}
