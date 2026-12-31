package shake.core

import java.util.Locale

/** One of the five questions, answered in a sentence, with what it rests on. [known] false: it was not recorded. */
class Answer(val key: String, val title: T2, val text: T2, val basis: T2, val known: Boolean)

object Answers {
    private fun n(v: Double, d: Int = 1) = if (v.isNaN()) "-" else "%.${d}f".format(Locale.ROOT, v)
    private fun t(en: String, he: String) = T2(en, he)
    private val NOT = t("Not recorded.", "לא הוקלט.")
    private fun basis(w: Int, s: Double) = t("$w windows, ${n(s, 0)} s", "$w חלונות, ${n(s, 0)} שנ'")

    fun of(r: Results, a: AnalysisConfig): List<Answer> {
        val i = a.orders.indexOf(0.5).coerceAtLeast(0)
        return listOf(gears(r, i, a), pull(r, i, a), marks(r), mounts(r, i, a))
    }

    private fun gears(r: Results, i: Int, a: AnalysisConfig): Answer {
        val title = t("Does it shake more in D and R?", "האם זה רועד יותר ב-D וב-R?")
        val g = r.gears.filter { !it.ac && it.shake.size > i }.groupBy { it.gear }.mapValues { m -> m.value.maxByOrNull { it.windows }!! }
        val rest = listOfNotNull(g["P"], g["N"]); val pulls = listOfNotNull(g["D"], g["R"])
        if (rest.isEmpty() || pulls.isEmpty()) return Answer("gears", title, NOT, basis(0, 0.0), false)
        val all = rest + pulls
        val b = basis(all.sumOf { it.windows }, all.sumOf { it.seconds })
        if (all.any { it.windows < a.minWindows }) return Answer("gears", title, t("Too little of it to say: at least ${a.minWindows} windows in each gear are needed.", "מעט מדי כדי לומר: צריך לפחות ${a.minWindows} חלונות בכל הילוך."), b, false)
        val list = all.joinToString(", ") { "${it.gear} ${n(it.shake[i].size, 3)}${if (it.shake[i].real) "" else "*"}" }
        val x = pulls.map { it.shake[i].size }.average() / rest.map { it.shake[i].size }.average()
        val eng = if (all.all { it.engine != null }) pulls.map { it.engine!!.size }.average() / rest.map { it.engine!!.size }.average() else Double.NaN
        val clear = pulls.minOf { it.shake[i].lo } > rest.maxOf { it.shake[i].hi } && pulls.any { it.shake[i].real }
        val less = pulls.maxOf { it.shake[i].hi } < rest.minOf { it.shake[i].lo }
        val en = (if (clear) "Yes: ${n(x)} times as much." else if (less) "No: less." else "No clear difference.") + " Body shake once every two turns, m/s²: $list." + (if (!eng.isNaN()) " The engine's own unevenness in the same seconds: ${n(eng)} times." else " The engine's own unevenness needs the car's data.") + if (all.any { !it.shake[i].real }) " * no more than the noise." else ""
        val he = (if (clear) "כן: פי ${n(x)}." else if (less) "לא: פחות." else "אין הבדל ברור.") + " רעידת המרכב פעם בשני סיבובים, m/s²: $list." + (if (!eng.isNaN()) " אי-האחידות של המנוע עצמו באותן שניות: פי ${n(eng)}." else " לאי-האחידות של המנוע עצמו נדרשים נתוני הרכב.") + if (all.any { !it.shake[i].real }) " * לא מעל הרעש." else ""
        return Answer("gears", title, t(en, he), b, true)
    }
    private fun pull(r: Results, i: Int, a: AnalysisConfig): Answer {
        val title = t("Does the shake grow more than the surge at 1,400?", "האם הרעידה גדלה יותר מהגל ב-1,400?")
        val c = r.curves.firstOrNull { it.kind == "pull" }?.points?.filter { it.shake.size > i && it.engine != null } ?: emptyList()
        val at = c.filter { it.rpm in 1375.0..1475.0 }; val off = c.filter { it.rpm in 1600.0..1900.0 || it.rpm in 1150.0..1310.0 }
        if (at.isEmpty() || off.isEmpty()) return Answer("pull", title, if (at.isEmpty()) NOT else t("Recorded at 1,400 only: another speed is needed beside it.", "הוקלט רק ב-1,400: צריך גם סל\"ד אחר לידו."), basis(at.sumOf { it.windows }, at.sumOf { it.seconds }), false)
        fun mean(p: List<CurvePoint>, f: (CurvePoint) -> Double) = p.sumOf { f(it) * it.windows } / p.sumOf { it.windows }
        val b0 = mean(at) { it.shake[i].size }; val b1 = mean(off) { it.shake[i].size }; val e0 = mean(at) { it.engine!!.size }; val e1 = mean(off) { it.engine!!.size }
        val body = b0 / b1; val eng = e0 / e1
        val base = basis((at + off).sumOf { it.windows }, (at + off).sumOf { it.seconds })
        if (at.sumOf { it.windows } < a.minWindows || off.sumOf { it.windows } < a.minWindows) return Answer("pull", title, t("Too little of it to say: at least ${a.minWindows} windows at 1,400 and beside it are needed.", "מעט מדי כדי לומר: צריך לפחות ${a.minWindows} חלונות ב-1,400 ולידו."), base, false)
        val more = body > 1.25 * eng; val lessThan = body < 0.8 * eng
        return Answer("pull", title, t("${if (more) "Yes" else if (lessThan) "No, less" else "No, about alike"}. From the speeds beside it to 1,400 rpm the body's shake grows ${n(body)} times (${n(b1, 3)} to ${n(b0, 3)} m/s²), the engine's surge ${n(eng)} times (±${n(e1)} to ±${n(e0)} rpm).",
            "${if (more) "כן" else if (lessThan) "לא, פחות" else "לא, בערך אותו דבר"}. מהסל\"ד שלידו ל-1,400 רעידת המרכב גדלה פי ${n(body)} (${n(b1, 3)} עד ${n(b0, 3)} m/s²), והגל של המנוע פי ${n(eng)} (±${n(e1)} עד ±${n(e0)} סל\"ד)."), base, true)
    }
    private fun marks(r: Results): Answer {
        val title = t("Flutter or single knocks?", "רעד רציף או מכות בודדות?")
        val m = r.markers.filter { it.said != "mistake" }
        if (m.isEmpty()) return Answer("marks", title, t("Nothing was marked.", "לא סומן דבר."), t("0 marks", "0 סימונים"), false)
        fun c(k: String) = m.count { it.kind == k }
        val en = listOf("steady" to "a steady flutter", "knock" to "single knocks", "both" to "both at once", "unclear" to "unclear").filter { c(it.first) > 0 }.joinToString(", ") { "${c(it.first)} ${it.second}" }
        val he = listOf("steady" to "רעד רציף", "knock" to "מכות בודדות", "both" to "שניהם יחד", "unclear" to "לא ברור").filter { c(it.first) > 0 }.joinToString(", ") { "${c(it.first)} ${it.second}" }
        return Answer("marks", title, t("Of ${m.size} marks: $en.", "מתוך ${m.size} סימונים: $he."), t("${m.size} marks", "${m.size} סימונים"), true)
    }
    private fun mounts(r: Results, i: Int, a: AnalysisConfig): Answer {
        val title = t("How much gets past the mounts?", "כמה עובר את התושבות?")
        val p = r.curves.firstOrNull { it.kind == "pull" }?.points?.filter { !it.passThrough.isNaN() && it.windows >= a.minWindows } ?: emptyList()
        if (p.size < 2) return Answer("mounts", title, if (r.rpmFrom == "car") NOT else t("Needs the car's data.", "נדרשים נתוני הרכב."), basis(p.sumOf { it.windows }, p.sumOf { it.seconds }), false)
        val hi = p.maxByOrNull { it.passThrough }!!; val lo = p.minByOrNull { it.passThrough }!!
        return Answer("mounts", title, t("For each rpm of the engine's surge the body shakes ${n(hi.passThrough, 4)} m/s² at ${n(hi.rpm, 0)} rpm, the most, and ${n(lo.passThrough, 4)} at ${n(lo.rpm, 0)}, the least. A number to compare after a repair; what a sound mount gives is not known.",
            "על כל סל\"ד של גל במנוע המרכב רועד ${n(hi.passThrough, 4)} m/s² ב-${n(hi.rpm, 0)} סל\"ד, הכי הרבה, ו-${n(lo.passThrough, 4)} ב-${n(lo.rpm, 0)}, הכי מעט. מספר להשוואה אחרי תיקון; לא ידוע מה נותנת תושבת תקינה."), basis(p.sumOf { it.windows }, p.sumOf { it.seconds }), true)
    }
}
