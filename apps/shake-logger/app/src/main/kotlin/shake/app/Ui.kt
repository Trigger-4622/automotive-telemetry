package shake.app

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.material3.LocalTextStyle
import androidx.compose.runtime.remember
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import shake.core.T2
import java.util.Locale

/** The colours: the displays' cyan on near-black, and a light set. The orders' four pass the checks for colour-blind eyes on both grounds. */
class Look(val ground: Color, val card: Color, val line: Color, val ink: Color, val soft: Color, val accent: Color, val onAccent: Color, val good: Color, val warn: Color, val bad: Color, val orders: List<Color>, val dark: Boolean) {
    fun order(i: Int) = orders[i % orders.size]
}
val DARK = Look(Color(0xFF0B0F13), Color(0xFF10161B), Color(0xFF26313A), Color(0xFFE8EEF2), Color(0xFF9DB0BC), Color(0xFF22C6E0), Color(0xFF00222A), Color(0xFF35C46A), Color(0xFFF2B53C), Color(0xFFFF6B5E),
    listOf(Color(0xFF3987E5), Color(0xFF199E70), Color(0xFFC98500), Color(0xFF9085E9)), true)
val LIGHT = Look(Color(0xFFF4F7F9), Color(0xFFFFFFFF), Color(0xFFD5DEE4), Color(0xFF14202A), Color(0xFF50626F), Color(0xFF00798C), Color(0xFFFFFFFF), Color(0xFF12803C), Color(0xFF9A6200), Color(0xFFC2352A),
    listOf(Color(0xFF2A78D6), Color(0xFF1B8F64), Color(0xFFB87800), Color(0xFF6A4CE2)), false)

val LocalLook = compositionLocalOf { DARK }
val LocalHe = compositionLocalOf { false }

@Composable fun t(en: String, he: String) = if (LocalHe.current) he else en
@Composable fun t(x: T2) = x[LocalHe.current]
/** A number keeps its own direction inside Hebrew: its sign stays in front. */
fun ltr(s: String) = "\u2066$s\u2069"
fun num(v: Double, d: Int = 1) = if (v.isNaN()) "–" else ltr("%.${d}f".format(Locale.ROOT, v))
fun whole(v: Double) = if (v.isNaN()) "–" else ltr("%,.0f".format(Locale.ROOT, v))
@Composable fun unit(u: String) = if (!LocalHe.current) u else when (u) { "rpm" -> "סל\"ד"; "km/h" -> "קמ\"ש"; "s" -> "שנ'"; "km" -> "ק\"מ"; "min" -> "דק'"; "samples" -> "דגימות"; "mm" -> "מ\"מ"; "in" -> "אינץ'"; "ms" -> "מ\"ש"; "× floor" -> "× הרצפה"; else -> ltr(u) }
fun clock(s: Double): String { val x = s.toLong().coerceAtLeast(0); return ltr(if (x >= 3600) "%d:%02d:%02d".format(Locale.ROOT, x / 3600, x / 60 % 60, x % 60) else "%d:%02d".format(Locale.ROOT, x / 60, x % 60)) }
fun day(ms: Long, time: Boolean = true): String = ltr(java.time.format.DateTimeFormatter.ofPattern(if (time) "d.M.yyyy HH:mm" else "d.M.yyyy").format(java.time.Instant.ofEpochMilli(ms).atZone(java.time.ZoneId.systemDefault())))
fun megabytes(b: Long) = ltr(if (b < 10_000_000) "%.1f MB".format(Locale.ROOT, b / 1e6) else if (b < 1_000_000_000) "%d MB".format(Locale.ROOT, b / 1_000_000) else "%.1f GB".format(Locale.ROOT, b / 1e9))

@Composable fun ShakeTheme(hebrew: Boolean, dark: Boolean, scale: Double = 1.0, content: @Composable () -> Unit) {
    val l = if (dark) DARK else LIGHT
    val scheme = if (dark) darkColorScheme(primary = l.accent, onPrimary = l.onAccent, background = l.ground, surface = l.card, onBackground = l.ink, onSurface = l.ink, onSurfaceVariant = l.soft, outline = l.line, error = l.bad, surfaceContainer = l.card, surfaceContainerHigh = l.card)
    else lightColorScheme(primary = l.accent, onPrimary = l.onAccent, background = l.ground, surface = l.card, onBackground = l.ink, onSurface = l.ink, onSurfaceVariant = l.soft, outline = l.line, error = l.bad, surfaceContainer = l.card, surfaceContainerHigh = l.card)
    val d = LocalDensity.current
    CompositionLocalProvider(LocalHe provides hebrew, LocalLook provides l, LocalLayoutDirection provides if (hebrew) LayoutDirection.Rtl else LayoutDirection.Ltr, LocalDensity provides Density(d.density, d.fontScale * scale.toFloat())) {
        MaterialTheme(colorScheme = scheme) { Surface(color = l.ground, contentColor = l.ink, modifier = Modifier.fillMaxSize()) { content() } }
    }
}

object Type {
    val title = TextStyle(fontSize = 24.sp, fontWeight = FontWeight.SemiBold, lineHeight = 30.sp)
    val head = TextStyle(fontSize = 18.sp, fontWeight = FontWeight.SemiBold, lineHeight = 24.sp)
    val body = TextStyle(fontSize = 16.sp, lineHeight = 23.sp)
    val small = TextStyle(fontSize = 14.sp, lineHeight = 19.sp)
    val tiny = TextStyle(fontSize = 12.sp, lineHeight = 15.sp)
}

/** Every text goes through here: inside Hebrew a number keeps its sign in front and its unit behind it. */
@Composable fun Text(text: String, modifier: Modifier = Modifier, style: TextStyle = LocalTextStyle.current, color: Color = Color.Unspecified, textAlign: TextAlign? = null, maxLines: Int = Int.MAX_VALUE) {
    val he = LocalHe.current
    androidx.compose.material3.Text(remember(text, he) { if (he) bidi(text) else text }, modifier, color = color, style = style, textAlign = textAlign, maxLines = maxLines)
}
private const val ENDS = " ,.:;…–—·!?\"'•()[]-+*/\n"
/**
 * Hebrew runs right to left, and a line would turn "-0.05 m/s²" into "m/s² 0.05-". Every stretch without a Hebrew letter
 * is therefore set apart as one that runs left to right; a list's items each by themselves, so that the list still runs with the line.
 */
fun bidi(text: String): String {
    val s = text.filter { it != '\u2066' && it != '\u2069' }
    fun he(c: Char) = c in '\u0590'..'\u05FF'
    if (s.none { he(it) }) return if (s.any { it.isLetterOrDigit() }) "\u2066$s\u2069" else s
    val out = StringBuilder(); var i = 0
    fun piece(from: Int, to: Int) {
        var a = from; var b = to
        while (a < b && s[a] in ENDS) { if (s[a] in "-+" && a + 1 < b && s[a + 1].isDigit() && (a == 0 || !he(s[a - 1]))) break; a++ }
        while (b > a && s[b - 1] in ENDS) { if (s[b - 1] == ')' && s.substring(a, b).contains('(') || s[b - 1] == '*' && b - 2 >= a && s[b - 2].isDigit()) break; b-- }
        if ((a until b).none { s[it].isLetterOrDigit() }) { out.append(s, from, to); return }
        out.append(s, from, a).append('\u2066').append(s, a, b).append('\u2069').append(s, b, to)
    }
    while (i < s.length) {
        if (he(s[i])) { out.append(s[i++]); continue }
        var j = i; while (j < s.length && !he(s[j])) j++
        // The items of a list, the two sides of a dot or a colon.
        var p = i; var k = i
        while (k < j - 1) { if (s[k] == '\n' || (s[k] in ",:;·" && s[k + 1] == ' ') || (s[k] == ' ' && s[k + 1] == '(' && s.indexOf(')', k).let { it < 0 || it >= j })) { piece(p, k + 1); p = k + 1 }; k++ }
        piece(p, j); i = j
    }
    return out.toString()
}
@Composable fun Head(text: String, modifier: Modifier = Modifier) = Text(text, modifier.padding(top = 8.dp).semantics { heading() }, style = Type.head)
@Composable fun Body(text: String, modifier: Modifier = Modifier, color: Color = LocalContentColor.current) = Text(text, modifier, style = Type.body, color = color)
@Composable fun Soft(text: String, modifier: Modifier = Modifier) = Text(text, modifier, style = Type.small, color = LocalLook.current.soft)

/** One screen: a title with the way back, what it says, and one main action at the bottom. */
@Composable fun Page(title: String, back: (() -> Unit)? = null, action: @Composable (RowScope.() -> Unit)? = null, bottom: @Composable (ColumnScope.() -> Unit)? = null, scroll: Boolean = true, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxSize().background(LocalLook.current.ground).windowInsetsPadding(WindowInsets.safeDrawing)) {
        Row(Modifier.fillMaxWidth().padding(horizontal = 8.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
            if (back != null) Arrow(back) else Box(Modifier.size(12.dp))
            Text(title, Modifier.weight(1f).padding(horizontal = 4.dp).semantics { heading() }, style = Type.title)
            action?.invoke(this)
        }
        val m = Modifier.weight(1f).fillMaxWidth()
        Column((if (scroll) m.verticalScroll(rememberScrollState()) else m).padding(horizontal = 16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) { content(); Box(Modifier.size(12.dp)) }
        if (bottom != null) Column(Modifier.fillMaxWidth().padding(16.dp, 10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) { bottom() }
    }
}
@Composable private fun Arrow(back: () -> Unit) {
    val l = LocalLook.current; val rtl = LocalHe.current; val name = t("Back", "חזרה")
    androidx.compose.foundation.Canvas(Modifier.clip(CircleShape).clickable(onClick = back).size(48.dp).padding(14.dp).semantics { contentDescription = name }) {
        val s = size; val a = if (rtl) s.width * 0.3f else s.width * 0.7f; val b = if (rtl) s.width * 0.75f else s.width * 0.25f
        val w = 2.5.dp.toPx()
        drawLine(l.ink, androidx.compose.ui.geometry.Offset(a, 0f), androidx.compose.ui.geometry.Offset(b, s.height / 2), w, androidx.compose.ui.graphics.StrokeCap.Round)
        drawLine(l.ink, androidx.compose.ui.geometry.Offset(b, s.height / 2), androidx.compose.ui.geometry.Offset(a, s.height), w, androidx.compose.ui.graphics.StrokeCap.Round)
    }
}

@Composable fun Main(text: String, enabled: Boolean = true, danger: Boolean = false, onClick: () -> Unit) {
    val l = LocalLook.current
    Button(onClick, Modifier.fillMaxWidth().heightIn(min = 60.dp), enabled, RoundedCornerShape(16.dp), ButtonDefaults.buttonColors(containerColor = if (danger) l.bad else l.accent, contentColor = if (danger) Color(0xFF200300) else l.onAccent, disabledContainerColor = l.line, disabledContentColor = l.soft)) { Text(text, style = Type.head, textAlign = TextAlign.Center) }
}
@Composable fun Other(text: String, modifier: Modifier = Modifier, enabled: Boolean = true, onClick: () -> Unit) =
    OutlinedButton(onClick, modifier.heightIn(min = 48.dp), enabled, RoundedCornerShape(14.dp), border = BorderStroke(1.dp, LocalLook.current.line), colors = ButtonDefaults.outlinedButtonColors(contentColor = LocalLook.current.ink)) { Text(text, style = Type.body, textAlign = TextAlign.Center) }

@Composable fun Card(modifier: Modifier = Modifier, onClick: (() -> Unit)? = null, edge: Color? = null, content: @Composable ColumnScope.() -> Unit) {
    val l = LocalLook.current; val shape = RoundedCornerShape(16.dp)
    Surface(modifier.fillMaxWidth().clip(shape).then(if (onClick != null) Modifier.clickable(onClick = onClick) else Modifier), shape, l.card, l.ink, border = BorderStroke(1.dp, edge ?: l.line)) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) { content() }
    }
}
/** A name and its value; under each other where they do not fit side by side. */
@OptIn(ExperimentalLayoutApi::class)
@Composable fun Pair(name: String, value: String, strong: Boolean = false) = FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
    Text(name, Modifier.padding(end = 12.dp), style = Type.body, color = LocalLook.current.soft)
    Text(value, style = if (strong) Type.head else Type.body)
}

enum class Mood { READY, WARN, NONE, BAD }
/** A shape and a word with every colour: never colour alone. */
@Composable fun Badge(m: Mood, word: String? = null) {
    val l = LocalLook.current
    val c = when (m) { Mood.READY -> l.good; Mood.WARN -> l.warn; Mood.BAD -> l.bad; Mood.NONE -> l.soft }
    val w = word ?: when (m) { Mood.READY -> t("Ready", "מוכן"); Mood.WARN -> t("Warning", "אזהרה"); Mood.BAD -> t("Problem", "בעיה"); Mood.NONE -> t("Not available", "לא זמין") }
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        Text(when (m) { Mood.READY -> "✓"; Mood.WARN -> "!"; Mood.BAD -> "✕"; Mood.NONE -> "–" }, style = Type.head, color = c)
        Text(w, style = Type.small, color = l.ink)
    }
}
@OptIn(ExperimentalLayoutApi::class)
@Composable fun Check(m: Mood, name: String, value: String, fix: String = "", action: Pair<String, () -> Unit>? = null) = Card {
    FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalArrangement = Arrangement.spacedBy(4.dp)) { Text(name, Modifier.padding(end = 12.dp), style = Type.head); Badge(m) }
    Body(value)
    if (fix.isNotEmpty()) Soft(fix)
    if (action != null) Other(action.first, onClick = action.second)
}

@Composable fun Choice(text: String, on: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    val l = LocalLook.current; val shape = RoundedCornerShape(12.dp)
    Surface(modifier.clip(shape).clickable(onClick = onClick).semantics { this.contentDescription = text + if (on) " ✓" else "" }, shape, if (on) l.accent else l.card, if (on) l.onAccent else l.ink, border = BorderStroke(1.dp, if (on) l.accent else l.line)) {
        Text((if (on) "✓ " else "") + text, Modifier.padding(14.dp, 11.dp), style = Type.body)
    }
}
@OptIn(ExperimentalLayoutApi::class)
@Composable fun Choices(content: @Composable () -> Unit) = FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) { content() }

@Composable fun Toggle(name: String, on: Boolean, detail: String = "", change: (Boolean) -> Unit) = Row(Modifier.fillMaxWidth().clickable { change(!on) }.padding(vertical = 4.dp), verticalAlignment = Alignment.CenterVertically) {
    Column(Modifier.weight(1f).padding(end = 12.dp)) { Body(name); if (detail.isNotEmpty()) Soft(detail) }
    val l = LocalLook.current
    Switch(on, change, colors = SwitchDefaults.colors(checkedTrackColor = l.accent, checkedThumbColor = l.onAccent, uncheckedTrackColor = l.card, uncheckedThumbColor = l.soft, uncheckedBorderColor = l.soft))
}
@Composable fun Field(name: String, value: String, modifier: Modifier = Modifier, secret: Boolean = false, number: Boolean = false, lines: Int = 1, bad: Boolean = false, left: Boolean = false, change: (String) -> Unit) {
    val l = LocalLook.current
    OutlinedTextField(value, change, modifier.fillMaxWidth(), label = { Text(name) }, singleLine = lines == 1, minLines = lines, isError = bad, textStyle = if (left || number || secret) Type.body.copy(textDirection = androidx.compose.ui.text.style.TextDirection.Ltr) else Type.body,
        visualTransformation = if (secret) PasswordVisualTransformation() else VisualTransformation.None,
        keyboardOptions = androidx.compose.foundation.text.KeyboardOptions(keyboardType = if (number) androidx.compose.ui.text.input.KeyboardType.Decimal else if (secret) androidx.compose.ui.text.input.KeyboardType.Password else androidx.compose.ui.text.input.KeyboardType.Text, autoCorrectEnabled = !(left || secret)),
        colors = OutlinedTextFieldDefaults.colors(focusedBorderColor = l.accent, unfocusedBorderColor = l.line, focusedLabelColor = l.accent, unfocusedLabelColor = l.soft, cursorColor = l.accent))
}
@Composable fun Tile(name: String, detail: String, modifier: Modifier = Modifier, onClick: () -> Unit) = Card(modifier, onClick) { Text(name, style = Type.head); if (detail.isNotEmpty()) Soft(detail) }
@Composable fun Bar(part: Float, modifier: Modifier = Modifier, color: Color = LocalLook.current.accent) = Box(modifier.fillMaxWidth().heightIn(min = 8.dp).clip(CircleShape).background(LocalLook.current.line)) { Box(Modifier.matchParentSize()) { Box(Modifier.fillMaxWidth(part.coerceIn(0f, 1f)).fillMaxHeight().clip(CircleShape).background(color)) } }
