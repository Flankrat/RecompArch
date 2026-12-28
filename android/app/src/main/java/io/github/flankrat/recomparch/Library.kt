// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Process
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import org.json.JSONObject
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The player's game folders, as the desktop hub's (ui/library.h): folders of disc images picked
 * with Android's folder picker (kept with a lasting permission), searched for game
 * files in the background so the game list shows every game in them, installed or not.
 * Installing still copies the game's files into the app. Images seen before (same document,
 * size and time) come from a cache instead of being opened again; files that weren't recognized are looked at
 * again each time (a key may have been added since).
 */
object Library {
    /** One disc image found in a game folder. */
    data class Disc(val uri: Uri, val name: String, val gameId: String, val title: String, val known: Boolean, val art: String,
                    /** The console ("Wii") whose key file has to be added before it can be read, else "" (its ID can be "" then). */
                    val needsKey: String = "")

    /** What a search of the folders found: the games, the files that look like one but aren't one we know,
     *  those that are skipped because reading them ended the app, and those Android didn't let us open. */
    data class Found(val discs: List<Disc> = emptyList(), val unknown: List<Uri> = emptyList(), val crashed: List<Uri> = emptyList(),
                     val locked: List<Uri> = emptyList(),
                     /** Folders inside each other: a file is found once, under the first one. The addresses it has in the others, by folder. */
                     val again: Map<Uri, Map<Uri, Uri>> = emptyMap()) {
        /** That file's address in this folder. */
        fun addressIn(folder: Uri, file: Uri) = again[folder]?.get(file) ?: file
        /** The address a file is found under, from the one it has in any folder. */
        fun foundAs(address: Uri) = again.values.firstNotNullOfOrNull { m -> m.entries.firstOrNull { it.value == address }?.key } ?: address
    }

    private const val PREFS = "library"
    private const val FOLDERS = "folders"
    private const val CACHE = "library_cache.json"
    private const val READING = "library_reading.json"   // the file being read right now (there: the app ended while it was)
    // the kinds of files the installer reads
    private val extensions by lazy { NativeLibrary.gameFileEndings().toSet() }
    // (a file that crashed this version is looked at again by the next one)
    private const val VERSION = BuildConfig.VERSION_NAME + " " + BuildConfig.RECOMP_COMMIT

    /** What Android calls the file the player picked ("" when it doesn't say). */
    fun nameOf(context: Context, uri: Uri): String = try {
        context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst() && !it.isNull(0)) it.getString(0) else null
        } ?: ""
    } catch (_: Exception) { "" }

    fun folders(context: Context): List<Uri> =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getStringSet(FOLDERS, emptySet())!!.map { Uri.parse(it) }.sortedBy { it.toString() }

    /** A folder the player picked: kept, with a lasting read permission. */
    fun addFolder(context: Context, tree: Uri) {
        try {
            context.contentResolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        } catch (_: SecurityException) {}
        val p = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        p.edit().putStringSet(FOLDERS, (p.getStringSet(FOLDERS, emptySet())!! + tree.toString()).toSet()).apply()
    }

    fun removeFolder(context: Context, tree: Uri) {
        try {
            context.contentResolver.releasePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        } catch (_: SecurityException) {}
        val p = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        p.edit().putStringSet(FOLDERS, (p.getStringSet(FOLDERS, emptySet())!! - tree.toString()).toSet()).apply()
    }

    /** A folder as the player would name it ("Download/Games"). */
    fun describe(tree: Uri): String = DocumentsContract.getTreeDocumentId(tree).substringAfter(':').ifEmpty { tree.lastPathSegment ?: "?" }

    /**
     * Every game file in the folders and their subfolders (a few levels down), read or taken
     * from the cache. Blocks: call it on a worker thread. One at a time in the app: a screen made again
     * during a search starts one of its own, which would find the first one's note of the file being read.
     */
    @Synchronized fun scan(context: Context): Found {
        val cacheFile = File(context.filesDir, CACHE)
        val old = try { JSONObject(cacheFile.readText()) } catch (_: Exception) { JSONObject() }
        noteCrash(context, old)
        val cache = JSONObject()
        val discs = ArrayList<Disc>()
        val unknown = ArrayList<Uri>()
        val crashed = ArrayList<Uri>()
        val locked = LinkedHashSet<Uri>()
        val first = HashMap<String, Uri>()
        val again = HashMap<Uri, HashMap<Uri, Uri>>()
        for (tree in folders(context)) {
            val root = try { DocumentsContract.getTreeDocumentId(tree) } catch (_: Exception) { continue }
            walk(context, tree, root, 0) { doc, name, size, time ->
                val uri = DocumentsContract.buildDocumentUriUsingTree(tree, doc)
                // (a folder inside another one: the address names the folder it was picked with, the document is the same)
                first.putIfAbsent("${tree.authority}/$doc", uri)?.let { again.getOrPut(tree) { HashMap() }[it] = uri; return@walk }
                val key = uri.toString()
                val stamp = "$size:$time"
                val kept = old.optJSONObject(key)?.takeIf { it.optString("stamp") == stamp }
                    ?.takeIf { DiscInfo.trusted(it.optString("id"), it.optBoolean("crashed"), it.optString("version") == VERSION) }
                if (kept != null) cache.put(key, kept)
                if (kept?.optBoolean("crashed") == true) { crashed.add(uri); return@walk }
                val info = if (kept != null) DiscInfo(kept.getString("id"), kept.optString("title"), kept.optBoolean("known"), kept.optString("art"), "")
                    else read(context, uri, name, stamp)
                // (only what was read is kept in the cache: the others are tried again next time)
                if (info == null) locked.add(uri)
                else if (info.id.isEmpty() && info.needsKey.isEmpty()) unknown.add(uri)
                else {
                    if (kept == null && info.lasting)
                        cache.put(key, JSONObject().put("id", info.id).put("title", info.title).put("known", info.known).put("art", info.art).put("stamp", stamp))
                    discs.add(Disc(uri, name, info.id, info.title, info.known, info.art, info.needsKey))
                }
            }
        }
        try { cacheFile.writeText(cache.toString()) } catch (_: Exception) {}
        return Found(discs.sortedBy { it.title.lowercase() }, unknown, crashed, locked.toList(), again)
    }

    /**
     * A file that crashed the app while it was being read is skipped until it changes or a new version
     * comes, as in the desktop hub, instead of ending the app at every start. Only a crash in the core counts, and
     * only of the process that was reading: Android also ends an app that is in the background, whatever it was
     * reading, and a screen's own mistake says nothing about a file.
     */
    private fun noteCrash(context: Context, cache: JSONObject) {
        val file = File(context.filesDir, READING)
        val reading = try { JSONObject(file.readText()) } catch (_: Exception) { null }
        val since = file.lastModified()
        file.delete()
        val key = reading?.optString("file")?.ifEmpty { null } ?: return
        val pid = reading.optInt("pid")
        if (pid == 0 || pid == Process.myPid()) return
        val end = context.getSystemService(ActivityManager::class.java).getHistoricalProcessExitReasons(null, pid, 1).firstOrNull() ?: return
        if (end.processName != context.packageName || end.timestamp < since || end.reason != ApplicationExitInfo.REASON_CRASH_NATIVE) return
        cache.put(key, JSONObject().put("crashed", true).put("version", VERSION).put("stamp", reading.optString("stamp")))
    }

    /** The start every file's address in that folder has (scan makes them from it). */
    fun documentsIn(tree: Uri): String = DocumentsContract.buildDocumentUriUsingTree(tree, "").toString().removeSuffix("/").removeSuffix("/document")

    /** The files below a document, depth first (at most four folders down). */
    private fun walk(context: Context, tree: Uri, doc: String, depth: Int, found: (String, String, Long, Long) -> Unit) {
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, doc)
        val cols = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED)
        val dirs = ArrayList<String>()
        try {
            context.contentResolver.query(children, cols, null, null, null)?.use { c ->
                while (c.moveToNext()) {
                    val id = c.getString(0) ?: continue
                    val name = c.getString(1) ?: ""
                    if (c.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR) dirs.add(id)
                    else if (name.substringAfterLast('.', "").lowercase() in extensions) found(id, name, c.getLong(3), c.getLong(4))
                }
            }
        } catch (_: Exception) {}
        if (depth < 4) for (d in dirs) walk(context, tree, d, depth + 1, found)
    }

    /** What a game file is (through the core), or null if it couldn't be opened. */
    private fun read(context: Context, uri: Uri, name: String, stamp: String): DiscInfo? {
        val pfd = try { context.contentResolver.openFileDescriptor(uri, "r") } catch (_: Exception) { null } ?: return null
        val reading = File(context.filesDir, READING)
        try { reading.writeText(JSONObject().put("file", uri.toString()).put("stamp", stamp).put("pid", Process.myPid()).toString()) } catch (_: Exception) {}
        val info = pfd.use { NativeLibrary.discInfo("/proc/self/fd/${it.fd}", name) }
        reading.delete()
        return DiscInfo.parse(info)
    }

    /** A picture without its fully transparent edges. A built game's icon (tools/game_icon.py)
     *  is its banner centred in a square with transparent sides; shown as it is, a GameCube
     *  banner (3:1) was a thin strip a third of the card's picture height. */
    private fun trim(b: Bitmap): Bitmap {
        val w = b.width; val h = b.height
        val px = IntArray(w * h); b.getPixels(px, 0, w, 0, 0, w, h)
        var top = 0; var bottom = h - 1; var left = 0; var right = w - 1
        fun rowEmpty(y: Int) = (0 until w).all { px[y * w + it] ushr 24 == 0 }
        fun colEmpty(x: Int) = (top..bottom).all { px[it * w + x] ushr 24 == 0 }
        while (top < bottom && rowEmpty(top)) top++
        while (bottom > top && rowEmpty(bottom)) bottom--
        while (left < right && colEmpty(left)) left++
        while (right > left && colEmpty(right)) right--
        if (top == 0 && left == 0 && bottom == h - 1 && right == w - 1) return b
        return Bitmap.createBitmap(b, left, top, right - left + 1, bottom - top + 1)
    }

    /** A game picture from the core ("png:<path>" or "rgba:<path>"), or null. */
    fun picture(art: String): Bitmap? {
        if (art.isEmpty()) return null
        val key = art + " " + File(art.substringAfter(':')).lastModified()
        pictures.get(key)?.let { return it }
        return load(art)?.also { pictures.put(key, it) }
    }

    // (the ones seen last: scrolling back doesn't read them again)
    private val pictures = android.util.LruCache<String, Bitmap>(80)

    private fun load(art: String): Bitmap? = try {
        when {
            art.startsWith("png:") -> BitmapFactory.decodeFile(art.removePrefix("png:"))?.let { trim(it) }
            art.startsWith("rgba:") -> {
                // ui/game_art.cpp: width and height (32 bits each, this machine's order), then RGBA rows
                val bytes = File(art.removePrefix("rgba:")).readBytes()
                val head = ByteBuffer.wrap(bytes, 0, 8).order(ByteOrder.LITTLE_ENDIAN)
                val w = head.int; val h = head.int
                if (w <= 0 || h <= 0 || bytes.size < 8 + w * h * 4) null
                else {
                    val px = IntArray(w * h)
                    for (i in 0 until w * h) {
                        val o = 8 + i * 4
                        px[i] = (bytes[o + 3].toInt() and 255 shl 24) or (bytes[o].toInt() and 255 shl 16) or
                            (bytes[o + 1].toInt() and 255 shl 8) or (bytes[o + 2].toInt() and 255)
                    }
                    Bitmap.createBitmap(px, w, h, Bitmap.Config.ARGB_8888)
                }
            }
            else -> null
        }
    } catch (_: Exception) {
        null
    }
}
