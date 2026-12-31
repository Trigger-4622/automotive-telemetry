package shake.app

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.RoundRect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import shake.core.HeatMap
import java.util.Locale
import kotlin.math.floor
import kotlin.math.log10
import kotlin.math.pow

/*
 * Charts read left to right in both languages, as their axes do. One scale each; the numbers behind every one
 * are in the text or the list below it.
 */

private fun step(range: Double, about: Int): Double { if (range <= 0 || range.isNaN()) return 1.0; val r = range / about; val p = 10.0.pow(floor(log10(r))); return p * when { r / p < 1.5 -> 1.0; r / p < 3.5 -> 2.0; r / p < 7.5 -> 5.0; else -> 10.0 } }
private fun text(v: Double, step: Double) = "%.${if (step >= 1) 0 else (-floor(log10(step) + 1e-9)).toInt().coerceIn(1, 5)}f".format(Locale.ROOT, v)

/** The plot's own place, its axes and the way from values to pixels. */
private class Plot(val s: DrawScope, val m: TextMeasurer, val l: Look, val x0: Double, val x1: Double, val y0: Double, val y1: Double, left: Float, bottom: Float, top: Float, right: Float) {
    val style = TextStyle(fontSize = 12.sp, color = l.soft)
    fun Dp.toPx() = value * s.density
    val area = Rect(left, top, s.size.width - right, s.size.height - bottom)
    fun x(v: Double) = (area.left + (v - x0) / (x1 - x0) * area.width).toFloat()
    fun y(v: Double) = (area.bottom - (v - y0) / (y1 - y0) * area.height).toFloat()
    fun label(t: String, at: Offset, ax: Float = 0f, ay: Float = 0f, style: TextStyle = this.style, inside: Boolean = false) = with(s) {
        val r = m.measure(t, style, maxLines = 1)
        var p = Offset(at.x - r.size.width * ax, at.y - r.size.height * ay)
        p = Offset(p.x.coerceIn(0f, maxOf(0f, size.width - r.size.width)), p.y.coerceIn(0f, maxOf(0f, size.height - r.size.height)))
        if (inside) drawRoundRect(l.card.copy(alpha = 0.8f), Offset(p.x - 3, p.y), Size(r.size.width + 6f, r.size.height.toFloat()), CornerRadius(4f))
        drawText(r, topLeft = p)
        r.size
    }
    fun ys(about: Int = 4) = with(s) { val st = step(y1 - y0, about); var v = kotlin.math.ceil(y0 / st) * st; while (v <= y1 + 1e-9) { val p = y(v); drawLine(l.line, Offset(area.left, p), Offset(area.right, p), 1f); label(text(v, st), Offset(area.left - 6.dp.toPx(), p), 1f, 0.5f); v += st } }
    fun xs(about: Int) = with(s) { val st = step(x1 - x0, about); var v = kotlin.math.ceil(x0 / st) * st; while (v <= x1 + 1e-9) { label(text(v, st), Offset(x(v), area.bottom + 4.dp.toPx()), 0.5f, 0f); v += st } }
}
private fun DrawScope.plot(m: TextMeasurer, l: Look, x0: Double, x1: Double, y0: Double, y1: Double, block: Plot.() -> Unit) {
    val st = step(y1 - y0, 4); val w = maxOf(m.measure(text(y1, st), TextStyle(fontSize = 12.sp)).size.width, m.measure(text(y0, st), TextStyle(fontSize = 12.sp)).size.width)
    val h = m.measure("0", TextStyle(fontSize = 12.sp)).size.height
    Plot(this, m, l, x0, x1, y0, y1, w + 10.dp.toPx(), h + 8.dp.toPx(), h * 0.6f, 10.dp.toPx()).block()
}
@Composable private fun Ltr(content: @Composable () -> Unit) = CompositionLocalProvider(LocalLayoutDirection provides LayoutDirection.Ltr, content = content)

@OptIn(ExperimentalLayoutApi::class)
@Composable fun Legend(items: List<Pair<Color, String>>) = FlowRow(horizontalArrangement = Arrangement.spacedBy(16.dp)) {
    for ((c, n) in items) Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) { Canvas(Modifier.size(12.dp)) { drawRoundRect(c, cornerRadius = CornerRadius(3.dp.toPx())) }; Text(n, style = Type.small, color = LocalLook.current.soft) }
}

/** A size with its range and the noise floor beside it. */
class Column1(val name: String, val size: Double, val lo: Double, val hi: Double, val floor: Double)
@Composable fun Columns(items: List<Column1>, color: Color, chosen: Int, about: String, choose: (Int) -> Unit) = Ltr {
    val l = LocalLook.current; val m = rememberTextMeasurer()
    val top = items.maxOf { maxOf(it.hi.let { h -> if (h.isNaN()) 0.0 else h }, it.size, it.floor.let { f -> if (f.isNaN()) 0.0 else f }) }.coerceAtLeast(1e-6) * 1.12
    Canvas(Modifier.fillMaxWidth().height(190.dp).semantics { contentDescription = about }.pointerInput(items) { detectTapGestures { p -> choose((p.x / size.width * items.size).toInt().coerceIn(0, items.size - 1)) } }) {
        plot(m, l, 0.0, items.size.toDouble(), 0.0, top) {
            ys()
            val w = minOf(56.dp.toPx(), area.width / items.size * 0.62f)
            for ((i, c) in items.withIndex()) {
                val cx = x(i + 0.5); val r = 4.dp.toPx(); val y = y(c.size)
                val p = Path().apply { addRoundRect(RoundRect(cx - w / 2, y, cx + w / 2, area.bottom, CornerRadius(r), CornerRadius(r), CornerRadius.Zero, CornerRadius.Zero)) }
                drawPath(p, if (chosen < 0 || chosen == i) color else color.copy(alpha = 0.45f))
                if (!c.floor.isNaN()) drawLine(l.ink, Offset(cx - w / 2 - 4, y(c.floor)), Offset(cx + w / 2 + 4, y(c.floor)), 2f, pathEffect = PathEffect.dashPathEffect(floatArrayOf(8f, 6f)))
                if (!c.lo.isNaN() && !c.hi.isNaN()) { val s = 2.dp.toPx(); drawLine(l.ink, Offset(cx, y(c.lo)), Offset(cx, y(c.hi)), s); for (v in listOf(c.lo, c.hi)) drawLine(l.ink, Offset(cx - 7.dp.toPx(), y(v)), Offset(cx + 7.dp.toPx(), y(v)), s) }
                label(c.name, Offset(cx, area.bottom + 4.dp.toPx()), 0.5f, 0f, style.copy(color = l.ink, fontSize = 14.sp))
            }
        }
    }
}
private fun Plot.drawPath(p: Path, c: Color) = with(s) { drawPath(p, c) }
private fun Plot.drawLine(c: Color, a: Offset, b: Offset, w: Float, pathEffect: PathEffect? = null) = with(s) { drawLine(c, a, b, w, StrokeCap.Butt, pathEffect) }

class Series(val name: String, val color: Color, val x: List<Double>, val y: List<Double>, val lo: List<Double> = emptyList(), val hi: List<Double> = emptyList())
/** Lines with their ranges; a tap reads the nearest place off all of them. */
@Composable fun Lines(series: List<Series>, xUnit: String, yUnit: String, about: String, digits: Int = 3, height: Int = 220, zero: Boolean = true) {
    val l = LocalLook.current; val m = rememberTextMeasurer()
    var at by remember(series) { mutableStateOf(Double.NaN) }
    val xs = series.flatMap { it.x }; if (xs.isEmpty()) return
    val ys = series.flatMap { s -> s.y + s.hi + s.lo }.filter { !it.isNaN() }; if (ys.isEmpty()) return
    val x0 = xs.min(); val x1 = xs.max().let { if (it > x0) it else x0 + 1 }
    val y1 = ys.max().let { if (it > 0) it * 1.1 else 1.0 }; val y0 = if (zero) minOf(0.0, ys.min() * 1.1) else ys.min() - (y1 - ys.min()) * 0.1
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        if (series.size > 1) Legend(series.map { it.color to it.name })
        Ltr { Canvas(Modifier.fillMaxWidth().height(height.dp).semantics { contentDescription = about }.pointerInput(series) { detectTapGestures { p -> at = x0 + (p.x / size.width).toDouble().coerceIn(0.0, 1.0) * (x1 - x0) } }) {
            plot(m, l, x0, x1, y0, y1) {
                ys(); xs(5)
                for (s in series) {
                    val ok = s.x.indices.filter { !s.y[it].isNaN() }
                    if (s.lo.size == s.x.size && s.hi.size == s.x.size && ok.size > 1) { val p = Path(); val b = ok.filter { !s.hi[it].isNaN() && !s.lo[it].isNaN() }; for ((k, i) in b.withIndex()) if (k == 0) p.moveTo(x(s.x[i]), y(s.hi[i])) else p.lineTo(x(s.x[i]), y(s.hi[i])); for (i in b.reversed()) p.lineTo(x(s.x[i]), y(s.lo[i])); if (b.size > 1) { p.close(); drawPath(p, s.color.copy(alpha = 0.22f)) } }
                    val p = Path(); for ((k, i) in ok.withIndex()) if (k == 0) p.moveTo(x(s.x[i]), y(s.y[i])) else p.lineTo(x(s.x[i]), y(s.y[i]))
                    with(this.s) { drawPath(p, s.color, style = Stroke(2.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round)); if (ok.size < 40) for (i in ok) { drawCircle(l.card, 5.5.dp.toPx(), Offset(x(s.x[i]), y(s.y[i]))); drawCircle(s.color, 4.dp.toPx(), Offset(x(s.x[i]), y(s.y[i]))) } }
                }
                if (!at.isNaN()) drawLine(l.ink, Offset(x(at), area.top), Offset(x(at), area.bottom), 1.5f)
            }
        } }
        if (!at.isNaN()) Text(series.mapNotNull { s -> val i = s.x.indices.filter { !s.y[it].isNaN() }.minByOrNull { kotlin.math.abs(s.x[it] - at) } ?: return@mapNotNull null
            (if (series.size > 1) s.name + ": " else "") + num(s.y[i], digits) + " " + unit(yUnit) + (if (s.lo.size == s.x.size && !s.lo[i].isNaN()) " (" + ltr("%.${digits}f – %.${digits}f".format(Locale.ROOT, s.lo[i], s.hi[i])) + ")" else "") + t(" at ", " ב-") + num(s.x[i], if (x1 - x0 > 50) 0 else 1) + " " + unit(xUnit) }.joinToString("\n"), style = Type.small)
        else Soft(yUnit(xUnit, yUnit))
    }
}
@Composable private fun yUnit(x: String, y: String) = t("${unit(y)} against ${unit(x)}. Tap to read it.", "${unit(y)} מול ${unit(x)}. הקש כדי לקרוא.")

/** How strong the shake is at every frequency and engine speed, with the lines the engine and the wheels draw. */
@Composable fun Heat(h: HeatMap, orders: List<Double>, about: String) {
    val l = LocalLook.current; val m = rememberTextMeasurer()
    var pick by remember(h) { mutableStateOf<Pair<Int, Int>?>(null) }
    val top = remember(h) { h.size.flatMap { it }.filter { !it.isNaN() && it > 0 }.sorted().let { if (it.isEmpty()) 1.0 else it[(it.size * 0.995).toInt().coerceAtMost(it.size - 1)] } }
    val low = if (l.dark) Color(0xFF111C24) else Color(0xFFE6F3F6); val mid = if (l.dark) Color(0xFF0E6E82) else Color(0xFF4FA9BA); val high = if (l.dark) Color(0xFFB8F6FF) else Color(0xFF00313A)
    fun shade(v: Double): Color { val f = kotlin.math.sqrt((v / top).coerceIn(0.0, 1.0)).toFloat(); return if (f < 0.6f) lerp(low, mid, f / 0.6f) else lerp(mid, high, (f - 0.6f) / 0.4f) }
    if (h.rpms.isEmpty()) return
    val x0 = h.rpms.first() - h.rpmStep / 2; val x1 = h.rpms.last() + h.rpmStep / 2; val y1 = h.hz * h.hzStep
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Ltr { Canvas(Modifier.fillMaxWidth().height(300.dp).semantics { contentDescription = about }.pointerInput(h) { detectTapGestures { p -> val i = (p.x / size.width * h.rpms.size).toInt().coerceIn(0, h.rpms.size - 1); val j = ((1 - p.y / size.height) * h.hz).toInt().coerceIn(0, h.hz - 1); pick = i to j } }) {
            plot(m, l, x0, x1, 0.0, y1) {
                with(s) { clipRect(area.left, area.top, area.right, area.bottom) {
                    for ((i, r) in h.rpms.withIndex()) for (j in 0 until h.hz) { val v = h.size.getOrNull(i)?.getOrNull(j) ?: continue; if (v.isNaN()) continue
                        val a = x(r - h.rpmStep / 2); val b = y((j + 1) * h.hzStep); drawRect(shade(v), Offset(a, b), Size(x(r + h.rpmStep / 2) - a + 0.5f, y(j * h.hzStep) - b + 0.5f)) }
                    for (o in orders) drawLine(l.ink.copy(alpha = 0.85f), Offset(x(x0), y(x0 / 60 * o)), Offset(x(x1), y(x1 / 60 * o)), 1.5.dp.toPx())
                    val w = h.rpms.indices.filter { (h.wheelHz.getOrNull(it) ?: Double.NaN).let { v -> !v.isNaN() && v > 0 } }
                    for (k in 1..2) for (q in 1 until w.size) drawLine(l.warn, Offset(x(h.rpms[w[q - 1]]), y(k * h.wheelHz[w[q - 1]])), Offset(x(h.rpms[w[q]]), y(k * h.wheelHz[w[q]])), 1.5.dp.toPx(), pathEffect = PathEffect.dashPathEffect(floatArrayOf(12f, 8f)))
                } }
                xs(5); ys(5)
                for (o in orders) { val hz = x1 / 60 * o; if (hz < y1) label(text(o, if (o % 1.0 == 0.0) 1.0 else 0.1), Offset(area.right - 4.dp.toPx(), y(hz) - 2), 1f, 1f, style.copy(color = l.ink), true) else label(text(o, if (o % 1.0 == 0.0) 1.0 else 0.1), Offset(x(y1 * 60 / o), area.top + 2), 1.2f, 0f, style.copy(color = l.ink), true) }
            }
        } }
        val p = pick
        if (p != null) Text(num(h.rpms[p.first], 0) + " " + unit("rpm") + ", " + num((p.second + 0.5) * h.hzStep, 0) + " Hz: " + num(h.size[p.first][p.second], 3) + " " + ltr("m/s²") + ", " + num(h.seconds.getOrElse(p.first) { 0.0 }, 0) + " " + unit("s"), style = Type.small)
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) { Soft("0"); Ltr { Canvas(Modifier.weight(1f).height(10.dp)) { for (i in 0 until 60) drawRect(shade(top * (i / 59.0)), Offset(size.width * i / 60, 0f), Size(size.width / 60 + 1, size.height)) } }; Soft(num(top, 3) + " " + ltr("m/s²")) }
        Soft(t("Hz (up) against rpm. Full lines: the engine's orders. Dashed: the wheels, once and twice a turn.", "Hz (למעלה) מול סל\"ד. קווים מלאים: סדרי המנוע. מקווקו: הגלגלים, פעם ופעמיים בסיבוב."))
    }
}

/** A spectrum as an area with its highest places named. */
@Composable fun Spectrum(bin: Double, size: DoubleArray, peaks: List<shake.core.Fft.Peak>, toHz: Double, marks: List<Pair<Double, String>> = emptyList(), about: String, color: Color = LocalLook.current.accent) = Ltr {
    val l = LocalLook.current; val m = rememberTextMeasurer()
    val n = (toHz / bin).toInt().coerceIn(2, size.size)
    val from = (1.5 / bin).toInt().coerceAtMost(n - 1)
    val top = (from until n).maxOf { size[it] }.coerceAtLeast(1e-6) * 1.2
    Canvas(Modifier.fillMaxWidth().height(230.dp).semantics { contentDescription = about }) {
        plot(m, l, 0.0, toHz, 0.0, top) {
            ys(); xs(6)
            for ((hz, name) in marks) if (hz < toHz) { drawLine(l.warn, Offset(x(hz), area.top), Offset(x(hz), area.bottom), 1.dp.toPx(), PathEffect.dashPathEffect(floatArrayOf(8f, 6f))); label(name, Offset(x(hz), area.top), 0.5f, 0f, style.copy(color = l.ink), true) }
            val p = Path(); p.moveTo(x(from * bin), area.bottom)
            // One point a pixel column: the highest of what falls in it.
            val cols = area.width.toInt().coerceAtLeast(2); val line = Path(); var first = true
            for (c in 0 until cols) { val a = (from + (n - from).toLong() * c / cols).toInt(); val b = maxOf(a + 1, (from + (n - from).toLong() * (c + 1) / cols).toInt()); var v = 0.0; for (k in a until minOf(b, n)) v = maxOf(v, size[k]); val q = Offset(x(a * bin), y(v)); p.lineTo(q.x, q.y); if (first) { line.moveTo(q.x, q.y); first = false } else line.lineTo(q.x, q.y) }
            p.lineTo(x((n - 1) * bin), area.bottom); p.close()
            drawPath(p, color.copy(alpha = 0.22f)); with(s) { drawPath(line, color, style = Stroke(1.5.dp.toPx())) }
            for (k in peaks.take(3)) if (k.hz < toHz) label("%.1f Hz".format(Locale.ROOT, k.hz), Offset(x(k.hz), y(k.size) - 3.dp.toPx()), 0.5f, 1f, style.copy(color = l.ink), true)
        }
    }
}

/** How a value went from session to session; the last one is the dot. */
@Composable fun Spark(v: List<Double>, about: String, modifier: Modifier = Modifier) = Ltr {
    val l = LocalLook.current
    Canvas(modifier.height(36.dp).semantics { contentDescription = about }) {
        val a = v.filter { !it.isNaN() }; if (a.size < 2) return@Canvas
        val lo = a.min(); val hi = a.max(); val r = 5.dp.toPx(); val h = size.height - 2 * r
        fun at(i: Int) = Offset(r + (size.width - 2 * r) * i / (a.size - 1), r + h - if (hi > lo) ((a[i] - lo) / (hi - lo) * h).toFloat() else h / 2)
        val p = Path(); for (i in a.indices) if (i == 0) p.moveTo(at(0).x, at(0).y) else p.lineTo(at(i).x, at(i).y)
        drawPath(p, l.soft, style = Stroke(2.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round)); drawCircle(l.accent, 4.5.dp.toPx(), at(a.size - 1))
    }
}

/** A change and its range against no change at all. */
@Composable fun Whisker(change: Double, lo: Double, hi: Double, reach: Double, clear: Boolean) = Ltr {
    val l = LocalLook.current
    Canvas(Modifier.fillMaxWidth().height(28.dp)) {
        fun x(v: Double) = (size.width / 2 + (v / reach).coerceIn(-1.0, 1.0) * size.width / 2 * 0.96).toFloat()
        val y = size.height / 2
        drawLine(l.line, Offset(0f, y), Offset(size.width, y), 1.dp.toPx()); drawLine(l.soft, Offset(size.width / 2, 2f), Offset(size.width / 2, size.height - 2), 1.5.dp.toPx())
        val c = if (clear) l.accent else l.soft
        if (!lo.isNaN() && !hi.isNaN()) { drawLine(c, Offset(x(lo), y), Offset(x(hi), y), 3.dp.toPx(), StrokeCap.Round) }
        drawCircle(l.card, 7.dp.toPx(), Offset(x(change), y)); drawCircle(c, 5.dp.toPx(), Offset(x(change), y))
    }
}

/** The live bars: each order's size now, against the largest seen. */
@Composable fun LiveBars(orders: List<Double>, now: DoubleArray?) {
    val l = LocalLook.current
    val top = remember { doubleArrayOf(0.05) }
    now?.forEach { top[0] = maxOf(top[0] * 0.9995, it) }
    Column(verticalArrangement = Arrangement.spacedBy(14.dp)) {
        for ((i, o) in orders.withIndex()) { val v = now?.getOrNull(i) ?: Double.NaN
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) { Pair(t("Order ", "סדר ") + ltr(if (o % 1 == 0.0) "%.0f".format(o) else "$o"), num(v, 3) + " " + ltr("m/s²"), true); Bar(if (v.isNaN()) 0f else (v / top[0]).toFloat(), Modifier.height(22.dp), l.order(i)) } }
    }
}
