package shake.core

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive

/*
 * Everything that can be changed, in one document: the car's signals, the tests, every threshold. The app
 * holds one of these, the settings screen edits it by path (SettingRow), and each session keeps its own copy.
 */

/** A text in both languages. */
@Serializable data class T2(val en: String, val he: String) { operator fun get(hebrew: Boolean) = if (hebrew) he else en }

/** Where a value sits in a frame. Bits count from byte 0's lowest, as in the car's settings; big-endian fields start at their top bit. */
@Serializable data class SignalDef(
    val key: String, val name: T2, val id: Int, val start: Int, val bits: Int,
    val scale: Double = 1.0, val offset: Double = 0.0, val signed: Boolean = false, val bigEndian: Boolean = false,
    val unit: String = "", val live: Boolean = false,
) {
    /** The last byte it needs: a shorter frame does not carry it. */
    val lastByte get() = if (bigEndian) start / 8 + (bits - start % 8 + 6) / 8 else (start + bits - 1) / 8
    fun raw(d: ByteArray): Long {
        var v = 0L
        if (bigEndian) {
            var byte = start / 8
            var bit = start % 8
            repeat(bits) {
                v = v shl 1 or (d[byte].toLong() shr bit and 1)
                if (--bit < 0) { bit = 7; byte++ }
            }
        } else {
            for (i in 7 downTo 0) v = v shl 8 or (d[i].toLong() and 255)
            v = v ushr start and (if (bits >= 64) -1L else (1L shl bits) - 1)
        }
        return if (signed && v shr (bits - 1) and 1 == 1L) v - (1L shl bits) else v
    }
    fun value(d: ByteArray) = raw(d) * scale + offset
}

/** One value over another, worked out here and not on the box. */
@Serializable data class RatioDef(val key: String, val name: T2, val over: String, val under: String, val unit: String = "")

/** A value the box asks the engine computer for: an OBD-II PID, or an address in its memory (SSM2). */
@Serializable data class AskedDef(val key: String, val name: T2, val pid: Int = -1, val ssm: Int = -1, val bytes: Int = 1,
                                  val scale: Double = 1.0, val offset: Double = 0.0, val unit: String = "", val signed: Boolean = false)

/** What must hold. [op]: = != < <= > >= in (between value and hi). */
@Serializable data class Cond(val signal: String, val op: String, val value: Double, val hi: Double = 0.0, val fix: T2? = null) {
    fun holds(v: Double): Boolean = !v.isNaN() && when (op) {
        "=" -> kotlin.math.abs(v - value) < 1e-6
        "!=" -> kotlin.math.abs(v - value) >= 1e-6
        "<" -> v < value
        "<=" -> v <= value
        ">" -> v > value
        ">=" -> v >= value
        "in" -> v >= value && v <= hi
        else -> false
    }
}

@Serializable data class Step(
    val say: T2, val seconds: Double, val conds: List<Cond> = emptyList(),
    /** hold: seconds that qualify. event: something the driver does in that time, always counted. */
    val kind: String = "hold", val label: String = "",
)

@Serializable data class TestDef(
    val id: String, val group: String, val name: T2, val how: T2, val steps: List<Step>,
    val repeat: Int = 1, val settle: Double = 2.0, val sound: Boolean = false, val needsBox: Boolean = false,
    /** What the app works out from it: idle, sweep, pull, brake, knocks, blips, noise, crank, bounce, engage, coast, steady, load, free. */
    val analysis: String = "free", val place: String = "", val own: Boolean = false,
)

@Serializable data class CarConfig(
    val name: String = "Subaru Legacy B4 (BM), EJ204, CVT",
    val firingOrder: String = "1-3-2-4", val cylinders: Int = 4,
    val tyreWidth: Double = 205.0, val tyreAspect: Double = 60.0, val tyreRim: Double = 16.0,
    val finalRatioTurbineToWheel: Double = 0.0,
    val signals: List<SignalDef> = Defaults.signals, val ratios: List<RatioDef> = Defaults.ratios, val asked: List<AskedDef> = Defaults.asked,
    val leverP: Int = 3, val leverR: Int = 2, val leverN: Int = 1, val leverD: Int = 0,
    val lockOpen: Int = 1, val lockSlip: Int = 2, val lockLocked: Int = 4,
) {
    /** Metres a turn, a tyre under load rolling some 3 % less than its size says. */
    val rollMetres get() = Math.PI * (tyreRim * 0.0254 + 2 * tyreWidth * tyreAspect / 100_000.0) * 0.97
}

@Serializable data class AnalysisConfig(
    val gridMs: Double = 10.0, val holdMs: Double = 250.0,
    val idleWindowS: Double = 3.0, val driveWindowS: Double = 1.5, val windowFraction: Double = 0.95, val windowStepS: Double = 0.5,
    val orders: List<Double> = listOf(0.5, 1.0, 1.5, 2.0), val floorOffsets: List<Double> = listOf(-0.12, -0.08, 0.08, 0.12),
    val realTimesFloor: Double = 3.0,
    val idleRpmLo: Double = 560.0, val idleRpmHi: Double = 820.0, val idleSpeedMax: Double = 0.1, val warmC: Double = 70.0, val fuelMin: Double = 5.0,
    val matchRpm: Double = 15.0, val rpmStep: Double = 50.0,
    val pullLoadLo: Double = 1.2, val pullLoadHi: Double = 1.8, val lightLoadLo: Double = 0.15, val lightLoadHi: Double = 0.8,
    val minWindows: Int = 3, val resamples: Int = 1000, val rangePercent: Double = 90.0,
    val spikeTimes: Double = 6.0, val spikeWidthS: Double = 0.25,
    val markerBeforeS: Double = 10.0, val markerAfterS: Double = 5.0,
    val heatHzMax: Double = 120.0, val heatWindowS: Double = 1.5,
    val roughRoad: Double = 1.5,
)

@Serializable data class RecordConfig(
    val accelHz: Int = 0, val gyro: Boolean = true, val uncalibrated: Boolean = true, val magnetometer: Boolean = true, val barometer: Boolean = true,
    val gps: Boolean = false, val gpsCoordinates: Boolean = false, val sound: String = "tests",
    val lowRateHz: Double = 200.0, val gapSamples: Double = 2.0, val movedDegrees: Double = 3.0, val turnedDegrees: Double = 5.0,
    val lowStorageMb: Int = 500, val hotPhoneC: Double = 45.0, val mountMinHz: Double = 100.0, val knocks: Int = 5, val quietPhone: Boolean = true,
    val maxMinutes: Int = 180,
)

@Serializable data class BoxConfig(
    val use: Boolean = true, val ssid: String = "", val password: String = "", val host: String = "192.168.4.1", val key: String = "",
    val port: Int = 4030, val joinFromApp: Boolean = true,
    val syncStart: Int = 20, val syncEvery: Int = 5, val syncEveryS: Double = 5.0, val syncEnd: Int = 20, val syncKeep: Double = 0.25,
    val syncGoalMs: Double = 2.0, val syncMaxMs: Double = 5.0,
)

@Serializable data class ExportConfig(val partMb: Double = 6.0, val chunkS: Double = 60.0, val sound: Boolean = true, val recording: Boolean = true)

@Serializable data class UiConfig(
    val hebrew: Boolean = false, val dark: Boolean = true, val voice: Boolean = true, val movingKmh: Double = 5.0, val textScale: Double = 1.0,
    val volumeKeyMarks: Boolean = true, val mediaKeyMarks: Boolean = true,
)

@Serializable data class Config(
    val schema: Int = 1, val car: CarConfig = CarConfig(), val analysis: AnalysisConfig = AnalysisConfig(), val record: RecordConfig = RecordConfig(),
    val box: BoxConfig = BoxConfig(), val export: ExportConfig = ExportConfig(), val ui: UiConfig = UiConfig(), val tests: List<TestDef> = TestList.all,
) {
    /** For a session's own copy and the export: never the box's keys or the Wi-Fi password. */
    fun withoutSecrets() = copy(box = box.copy(password = "", key = "", ssid = ""))

    companion object {
        val json = Json { ignoreUnknownKeys = true; encodeDefaults = true; prettyPrint = true; allowSpecialFloatingPointValues = true }
        fun parse(s: String): Config = json.decodeFromString(serializer(), s)
        fun text(c: Config) = json.encodeToString(serializer(), c)

        /** @return the value at "analysis.idleWindowS" or "car.signals.3.scale". */
        fun at(c: Config, path: String): JsonElement? = at(tree(c), path)
        /** All of it as a document: worth keeping where many values are asked for, as a screen of settings does. */
        fun tree(c: Config): JsonElement = json.encodeToJsonElement(serializer(), c)
        fun at(tree: JsonElement, path: String): JsonElement? {
            var e: JsonElement? = tree
            for (p in path.split('.')) e = when (val x = e) { is JsonObject -> x[p]; is JsonArray -> x.getOrNull(p.toIntOrNull() ?: -1); else -> null }
            return e
        }
        /** The same with one value changed. Throws when it does not fit. */
        fun with(c: Config, path: String, value: JsonElement): Config {
            fun put(e: JsonElement, p: List<String>): JsonElement {
                if (p.isEmpty()) return value
                return when (e) {
                    is JsonObject -> { require(p[0] in e) { "no setting ${path}" }; JsonObject(e + (p[0] to put(e.getValue(p[0]), p.drop(1)))) }
                    is JsonArray -> { val i = p[0].toInt(); JsonArray(e.mapIndexed { k, x -> if (k == i) put(x, p.drop(1)) else x }) }
                    else -> throw IllegalArgumentException("no setting $path")
                }
            }
            return json.decodeFromJsonElement(serializer(), put(json.encodeToJsonElement(serializer(), c), path.split('.')))
        }
        fun with(c: Config, path: String, value: Double) = with(c, path, JsonPrimitive(value))
    }
}

/** One line of the settings screen. */
data class SettingRow(val path: String, val name: T2, val kind: Kind, val lo: Double = 0.0, val hi: Double = 1e9, val unit: String = "", val choices: List<Pair<String, T2>> = emptyList()) {
    enum class Kind { NUMBER, WHOLE, SWITCH, TEXT, SECRET, CHOICE, NUMBERS }
}

object SettingRows {
    private fun n(p: String, en: String, he: String, lo: Double, hi: Double, unit: String = "") = SettingRow(p, T2(en, he), SettingRow.Kind.NUMBER, lo, hi, unit)
    private fun i(p: String, en: String, he: String, lo: Double, hi: Double, unit: String = "") = SettingRow(p, T2(en, he), SettingRow.Kind.WHOLE, lo, hi, unit)
    private fun s(p: String, en: String, he: String) = SettingRow(p, T2(en, he), SettingRow.Kind.SWITCH)
    private fun t(p: String, en: String, he: String) = SettingRow(p, T2(en, he), SettingRow.Kind.TEXT)
    private fun k(p: String, en: String, he: String) = SettingRow(p, T2(en, he), SettingRow.Kind.SECRET)
    private fun l(p: String, en: String, he: String) = SettingRow(p, T2(en, he), SettingRow.Kind.NUMBERS)

    val sections: List<Pair<T2, List<SettingRow>>> = listOf(
        T2("Language and screen", "שפה ומסך") to listOf(
            s("ui.hebrew", "Hebrew", "עברית"), s("ui.dark", "Dark theme", "ערכה כהה"), s("ui.voice", "Spoken prompts", "הנחיות קוליות"),
            n("ui.textScale", "Text size", "גודל טקסט", 0.8, 1.6, "×"), n("ui.movingKmh", "Dim the screen above", "עמעום המסך מעל", 0.0, 30.0, "km/h"),
            s("ui.volumeKeyMarks", "Volume key marks what I feel", "מקש עוצמה מסמן מה שהרגשתי"), s("ui.mediaKeyMarks", "Headset or wheel button marks it", "כפתור אוזנייה או הגה מסמן"),
        ),
        T2("Box", "הקופסה") to listOf(
            s("box.use", "Use the box", "שימוש בקופסה"), t("box.ssid", "Its Wi-Fi name", "שם ה-Wi-Fi שלה"), k("box.password", "Its Wi-Fi password", "סיסמת ה-Wi-Fi שלה"),
            s("box.joinFromApp", "Join its Wi-Fi from the app", "התחברות ל-Wi-Fi מתוך האפליקציה"), k("box.key", "Pairing key", "מפתח צימוד"),
            t("box.host", "Address", "כתובת"), i("box.port", "Port", "פורט", 1.0, 65535.0),
            i("box.syncStart", "Time checks at the start", "בדיקות זמן בהתחלה", 4.0, 100.0), i("box.syncEvery", "Time checks each round", "בדיקות זמן בכל סבב", 1.0, 50.0),
            n("box.syncEveryS", "A round every", "סבב כל", 1.0, 60.0, "s"), i("box.syncEnd", "Time checks at the end", "בדיקות זמן בסוף", 4.0, 100.0),
            n("box.syncKeep", "Share of checks kept", "חלק הבדיקות שנשמר", 0.05, 1.0), n("box.syncGoalMs", "Time error goal", "יעד שגיאת זמן", 0.5, 50.0, "ms"),
            n("box.syncMaxMs", "Largest time error", "שגיאת זמן מרבית", 0.5, 100.0, "ms"),
        ),
        T2("Recording", "הקלטה") to listOf(
            i("record.accelHz", "Rate asked for (0 = fastest)", "קצב מבוקש (0 = המהיר ביותר)", 0.0, 2000.0, "Hz"), s("record.gyro", "Gyroscope", "ג'ירוסקופ"),
            s("record.uncalibrated", "Uncalibrated sensors too", "גם חיישנים לא מכוילים"), s("record.magnetometer", "Magnetometer", "מגנטומטר"), s("record.barometer", "Barometer", "ברומטר"),
            SettingRow("record.sound", T2("Sound", "קול"), SettingRow.Kind.CHOICE, choices = listOf("tests" to T2("Tests that need it", "בבדיקות שצריך"), "always" to T2("Always", "תמיד"), "off" to T2("Never", "אף פעם"))),
            s("record.gps", "GPS speed", "מהירות GPS"), s("record.gpsCoordinates", "Keep GPS coordinates", "שמירת מיקום GPS"),
            n("record.lowRateHz", "Flag a rate below", "סימון קצב מתחת ל-", 10.0, 1000.0, "Hz"), n("record.gapSamples", "A gap is more than", "פער הוא יותר מ-", 1.0, 100.0, "samples"),
            n("record.movedDegrees", "Phone moved: tilt over", "הטלפון זז: הטיה מעל", 0.5, 45.0, "°"), n("record.turnedDegrees", "Phone turned: over", "הטלפון הסתובב: מעל", 0.5, 90.0, "°"),
            n("record.mountMinHz", "Mount too soft below", "קיבוע רך מדי מתחת ל-", 20.0, 240.0, "Hz"), i("record.knocks", "Knocks in the mount check", "נקישות בבדיקת הקיבוע", 3.0, 10.0),
            i("record.lowStorageMb", "Low storage below", "אחסון נמוך מתחת ל-", 50.0, 20000.0, "MB"), n("record.hotPhoneC", "Phone hot above", "טלפון חם מעל", 35.0, 60.0, "°C"),
            s("record.quietPhone", "Silence the phone while recording", "השתקת הטלפון בזמן הקלטה"), i("record.maxMinutes", "Stop by itself after", "עצירה אוטומטית אחרי", 5.0, 1440.0, "min"),
        ),
        T2("Car", "הרכב") to listOf(
            t("car.name", "Name", "שם"), i("car.cylinders", "Cylinders", "צילינדרים", 1.0, 16.0), t("car.firingOrder", "Firing order", "סדר הצתה"),
            n("car.tyreWidth", "Tyre width", "רוחב צמיג", 100.0, 400.0, "mm"), n("car.tyreAspect", "Tyre height", "חתך צמיג", 20.0, 90.0, "%"), n("car.tyreRim", "Rim", "חישוק", 10.0, 24.0, "in"),
            i("car.leverP", "Lever code for P", "קוד ידית P", 0.0, 255.0), i("car.leverR", "Lever code for R", "קוד ידית R", 0.0, 255.0), i("car.leverN", "Lever code for N", "קוד ידית N", 0.0, 255.0), i("car.leverD", "Lever code for D", "קוד ידית D", 0.0, 255.0),
            i("car.lockOpen", "Lock-up code: open", "קוד נעילה: פתוח", 0.0, 255.0), i("car.lockSlip", "Lock-up code: slipping", "קוד נעילה: מחליק", 0.0, 255.0), i("car.lockLocked", "Lock-up code: locked", "קוד נעילה: נעול", 0.0, 255.0),
        ),
        T2("Analysis", "ניתוח") to listOf(
            l("analysis.orders", "Orders", "סדרים"), l("analysis.floorOffsets", "Where the floor is measured", "היכן נמדדת רצפת הרעש"), n("analysis.realTimesFloor", "A line is real at", "קו אמיתי מ-", 1.0, 20.0, "× floor"),
            n("analysis.idleWindowS", "Window at idle", "חלון בסרק", 0.5, 20.0, "s"), n("analysis.driveWindowS", "Window when driving", "חלון בנסיעה", 0.3, 20.0, "s"),
            n("analysis.windowFraction", "State must hold for", "המצב חייב להתקיים", 0.5, 1.0), n("analysis.windowStepS", "Look for a window every", "חיפוש חלון כל", 0.01, 5.0, "s"),
            n("analysis.gridMs", "Engine speed grid", "רשת סל\"ד", 1.0, 100.0, "ms"), n("analysis.holdMs", "Hold a car value for", "החזקת ערך רכב", 20.0, 5000.0, "ms"),
            n("analysis.idleRpmLo", "Idle from", "סרק מ-", 200.0, 1500.0, "rpm"), n("analysis.idleRpmHi", "Idle to", "סרק עד", 400.0, 2000.0, "rpm"), n("analysis.idleSpeedMax", "Standing below", "עומד מתחת ל-", 0.0, 5.0, "km/h"),
            n("analysis.warmC", "Warm from", "חם מ-", 0.0, 120.0, "°C"), n("analysis.fuelMin", "Raw fuel above", "דלק גולמי מעל", 0.0, 1000.0), n("analysis.matchRpm", "Gears compared within", "השוואת הילוכים בתוך", 1.0, 200.0, "rpm"),
            n("analysis.rpmStep", "Rpm curve step", "צעד עקומת סל\"ד", 10.0, 500.0, "rpm"),
            n("analysis.pullLoadLo", "Gentle pull: load from", "האצה עדינה: עומס מ-", 0.0, 10.0), n("analysis.pullLoadHi", "Gentle pull: load to", "האצה עדינה: עומס עד", 0.0, 10.0),
            n("analysis.lightLoadLo", "Light pedal: load from", "דוושה קלה: עומס מ-", 0.0, 10.0), n("analysis.lightLoadHi", "Light pedal: load to", "דוושה קלה: עומס עד", 0.0, 10.0),
            i("analysis.minWindows", "Fewest windows for a result", "מינימום חלונות לתוצאה", 1.0, 100.0), i("analysis.resamples", "Resamples for a range", "דגימות חוזרות לטווח", 100.0, 20000.0),
            n("analysis.rangePercent", "Range shown", "טווח מוצג", 50.0, 99.0, "%"), n("analysis.spikeTimes", "A knock stands out by", "נקישה בולטת פי", 2.0, 50.0, "×"),
            n("analysis.spikeWidthS", "A knock is shorter than", "נקישה קצרה מ-", 0.02, 2.0, "s"), n("analysis.markerBeforeS", "Before a mark", "לפני סימון", 1.0, 120.0, "s"), n("analysis.markerAfterS", "After a mark", "אחרי סימון", 0.0, 120.0, "s"),
            n("analysis.heatHzMax", "Heat map up to", "מפת חום עד", 20.0, 400.0, "Hz"), n("analysis.roughRoad", "Rough road above", "כביש משובש מעל", 0.1, 10.0, "m/s²"),
        ),
        T2("Export", "ייצוא") to listOf(
            n("export.partMb", "Largest part", "חלק מרבי", 1.0, 500.0, "MB"), n("export.chunkS", "Cut free recording every", "חיתוך הקלטה חופשית כל", 10.0, 600.0, "s"),
            s("export.sound", "Include sound", "כולל קול"), s("export.recording", "Include the car's recording", "כולל הקלטת הרכב"),
        ),
    )
    val all get() = sections.flatMap { it.second }
}
