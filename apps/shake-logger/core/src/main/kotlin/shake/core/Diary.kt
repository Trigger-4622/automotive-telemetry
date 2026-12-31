package shake.core

import kotlinx.serialization.Serializable
import java.io.File

/** One note about the car: kept on the phone, and put into an export with the sessions it belongs to. */
@Serializable data class DiaryEntry(
    val id: Long, val wallMs: Long, val kind: String, val km: Double = Double.NaN, val title: String = "", val text: String = "",
    /** What the kind asks for: "gap1", "litres", "compression3"... as typed. */
    val values: Map<String, String> = emptyMap(), val photos: List<String> = emptyList(), val sessions: List<String> = emptyList(),
)
@Serializable data class Diary(val entries: List<DiaryEntry> = emptyList()) {
    /** Repairs since a moment: they go into the next session's description. */
    fun repairsSince(wallMs: Long) = entries.filter { it.kind == "repair" && it.wallMs >= wallMs }.map { listOf(it.title, it.text).filter { t -> t.isNotBlank() }.joinToString(": ") }
}

class DiaryKind(val key: String, val name: T2, val fields: List<Pair<String, T2>>)

object DiaryBook {
    private fun t(en: String, he: String) = T2(en, he)
    val kinds = listOf(
        DiaryKind("plugs", t("Spark plugs", "מצתים"), (1..4).flatMap { listOf("gap$it" to t("Gap $it, mm", "מרווח $it, מ\"מ"), "colour$it" to t("Colour $it", "צבע $it")) }),
        DiaryKind("garage", t("Garage results", "תוצאות מוסך"), (1..4).map { "compression$it" to t("Compression $it", "דחיסה $it") } + (1..4).map { "leak$it" to t("Leak-down $it, %", "דליפה $it, %") } + listOf("clearances" to t("Valve clearances", "מרווחי שסתומים"), "fuelPressure" to t("Fuel pressure", "לחץ דלק"))),
        DiaryKind("repair", t("Repair", "תיקון"), listOf("part" to t("Part", "חלק"), "brand" to t("Brand", "יצרן"), "where" to t("Side or cylinder", "צד או צילינדר"))),
        DiaryKind("fuel", t("Fuel", "דלק"), listOf("litres" to t("Litres", "ליטרים"), "full" to t("Filled to the top (yes or no)", "מולא עד הסוף (כן או לא)"))),
        DiaryKind("oil", t("Oil", "שמן"), listOf("level" to t("Level", "מפלס"), "smell" to t("Smell of fuel", "ריח דלק"))),
        DiaryKind("photo", t("Leaks, mounts, airbox, tyres", "דליפות, תושבות, קופסת אוויר, צמיגים"), listOf("pressures" to t("Tyre pressures", "לחץ אוויר בצמיגים"))),
        DiaryKind("note", t("Note", "הערה"), emptyList()),
    )
    fun kind(k: String) = kinds.firstOrNull { it.key == k } ?: kinds.last()
    fun load(f: File): Diary = try { if (f.exists()) Config.json.decodeFromString(Diary.serializer(), f.readText()) else Diary() } catch (_: Exception) { f.renameTo(File(f.path + ".bad")); Diary() }
    fun save(f: File, d: Diary) = SessionDir.write(f, Config.json.encodeToString(Diary.serializer(), d))

    @Serializable data class Tank(val wallMs: Long, val km: Double, val litres: Double, val perHundred: Double, /** Litres pumped for each litre the car counted per km in the drives recorded meanwhile; 1 = they agree. */ val ratio: Double, val drivenRecorded: Double)
    private fun num(s: String?) = s?.trim()?.replace(',', '.')?.toDoubleOrNull() ?: Double.NaN
    private fun yes(s: String?) = s?.trim()?.lowercase() in setOf("yes", "y", "כן", "1", "true")
    /**
     * From one filling to the top to the next: litres pumped against the car's own fuel count. The car's count is
     * only known for drives that were recorded, so the two are compared per kilometre.
     */
    fun tanks(d: Diary, drives: List<Usage>): List<Tank> {
        val f = d.entries.filter { it.kind == "fuel" && !num(it.values["litres"]).isNaN() && !it.km.isNaN() }.sortedBy { it.km }
        val out = ArrayList<Tank>()
        var last = f.indexOfFirst { yes(it.values["full"]) }
        if (last < 0) return out
        for (i in last + 1 until f.size) if (yes(f[i].values["full"])) {
            val litres = (last + 1..i).sumOf { num(f[it].values["litres"]) }
            val km = f[i].km - f[last].km
            val mine = drives.filter { it.kmFrom >= f[last].km - 1 && it.kmTo <= f[i].km + 1 && it.km > 0.5 }
            val k = mine.sumOf { it.km }
            if (km > 10) out += Tank(f[i].wallMs, f[i].km, litres, 100 * litres / km, if (k > 5) (litres / km) / (mine.sumOf { it.litres } / k) else Double.NaN, k)
            last = i
        }
        return out
    }
}
