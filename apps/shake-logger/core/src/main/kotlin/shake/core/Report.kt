package shake.core

import kotlinx.serialization.Serializable
import kotlin.math.abs
import kotlin.math.sqrt

/** One line of the drive report: a value, what held while it was taken, and how many seconds of it there were. */
@Serializable data class ReportLine(val key: String, val group: T2, val name: T2, val value: Double, val unit: String, val whileT: T2, val seconds: Double, val note: String = "",
                                    /** [seconds] is a number of readings or events, not of seconds. */ val counted: Boolean = false) {
    val recorded get() = seconds > 0 && !value.isNaN()
}

/** After a drive, from the car's own data alone. It measures; what is behind a number is for whoever reads it. */
object DriveReport {
    private class Look(val an: CarData, val c: AnalysisConfig, val car: CarConfig) {
        val step = 100_000L
        val n = if (an.first < 0) 0 else ((an.last - an.first) / step).toInt()
        fun col(key: String, hold: Long = 2_000_000) = DoubleArray(n) { an.at(key, an.first + it * step, if (an.tracks.containsKey(key)) 500_000 else hold) }
        val rpm = col("rpm"); val speed = col("speed"); val load = col("load"); val fuel = col("fuel"); val cool = col("coolant"); val lock = col("lock"); val lever = col("lever"); val pedal = col("pedal")
        val running = BooleanArray(n) { rpm[it] > 400 }
        val warm = BooleanArray(n) { cool[it] >= c.warmC }
        val idle = BooleanArray(n) { running[it] && speed[it] < c.idleSpeedMax && rpm[it] in c.idleRpmLo..c.idleRpmHi }
        val pull = BooleanArray(n) { running[it] && speed[it] > 5 && load[it] in c.pullLoadLo..9.0 }
        val cruise = BooleanArray(n) { running[it] && speed[it] > 30 && load[it] in c.lightLoadLo..c.pullLoadLo }
        fun mean(v: DoubleArray, ok: (Int) -> Boolean): Pair<Double, Double> { var s = 0.0; var m = 0; for (i in 0 until n) if (ok(i) && !v[i].isNaN()) { s += v[i]; m++ }; return (if (m > 0) s / m else Double.NaN) to m * 0.1 }
    }

    fun lines(d: CarData, cfg: Config, phonePressure: Double = Double.NaN): List<ReportLine> {
        val k = Look(d, cfg.analysis, cfg.car)
        val out = ArrayList<ReportLine>()
        fun T(en: String, he: String) = T2(en, he)
        var group = T("", "")
        fun add(key: String, en: String, he: String, v: Pair<Double, Double>, unit: String, wEn: String, wHe: String, note: String = "", least: Double = 1.0, counted: Boolean = false) { out += ReportLine(key, group, T(en, he), if (v.second >= least) v.first else Double.NaN, unit, T(wEn, wHe), if (v.second >= least) v.second else 0.0, note, counted) }
        val states = listOf(Triple("idle", "idle", "סרק") to k.idle, Triple("cruise", "cruise", "שיוט") to k.cruise, Triple("pull", "pull", "האצה") to k.pull)

        group = T("Fuel trims", "תיקוני דלק")
        val corr = k.col("afCorr").let { a -> if (a.all { it.isNaN() }) k.col("stft") else a }
        val learn = k.col("afLearn", 12_000_000).let { a -> if (a.all { it.isNaN() }) k.col("ltft") else a }
        val trim = DoubleArray(k.n) { corr[it] + learn[it] }
        for ((s, ok) in states) for (w in listOf(true, false)) add("trim_${s.first}_${if (w) "warm" else "cold"}", "Correction plus learning", "תיקון ועוד למידה", k.mean(trim) { ok[it] && k.warm[it] == w }, "%", "${s.second}, ${if (w) "warm" else "cold"}", "${s.third}, ${if (w) "חם" else "קר"}")
        group = T("Mixture", "תערובת")
        val lam = k.col("lambda").let { a -> if (a.all { it.isNaN() }) k.col("wbLambda") else a }
        val want = k.col("cmdLambda")
        for ((s, ok) in states) { add("lambda_${s.first}", "Lambda measured", "למבדה נמדדת", k.mean(lam) { ok[it] && k.warm[it] }, "", s.second, s.third); add("lambda_cmd_${s.first}", "Lambda asked for", "למבדה מבוקשת", k.mean(want) { ok[it] && k.warm[it] }, "", s.second, s.third) }

        group = T("Intake air", "אוויר יניקה")
        val iat = k.col("ssmIat", 6_000_000).let { a -> if (a.all { it.isNaN() }) k.col("iat") else a }
        val outside = k.col("outside")
        var fast = 0.0
        val long = BooleanArray(k.n) { fast = if (k.speed[it] > 40) fast + 0.1 else maxOf(0.0, fast - 0.3); fast > 300 }
        add("intake_over_outside", "Above the outside air", "מעל אוויר החוץ", k.mean(DoubleArray(k.n) { iat[it] - outside[it] }) { long[it] }, "°C", "after 5 minutes above 40 km/h", "אחרי 5 דקות מעל 40 קמ\"ש")
        add("intake", "Intake air", "אוויר יניקה", k.mean(iat) { k.running[it] && k.speed[it] > 40 }, "°C", "above 40 km/h", "מעל 40 קמ\"ש")

        group = T("Pressure sensors", "חיישני לחץ")
        val map = k.col("ssmMap").let { a -> if (a.all { it.isNaN() }) k.col("map") else a }
        add("map_off", "Manifold, engine off", "סעפת, מנוע כבוי", k.mean(map) { k.rpm[it] < 1 }, "kPa", "engine off", "מנוע כבוי")
        add("baro", "The car's barometer", "ברומטר הרכב", k.mean(k.col("baro", 12_000_000)) { true }, "kPa", "all of it", "כל הזמן")
        if (!phonePressure.isNaN()) out += ReportLine("baro_phone", group, T("The phone's barometer", "ברומטר הטלפון"), phonePressure / 10, "kPa", T("all of it", "כל הזמן"), k.n * 0.1)

        group = T("Idle", "סרק")
        for ((g, code) in listOf("P" to cfg.car.leverP, "D" to cfg.car.leverD)) {
            val ok = { i: Int -> k.idle[i] && k.warm[i] && k.lever[i] == code.toDouble() }
            val m = k.mean(k.rpm, ok)
            add("idle_rpm_$g", "Speed", "סל\"ד", m, "rpm", "warm, $g", "חם, $g", least = 5.0)
            val slow = smooth(k.rpm, 10)
            val v = (0 until k.n).filter(ok).map { slow[it] }.toDoubleArray()
            add("idle_spread_$g", "Wandering, 10th to 90th percentile", "נדידה, אחוזון 10 עד 90", (Stats.percentile(v, 90.0) - Stats.percentile(v, 10.0)) to m.second, "rpm", "warm, $g", "חם, $g", least = 20.0)
            wander(slow, ok, k.n)?.let { (s, secs) -> add("idle_wander_$g", "Wanders once every", "מחזור נדידה", s to secs, "s", "warm, $g", "חם, $g") }
        }
        add("idle_map_P", "Manifold pressure", "לחץ סעפת", k.mean(map) { k.idle[it] && k.warm[it] && k.lever[it] == cfg.car.leverP.toDouble() }, "kPa", "warm, P", "חם, P", least = 5.0)

        group = T("Warm-up", "התחממות")
        run {
            val a = (0 until k.n).firstOrNull { k.running[it] && !k.cool[it].isNaN() }
            val b = (0 until k.n).firstOrNull { k.cool[it] >= cfg.analysis.warmC }
            if (a != null && b != null && k.cool[a] < cfg.analysis.warmC - 15) add("warmup", "Coolant rises", "עליית מי קירור", (k.cool[b] - k.cool[a]) / ((b - a) * 0.1 / 60) to (b - a) * 0.1, "°C/min", "from ${k.cool[a].toInt()} °C", "מ-${k.cool[a].toInt()} מעלות")
            else add("warmup", "Coolant rises", "עליית מי קירור", Double.NaN to 0.0, "°C/min", "from cold", "מקר")
            val hot = k.mean(k.cool) { it > k.n - 600 && k.running[it] }
            add("coolant_end", "Coolant at the end", "מי קירור בסוף", hot, "°C", "last minute", "דקה אחרונה")
            add("coolant_max", "Hottest", "החם ביותר", (k.cool.filter { !it.isNaN() }.maxOrNull() ?: Double.NaN) to k.n * 0.1, "°C", "all of it", "כל הזמן")
        }

        group = T("Charging", "טעינה")
        val volts = k.col("ssmVolts", 6_000_000).let { a -> if (a.all { it.isNaN() }) k.col("volts") else a }
        add("volts", "Voltage", "מתח", k.mean(volts) { k.running[it] }, "V", "engine running", "מנוע פועל")
        add("volts_low", "Lowest", "הנמוך ביותר", ((0 until k.n).filter { k.running[it] && !volts[it].isNaN() }.minOfOrNull { volts[it] } ?: Double.NaN) to k.mean(volts) { k.running[it] }.second, "V", "engine running", "מנוע פועל")
        val runs = (0 until k.n).firstOrNull { k.running[it] } ?: 0
        val amps = k.col("battAmps", 12_000_000)
        add("amps", "Battery current", "זרם מצבר", k.mean(amps) { it > runs + 6000 && k.running[it] }, "A", "10 minutes after the start", "10 דקות אחרי ההתנעה")

        group = T("Knock and timing", "נקישות וקידום")
        val kn = k.col("fineKnock", 6_000_000)
        val tm = k.col("ssmTiming").let { a -> if (a.all { it.isNaN() }) k.col("timing") else a }
        for ((name, lo, hi) in listOf(Triple("low", 900.0, 1600.0), Triple("mid", 1600.0, 2500.0), Triple("high", 2500.0, 7000.0))) for ((s, ok) in states.drop(1)) {
            val f = { i: Int -> ok[i] && k.rpm[i] >= lo && k.rpm[i] < hi }
            val worst = (0 until k.n).filter { f(it) && !kn[it].isNaN() }.minOfOrNull { kn[it] } ?: Double.NaN
            add("knock_${s.first}_$name", "Most timing pulled", "הכי הרבה קידום שנמשך", worst to k.mean(kn, f).second, "°", "${s.second}, ${lo.toInt()}-${hi.toInt()} rpm", "${s.third}, ${lo.toInt()}-${hi.toInt()} סל\"ד")
            add("timing_${s.first}_$name", "Ignition timing", "קידום הצתה", k.mean(tm, f), "°", "${s.second}, ${lo.toInt()}-${hi.toInt()} rpm", "${s.third}, ${lo.toInt()}-${hi.toInt()} סל\"ד")
        }

        group = T("Valve timing", "תזמון שסתומים")
        val r = k.col("vvtR"); val l = k.col("vvtL")
        add("vvt_diff", "Right less left", "ימין פחות שמאל", k.mean(DoubleArray(k.n) { r[it] - l[it] }) { k.running[it] && k.warm[it] }, "°", "warm, running", "חם, פועל")

        group = T("Gearbox", "תיבת הילוכים")
        val turb = k.col("turbine")
        val locked = BooleanArray(k.n) { k.lock[it] == cfg.car.lockLocked.toDouble() }
        add("slip_locked", "Slip while locked", "החלקה כשנעול", k.mean(DoubleArray(k.n) { abs(k.rpm[it] - turb[it]) }) { locked[it] && k.speed[it] > 10 }, "rpm", "locked, moving", "נעול, בנסיעה")
        var locks = 0; for (i in 1 until k.n) if (locked[i] && !locked[i - 1] && k.speed[i] > 15) locks++
        val moving = (0 until k.n).count { k.speed[it] > 15 } * 0.1
        add("locks", "Lock-ups a minute", "נעילות בדקה", (if (moving > 0) locks / (moving / 60) else Double.NaN) to moving, "", "above 15 km/h", "מעל 15 קמ\"ש", least = 30.0)
        val rel = Extras.releases(Analyzer(Recorded(cfg, car = d)))
        add("release", "Lets go at", "משתחרר ב-", Stats.median(rel.map { it.speed }.toDoubleArray()) to rel.size.toDouble(), "km/h", "slowing down", "בהאטה", counted = true)
        val fluid = k.col("cvtTemp")
        add("cvt_max", "Fluid, hottest", "שמן, החם ביותר", (fluid.filter { !it.isNaN() }.maxOrNull() ?: Double.NaN) to k.n * 0.1, "°C", "all of it", "כל הזמן")

        group = T("Wheels", "גלגלים")
        val fl = k.col("wheelFL"); val fr = k.col("wheelFR"); val rl = k.col("wheelRL"); val rr = k.col("wheelRR"); val yaw = k.col("yaw")
        val straight = { i: Int -> k.speed[i] > 40 && abs(yaw[i]) < 0.8 }
        add("front_lr", "Front, left against right", "קדמי, שמאל מול ימין", k.mean(DoubleArray(k.n) { 100 * (fl[it] / fr[it] - 1) }, straight), "%", "straight, above 40", "ישר, מעל 40", least = 5.0)
        add("rear_lr", "Rear, left against right", "אחורי, שמאל מול ימין", k.mean(DoubleArray(k.n) { 100 * (rl[it] / rr[it] - 1) }, straight), "%", "straight, above 40", "ישר, מעל 40", least = 5.0)

        group = T("Codes and counters", "קודים ומונים")
        out += ReportLine("codes", group, T("Trouble codes", "קודי תקלה"), if (d.codeReads > 0) d.codes.size.toDouble() else Double.NaN, "", T("all readings", "כל הקריאות"), d.codeReads.toDouble(), d.codes.keys.joinToString(", "), true)
        for (c in 1..4) d.asked["rough$c"]?.let { tr -> var s = 0.0; for (i in 1 until tr.n) s += maxOf(0f, tr.v[i] - tr.v[i - 1]); out += ReportLine("rough$c", group, T("Misfires counted, cylinder $c", "החטאות, צילינדר $c"), s, "", T("all readings", "כל הקריאות"), tr.n.toDouble(), counted = true) }
        d.asked["clearedKm"]?.let { out += ReportLine("cleared", group, T("Since codes were cleared", "מאז איפוס קודים"), it.v[it.n - 1].toDouble(), "km", T("last reading", "קריאה אחרונה"), 1.0, counted = true) }

        group = T("Recorder", "המקליט")
        val min = maxOf(0.1, (d.last - d.first) / 60e6)
        out += ReportLine("lost", group, T("Frames lost a minute", "מסגרות שאבדו בדקה"), d.lost / min, "", T("all of it", "כל הזמן"), min * 60)
        out += ReportLine("buserr", group, T("Bus errors a minute", "שגיאות באפיק בדקה"), d.errors / min, "", T("all of it", "כל הזמן"), min * 60)
        return out
    }
    private fun smooth(v: DoubleArray, w: Int) = DoubleArray(v.size) { i -> var s = 0.0; var m = 0; for (j in maxOf(0, i - w / 2)..minOf(v.size - 1, i + w / 2)) if (!v[j].isNaN()) { s += v[j]; m++ }; if (m > 0) s / m else Double.NaN }
    /** How often the idle swings up and down, from where it crosses its own mean; only over a long enough stretch. */
    private fun wander(v: DoubleArray, ok: (Int) -> Boolean, n: Int): Pair<Double, Double>? {
        var best = 0 to 0; var a = -1
        for (i in 0..n) { val y = i < n && ok(i); if (y && a < 0) a = i; if (!y && a >= 0) { if (i - a > best.second - best.first) best = a to i; a = -1 } }
        val len = best.second - best.first
        if (len < 300) return null
        val x = DoubleArray(len) { v[best.first + it] }
        val m = x.average(); val sd = sqrt(x.sumOf { (it - m) * (it - m) } / len)
        if (sd < 5) return null
        var crossings = 0; var up = x[0] > m
        for (q in x) { if (up && q < m - 0.4 * sd) { up = false; crossings++ } else if (!up && q > m + 0.4 * sd) { up = true; crossings++ } }
        return if (crossings >= 4) 2.0 * len * 0.1 / crossings to len * 0.1 else null
    }
}

/** What is open about the car, what each test says for and against, and what is worth recording next. Never a verdict. */
@Serializable data class Question(val id: String, val title: T2, val causes: T2, val tests: List<String>)
@Serializable data class Finding(val text: T2, val session: String)

object Questions {
    private fun t(en: String, he: String) = T2(en, he)
    val all = listOf(
        Question("cyl4", t("Cylinder 4 steadily weak at idle", "צילינדר 4 חלש בקביעות בסרק"), t("Spark plug, injector, valve clearance or a leaking valve, low compression", "מצת, מזרק, מרווח שסתומים או שסתום דולף, דחיסה נמוכה"), listOf("P4", "E1", "E2", "E6", "S1", "A2")),
        Question("shake", t("Shake in D and R, jolts at 1,400 rpm", "רעידות ב-D וב-R, מכות ב-1,400 סל\"ד"), t("Front engine mount, rear gearbox mount", "תושבת מנוע קדמית, תושבת גיר אחורית"), listOf("P4", "P6", "D1", "D2", "D3", "D4", "E3")),
        Question("fuelsmell", t("Fuel smell in the oil, rich running", "ריח דלק בשמן, תערובת עשירה"), t("Dripping injector, long cold enrichment, wrong air measurement", "מזרק מטפטף, העשרה קרה ארוכה, מדידת אוויר שגויה"), listOf("E2", "E1", "P4")),
        Question("firststart", t("Rough first start after days unused", "התנעה ראשונה גסה אחרי ימים"), t("Fuel pressure bleeding down, dripping injector, weak battery", "ירידת לחץ דלק, מזרק מטפטף, מצבר חלש"), listOf("E1", "S1")),
        Question("wander", t("Idle wandering by about 100 rpm", "סרק נודד בכ-100 סל\"ד"), t("Load changes, throttle control, EGR, purge", "שינויי עומס, בקרת מצערת, EGR, אדי דלק"), listOf("E4", "P4", "P5")),
        Question("intake", t("Intake air at 34-35 °C while driving on a mild day", "אוויר יניקה 34-35 מעלות בנסיעה ביום נוח"), t("Airbox or duct not sealed, wrong sensor reading", "קופסת אוויר או צינור לא אטומים, קריאת חיישן שגויה"), listOf("E7")),
        Question("braking", t("Shake while braking down to about 10 km/h", "רעידות בבלימה עד כ-10 קמ\"ש"), t("Lock-up release, brakes, tyres, mounts", "שחרור נעילה, בלמים, צמיגים, תושבות"), listOf("D5", "S4", "E6", "E7", "S3")),
    )
}
