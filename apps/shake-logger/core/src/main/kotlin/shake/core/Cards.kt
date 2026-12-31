package shake.core

import java.util.Locale

/** Something measured that bears on an open question. [fits]: what it would go with; never a verdict. */
class Fact(val text: T2, val fits: T2?, val session: String)
class Card(val q: Question, /** Test, and how many seconds of it there are over all sessions. */ val done: List<Pair<TestDef, Double>>, val facts: List<Fact>, val next: TestDef?, val nextWhy: T2)

/** One card for each open question: tests done, what they gave, and the most useful one still missing. */
object Cards {
    private fun n(v: Double, d: Int = 1) = if (v.isNaN()) "-" else "%.${d}f".format(Locale.ROOT, v)
    private fun t(en: String, he: String) = T2(en, he)

    /** @param sessions newest first, as they are listed; made-up ones left out. */
    fun all(sessions: List<Pair<SessionDir, Summary>>, diary: Diary, cfg: Config): List<Card> {
        val secs = HashMap<String, Double>()
        for ((s, _) in sessions) for (g in s.segments()) secs.merge(g.test, g.validS, Double::plus)
        return Questions.all.map { q ->
            val tests = q.tests.mapNotNull { id -> cfg.tests.firstOrNull { it.id == id } }
            val done = tests.filter { (secs[it.id] ?: 0.0) > 0 }.map { it to secs.getValue(it.id) }
            val next = tests.firstOrNull { it.id !in secs }
            val why = when { next == null -> t("all of its tests are recorded; repeat one after a repair", "כל הבדיקות שלה הוקלטו; חזור על אחת אחרי תיקון"); done.isEmpty() -> t("nothing is recorded yet", "עוד לא הוקלט דבר"); else -> t("not recorded yet", "עוד לא הוקלט") }
            Card(q, done, facts(q.id, sessions, diary), next, why)
        }
    }

    private fun facts(id: String, sessions: List<Pair<SessionDir, Summary>>, diary: Diary): List<Fact> {
        val out = ArrayList<Fact>()
        fun <T> newest(get: (Summary) -> T?): Pair<T, String>? { for ((s, x) in sessions) get(x)?.let { return it to s.id }; return null }
        fun line(key: String) = newest { s -> s.report.firstOrNull { it.key == key && it.recorded } }
        fun add(en: String, he: String, s: String, fits: T2? = null) { out += Fact(t(en, he), fits, s) }
        fun note(kind: String, pick: (DiaryEntry) -> Pair<T2, T2?>?) = diary.entries.filter { it.kind == kind }.maxByOrNull { it.wallMs }?.let { e -> pick(e)?.let { out += Fact(it.first, it.second, "") } }
        fun half(g: GearRow) = g.shake.firstOrNull { it.order == 0.5 }
        when (id) {
            "cyl4" -> {
                newest { s -> s.results.gears.filter { it.engine != null && !it.ac }.takeIf { it.isNotEmpty() } }?.let { (g, s) ->
                    val txt = g.joinToString(", ") { "${it.gear} ±${n(it.engine!!.size)}" }
                    add("engine unevenness once every two turns, rpm: $txt", "אי-אחידות המנוע פעם בשני סיבובים, סל\"ד: $txt", s,
                        if (g.size > 1 && g.maxOf { it.engine!!.lo } <= g.minOf { it.engine!!.hi }) t("a cause in the engine itself: the gear changes nothing", "סיבה במנוע עצמו: ההילוך לא משנה") else null)
                }
                newest { it.coast?.takeIf { c -> c.engine != null } }?.let { (c, s) ->
                    val idle = newest { x -> x.results.gears.firstNotNullOfOrNull { it.engine } }?.first?.size ?: Double.NaN
                    add("coasting with no fuel: ±${n(c.engine!!.size)} rpm (idle ±${n(idle)}). At higher revs the same push moves the speed less, so this is a hint only", "גלישה בלי דלק: ±${n(c.engine.size)} סל\"ד (סרק ±${n(idle)}). בסל\"ד גבוה אותה דחיפה מזיזה פחות, לכן זה רמז בלבד", s,
                        if (c.engine.size < 0.35 * idle) t("spark, injector or mixture more than compression", "הצתה, מזרק או תערובת יותר מדחיסה") else t("compression or a valve", "דחיסה או שסתום"))
                }
                val cr = sessions.flatMap { (_, x) -> x.cranks }
                if (cr.isNotEmpty()) {
                    val byCyl = Extras.manyStarts(cr)
                    if (byCyl.isNotEmpty()) { val w = byCyl.minByOrNull { it.value }!!; add("cranking, ${cr.size} starts: cylinder ${w.key} dips ${n(-w.value)} % less than the average", "התנעה, ${cr.size} התנעות: צילינדר ${w.key} שוקע ${n(-w.value)} % פחות מהממוצע", "", if (w.value < -6) t("low compression or a leaking valve there", "דחיסה נמוכה או שסתום דולף שם") else t("compression alike in all", "דחיסה דומה בכולם")) }
                    else { val m = cr.map { c -> c.places.min() }.average(); add("cranking, ${cr.size} starts: the smallest dip is ${n(-m)} % under the average (cylinder unknown)", "התנעה, ${cr.size} התנעות: השקע הקטן נמוך ב-${n(-m)} % מהממוצע (צילינדר לא ידוע)", "", if (m > -4) t("compression alike in all", "דחיסה דומה בכולם") else null) }
                }
                note("garage") { e -> val c = (1..4).mapNotNull { e.values["compression$it"]?.takeIf { v -> v.isNotBlank() } }; if (c.isEmpty()) null else t("garage: compression ${c.joinToString(" / ")}", "מוסך: דחיסה ${c.joinToString(" / ")}") to null }
                note("plugs") { e -> val gaps = (1..4).joinToString(", ") { k -> "$k: " + e.values["gap$k"].orEmpty().ifBlank { "-" } }; t("plug gaps, mm: $gaps", "מרווחי מצתים, מ\"מ: $gaps") to null }
            }
            "shake" -> {
                newest { s -> s.results.gears.filter { !it.ac && half(it) != null }.takeIf { g -> g.any { it.gear == "D" } && g.any { it.gear == "P" } } }?.let { (g, s) ->
                    val d = g.first { it.gear == "D" }; val p = g.first { it.gear == "P" }
                    val body = half(d)!!.size / half(p)!!.size
                    val eng = if (d.engine != null && p.engine != null) d.engine.size / p.engine.size else Double.NaN
                    add("body shake at order 0.5: D is ${n(body)} times P; the engine's own unevenness: ${n(eng)} times", "רעידת מרכב בסדר 0.5: D פי ${n(body)} מ-P; אי-האחידות של המנוע: פי ${n(eng)}", s,
                        if (!half(d)!!.real) t("nothing: the shake in D is no more than the noise", "כלום: הרעידה ב-D לא מעל הרעש") else if (!eng.isNaN() && body > 1.4 * eng) t("the way from engine to body: the mounts", "הדרך מהמנוע למרכב: התושבות") else t("the engine: the body follows it", "המנוע: המרכב הולך אחריו"))
                    if (d.sweepAtSameRpm.isNotEmpty()) add("in P at D's idle speed the body shakes ${n(d.sweepAtSameRpm[0], 3)} m/s², in D ${n(half(d)!!.size, 3)}", "ב-P באותו סל\"ד כמו D המרכב רועד ${n(d.sweepAtSameRpm[0], 3)} m/s², ב-D ${n(half(d)!!.size, 3)}", s, if (d.sweepAtSameRpm[0] > 0.8 * half(d)!!.size) t("the lower idle speed by itself", "הסרק הנמוך עצמו") else t("the load on the mounts in gear", "העומס על התושבות בהילוך"))
                }
                newest { s -> s.results.curves.firstOrNull { it.kind == "pull" && it.points.size > 2 && it.points.any { p -> p.shake.isNotEmpty() } } }?.let { (c, s) ->
                    val top = c.points.filter { it.shake.isNotEmpty() }.maxByOrNull { it.shake[0].size }!!
                    add("gentle pull: most body shake at ${n(top.rpm, 0)} rpm, ${n(top.shake[0].size, 3)} m/s² for ±${n(top.engine?.size ?: Double.NaN)} rpm of the engine's", "האצה עדינה: שיא הרעידה ב-${n(top.rpm, 0)} סל\"ד, ${n(top.shake[0].size, 3)} m/s² על ±${n(top.engine?.size ?: Double.NaN)} סל\"ד של המנוע", s)
                }
                newest { s -> s.engagements.filter { !it.thump.isNaN() }.takeIf { it.size > 1 } }?.let { (e, s) -> val by = e.groupBy { it.to }.mapValues { m -> Stats.median(m.value.map { it.thump }.toDoubleArray()) }; val x = by.entries.joinToString(", ") { "${it.key} ${n(it.value, 2)}" }; add("thump going into gear, m/s²: $x", "מכה בשילוב, m/s²: $x", s) }
                newest { s -> s.results.markers.takeIf { it.isNotEmpty() } }?.let { (m, s) -> val x = m.groupingBy { it.kind }.eachCount().entries.joinToString(", ") { "${it.key} ${it.value}" }; add("what you marked: $x", "מה שסימנת: $x", s) }
                note("repair") { e -> t("last repair: ${e.title}", "תיקון אחרון: ${e.title}") to null }
            }
            "fuelsmell" -> {
                line("trim_idle_warm")?.let { (l, s) -> add("fuel correction at warm idle ${n(l.value)} % (${n(l.seconds, 0)} s)", "תיקון דלק בסרק חם ${n(l.value)} % (${n(l.seconds, 0)} שנ')", s, if (l.value < -5) t("more fuel or less air than the computer reckons with: injector, pressure, vapours, air measurement", "יותר דלק או פחות אוויר ממה שהמחשב מניח: מזרק, לחץ, אדים, מדידת אוויר") else null) }
                line("trim_cruise_warm")?.let { (l, s) -> add("while cruising ${n(l.value)} %", "בשיוט ${n(l.value)} %", s, if (l.value > -4) t("something that weighs most at idle, such as a drip", "דבר שמשפיע בעיקר בסרק, כמו טפטוף") else t("something there at every load", "דבר שקיים בכל עומס")) }
                val tanks = DiaryBook.tanks(diary, sessions.mapNotNull { it.second.usage })
                tanks.lastOrNull { !it.ratio.isNaN() }?.let { add("last tank: ${n(it.ratio, 2)} litres pumped for each the car counted", "מכל אחרון: ${n(it.ratio, 2)} ליטר תודלק על כל ליטר שהרכב ספר", "") }
                note("oil") { e -> t("oil: level ${e.values["level"].orEmpty()}, fuel smell ${e.values["smell"].orEmpty()}", "שמן: מפלס ${e.values["level"].orEmpty()}, ריח דלק ${e.values["smell"].orEmpty()}") to null }
            }
            "firststart" -> for ((s, x) in sessions.take(20)) for (c in x.starts.take(2)) add("start with coolant ${n(c.coolant, 0)} °C: cranked ${n(c.crankS)} s at ${n(c.crankRpm, 0)} rpm, first peak ${n(c.firstPeak, 0)}", "התנעה במי קירור ${n(c.coolant, 0)} מעלות: ${n(c.crankS)} שנ' ב-${n(c.crankRpm, 0)} סל\"ד, שיא ראשון ${n(c.firstPeak, 0)}", s.id)
            "wander" -> {
                for (g in listOf("P", "D")) line("idle_spread_$g")?.let { (l, s) -> val w = line("idle_wander_$g")?.first; add("warm idle in $g wanders over ${n(l.value, 0)} rpm" + (w?.let { ", once every ${n(it.value, 0)} s" } ?: ""), "סרק חם ב-$g נודד על פני ${n(l.value, 0)} סל\"ד" + (w?.let { ", פעם ב-${n(it.value, 0)} שנ'" } ?: ""), s) }
                newest { it.loads.filter { l -> l.what == "compressor" && !l.level.isNaN() }.takeIf { l -> l.size > 1 } }?.let { (l, s) -> val on = l.filter { it.on }.map { it.level }; if (on.isNotEmpty()) add("the compressor moves idle by ${n(Stats.median(on.toDoubleArray()), 0)} rpm (${l.size} times)", "המדחס מזיז את הסרק ב-${n(Stats.median(on.toDoubleArray()), 0)} סל\"ד (${l.size} פעמים)", s, t("load changes: the A/C cycling", "שינויי עומס: המזגן נדלק ונכבה")) }
            }
            "intake" -> { line("intake_over_outside")?.let { (l, s) -> add("intake air ${n(l.value)} °C above the outside air (${n(l.seconds, 0)} s)", "אוויר יניקה ${n(l.value)} מעלות מעל החוץ (${n(l.seconds, 0)} שנ')", s) }; line("intake")?.let { (l, s) -> add("intake air ${n(l.value)} °C above 40 km/h", "אוויר יניקה ${n(l.value)} מעלות מעל 40 קמ\"ש", s) } }
            "braking" -> {
                newest { it.releases.filter { r -> r.braking }.takeIf { r -> r.size > 2 } }?.let { (r, s) -> add("braking, the converter lets go at ${n(Stats.median(r.map { it.speed }.toDoubleArray()), 0)} km/h (${r.size} times)", "בבלימה הממיר משתחרר ב-${n(Stats.median(r.map { it.speed }.toDoubleArray()), 0)} קמ\"ש (${r.size} פעמים)", s, t("the lock-up, if the shake comes there and not down at 10 km/h", "הנעילה, אם הרעידה מופיעה שם ולא ב-10 קמ\"ש")) }
                newest { it.judder.takeIf { j -> j.size > 3 } }?.let { (j, s) -> val turn = Stats.median(j.map { it.turn }.toDoubleArray()); val beside = Stats.median(j.map { it.beside }.toDoubleArray()); add("braking: shake at the wheels' turning ${n(turn, 3)} m/s², beside it ${n(beside, 3)}", "בבלימה: רעידה בקצב הגלגל ${n(turn, 3)} m/s², לידו ${n(beside, 3)}", s, if (turn > 2.5 * beside) t("brakes or tyres: it follows the wheels", "בלמים או צמיגים: זה הולך עם הגלגלים") else t("not the wheels", "לא הגלגלים")) }
            }
        }
        return out
    }
}
