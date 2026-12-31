package shake.app

import android.content.ClipData
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.MediaStore
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.ui.platform.LocalContext
import androidx.core.content.FileProvider
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import shake.core.ExportResult
import shake.core.Exporter
import shake.core.T2
import java.io.File

@Composable fun ExportScreen(nav: Nav, id: String) {
    val app = LocalApp.current; val store = app.store; val c = LocalContext.current
    val cfg = store.config.export
    val out = remember { File(c.cacheDir, "export").apply { mkdirs() } }
    var sound by remember { mutableStateOf(cfg.sound) }; var car by remember { mutableStateOf(cfg.recording) }
    var done by remember { mutableStateOf<ExportResult?>(null) }
    var saved by remember { mutableStateOf<T2?>(null) }
    val scope = rememberCoroutineScope()
    val info = store.row(id)?.info
    fun make() { done = null; saved = null
        store.work(id, T2("Packing", "אורז")) { say -> val d = store.dir(id); done = Exporter(d, store.config, out, store.diary, store.photos, sound, car, say).run() } }
    val d = done
    Page(t("Export", "ייצוא"), nav::back, bottom = { if (d == null) Main(t("Make the package", "צור את החבילה"), store.working == null) { make() } else Main(t("Share", "שתף") + " · " + ltr("${d.parts.size}")) { share(c, d.parts) } }) {
        WorkingCard(store, id)
        if (d == null) {
            Card { Text(t("What goes in", "מה נכנס"), style = Type.head)
                Body(t("Raw sensors, tests, marks, time checks, settings, results, diary entries that belong to it.", "חיישנים גולמיים, בדיקות, סימונים, בדיקות זמן, הגדרות, תוצאות, רשומות יומן ששייכות."))
                Toggle(t("The car's recording", "הקלטת הרכב"), car && info?.cars?.isNotEmpty() == true, if (info?.cars?.isEmpty() == true) t("There is none in this session", "אין כזו במפגש הזה") else t("The car's number is blanked in it", "מספר השלדה מוסתר בה")) { car = it }
                Toggle(t("Sound", "קול"), sound && info?.sounds?.isNotEmpty() == true, if (info?.sounds?.isEmpty() == true) t("There is none in this session", "אין כזה במפגש הזה") else t("In parts of its own", "בחלקים נפרדים")) { sound = it } }
            Soft(t("Zip files of at most ", "קובצי zip של עד ") + num(cfg.partMb, 0) + " MB" + t(" each, cut between tests; each opens by itself.", " כל אחד, חתוכים בין בדיקות; כל אחד נפתח לבד."))
        } else {
            Check(Mood.READY, t("The car's number", "מספר השלדה"), t("Not in any part: every file was searched", "לא נמצא באף חלק: כל קובץ נסרק"), if (d.blanked.frames > 0) ltr("${d.blanked.frames}") + t(" frames that carried it were blanked in the copy; the phone's own file is untouched.", " הודעות שנשאו אותו הוסתרו בעותק; הקובץ שבטלפון לא השתנה.") else t("No frame carried it.", "אף הודעה לא נשאה אותו."))
            for ((k, p) in d.info.withIndex()) Card { Pair(ltr(p.file), megabytes(p.bytes), true); Soft(ltr(p.holds.joinToString(", "))); Other(t("Share this part", "שתף חלק זה")) { share(c, listOf(d.parts[k])) } }
            Other(t("Save all to Downloads", "שמור הכול בהורדות"), Modifier.fillMaxWidth()) { scope.launch { val n = withContext(Dispatchers.IO) { download(c, d.parts) }; saved = T2("$n files saved to Downloads/Shake Logger", "$n קבצים נשמרו ב-Downloads/Shake Logger") } }
            saved?.let { Body(t(it)) }
            Soft(t("The PC tool tools/shake_report.py opens the parts and draws the results again.", "הכלי למחשב tools/shake_report.py פותח את החלקים ומצייר שוב את התוצאות."))
        }
    }
}
internal fun share(c: Context, files: List<File>) {
    val u = ArrayList(files.map { FileProvider.getUriForFile(c, c.packageName + ".files", it) })
    val i = (if (u.size == 1) Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, u[0]) else Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, u)).setType("application/zip").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    // Without this the apps in the list may not read the files.
    i.clipData = ClipData.newRawUri("", u[0]).apply { for (x in u.drop(1)) addItem(ClipData.Item(x)) }
    c.startActivity(Intent.createChooser(i, null))
}
internal fun download(c: Context, files: List<File>): Int = files.count { f ->
    try {
        val v = ContentValues().apply { put(MediaStore.Downloads.DISPLAY_NAME, f.name); put(MediaStore.Downloads.MIME_TYPE, "application/zip"); put(MediaStore.Downloads.RELATIVE_PATH, "Download/Shake Logger"); put(MediaStore.Downloads.IS_PENDING, 1) }
        val u: Uri = c.contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v) ?: return@count false
        c.contentResolver.openOutputStream(u)!!.use { o -> f.inputStream().use { it.copyTo(o) } }
        c.contentResolver.update(u, ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }, null, null)
        true
    } catch (_: Exception) { false }
}
