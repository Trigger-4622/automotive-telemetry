package shake.app

import android.graphics.BitmapFactory
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import shake.core.DiaryBook
import shake.core.DiaryEntry
import java.io.File
import java.util.Locale

@Composable fun DiaryScreen(nav: Nav) {
    val store = LocalApp.current.store; val d = store.diary
    val drives = store.sessions.filter { it.worked && !it.info.demo }
    val tanks = rememberWork(d, drives.size) { DiaryBook.tanks(d, drives.mapNotNull { store.summary(it.dir.id)?.usage }) } ?: emptyList()
    Page(t("Diary", "יומן"), nav::back) {
        Head(t("Write down", "רשום"))
        Choices { for (k in DiaryBook.kinds) Choice(t(k.name), false) { nav.go(To.DiaryEntry(0, k.key)) } }
        if (tanks.isNotEmpty()) Card { Text(t("Tank by tank", "מכל אחרי מכל"), style = Type.head)
            for (k in tanks.reversed().take(8)) { Pair(day(k.wallMs, false), num(k.perHundred) + " " + t("l/100 km", "ל'/100 ק\"מ")); if (!k.ratio.isNaN()) Soft(t("pumped for each litre the car counted: ", "תודלק על כל ליטר שהרכב ספר: ") + num(k.ratio, 2) + " · " + num(k.drivenRecorded, 0) + " " + unit("km") + t(" recorded", " הוקלטו")) }
            Soft(t("A change in that ratio is a separate check on rich running.", "שינוי ביחס הזה הוא בדיקה נפרדת לתערובת עשירה.")) }
        if (d.entries.isEmpty()) Body(t("Nothing written yet.", "עוד לא נרשם דבר."))
        for (e in d.entries.sortedByDescending { it.wallMs }) { val k = DiaryBook.kind(e.kind); Tile(t(k.name) + if (e.title.isEmpty()) "" else ": " + e.title, listOf(day(e.wallMs, false), if (e.km.isNaN()) "" else whole(e.km) + " " + unit("km"), k.fields.mapNotNull { (f, n) -> e.values[f]?.takeIf { it.isNotBlank() }?.let { v -> val name = t(n); name.substringBefore(", ").substringBefore(" (") + ": " + v + if (", " in name) " " + name.substringAfter(", ") else "" } }.joinToString(", "), e.text, if (e.photos.isEmpty()) "" else ltr("${e.photos.size}") + t(" photos", " תמונות")).filter { it.isNotBlank() }.joinToString(" · ")) { nav.go(To.DiaryEntry(e.id, e.kind)) } }
    }
}
@Composable fun DiaryEntryScreen(nav: Nav, id: Long, kind: String) {
    val store = LocalApp.current.store; val c = LocalContext.current
    val e = store.diary.entries.firstOrNull { it.id == id }
    val k = DiaryBook.kind(kind)
    val wall = remember { e?.wallMs ?: System.currentTimeMillis() }
    var title by remember { mutableStateOf(e?.title ?: "") }; var text by remember { mutableStateOf(e?.text ?: "") }; var km by remember { mutableStateOf(e?.km?.takeIf { !it.isNaN() }?.let { "%.0f".format(Locale.ROOT, it) } ?: "") }
    val v = remember { mutableStateMapOf<String, String>().apply { e?.values?.let { putAll(it) } } }
    val photos = remember { mutableStateListOf<String>().apply { e?.photos?.let { addAll(it) } } }
    val near = remember { mutableStateListOf<String>().apply { if (e != null) addAll(e.sessions) else store.sessions.firstOrNull { !it.info.demo && it.info.kind != "replay" && System.currentTimeMillis() - it.info.startWallMs < 86_400_000 }?.let { add(it.dir.id) } } }
    fun keep(u: Uri) { val f = File(store.photos, "photo_${System.currentTimeMillis()}.jpg"); try { c.contentResolver.openInputStream(u)?.use { i -> save(i.readBytes(), f) }; if (f.length() > 0) photos.add(f.name) } catch (_: Exception) { f.delete() } }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.PickVisualMedia()) { u -> if (u != null) keep(u) }
    var shot by remember { mutableStateOf<Uri?>(null) }
    val take = rememberLauncherForActivityResult(ActivityResultContracts.TakePicture()) { ok -> if (ok) shot?.let { keep(it) }; File(c.cacheDir, "export/shot.jpg").delete() }
    Page(t(k.name), nav::back, bottom = { Main(t("Save", "שמור")) {
        val n = DiaryEntry(e?.id ?: System.currentTimeMillis(), wall, kind, km.replace(",", "").toDoubleOrNull() ?: Double.NaN, title.trim(), text.trim(), v.filterValues { it.isNotBlank() }, photos.toList(), near.toList())
        store.set(store.diary.copy(entries = store.diary.entries.filter { it.id != n.id } + n)); nav.back()
    } }) {
        Soft(day(wall))
        if (kind != "fuel") Field(t("Title", "כותרת"), title) { title = it }
        Field(t("Mileage", "קילומטראז'"), km, number = true) { km = it }
        for ((f, n) in k.fields) Field(t(n), v[f] ?: "", number = f.startsWith("gap") || f.startsWith("compression") || f.startsWith("leak") || f == "litres") { v[f] = it }
        Field(t("Notes", "הערות"), text, lines = 3) { text = it }
        for (p in photos.toList()) Card { val b = rememberWork(p) { Found(BitmapFactory.decodeFile(File(store.photos, p).path, BitmapFactory.Options().apply { inSampleSize = 4 })) }?.it; if (b != null) Image(b.asImageBitmap(), p, Modifier.fillMaxWidth().heightIn(max = 260.dp), contentScale = ContentScale.Fit); Other(t("Remove the photo", "הסר את התמונה")) { photos.remove(p) } }
        Choices { Choice(t("Take a photo", "צלם"), false) { val f = File(c.cacheDir, "export/shot.jpg").apply { parentFile?.mkdirs() }; val u = androidx.core.content.FileProvider.getUriForFile(c, c.packageName + ".files", f); shot = u; try { take.launch(u) } catch (_: Exception) {} }; Choice(t("Pick a photo", "בחר תמונה"), false) { pick.launch(PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)) } }
        val list = store.sessions.filter { !it.info.demo && it.info.kind != "replay" }.take(6)
        if (list.isNotEmpty()) { Head(t("Belongs to", "שייך ל")); Choices { for (s in list) Choice(s.info.title.ifEmpty { day(s.info.startWallMs) }, s.dir.id in near) { if (!near.remove(s.dir.id)) near.add(s.dir.id) } } }
        if (e != null) { var sure by remember { mutableStateOf(false) }; Other(if (sure) t("Press again to delete it for good", "לחץ שוב כדי למחוק לתמיד") else t("Delete", "מחק"), Modifier.fillMaxWidth()) { if (sure) { for (p in e.photos) File(store.photos, p).delete(); store.set(store.diary.copy(entries = store.diary.entries.filter { it.id != e.id })); nav.back() } else sure = true } }
    }
}
/** A photo is kept without where and with what it was taken; one that is no JPEG is made one. */
internal fun save(b: ByteArray, to: File) {
    val jpeg = b.size > 3 && b[0] == 0xFF.toByte() && b[1] == 0xD8.toByte()
    // The turn a camera notes beside the picture goes with the rest of the notes: it is put into the picture first.
    val turn = if (jpeg) try { android.media.ExifInterface(b.inputStream()).getAttributeInt(android.media.ExifInterface.TAG_ORIENTATION, 1) } catch (_: Exception) { 1 } else 1
    val deg = when (turn) { 3 -> 180f; 6 -> 90f; 8 -> 270f; else -> 0f }
    val out = if (jpeg && deg == 0f && b.size < 6_000_000) shake.core.Jpeg.bare(b) else {
        val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }; BitmapFactory.decodeByteArray(b, 0, b.size, o)
        var k = 1; while (maxOf(o.outWidth, o.outHeight) / k > 3000) k *= 2
        val m = BitmapFactory.decodeByteArray(b, 0, b.size, BitmapFactory.Options().apply { inSampleSize = k }) ?: return
        val r = if (deg == 0f) m else android.graphics.Bitmap.createBitmap(m, 0, 0, m.width, m.height, android.graphics.Matrix().apply { postRotate(deg) }, true)
        java.io.ByteArrayOutputStream().also { r.compress(android.graphics.Bitmap.CompressFormat.JPEG, 88, it) }.toByteArray()
    }
    to.writeBytes(out)
}
