// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.provider.DocumentsContract
import org.json.JSONObject
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The player's game folders, as the desktop hub's (ui/library.h): folders of disc images picked
 * with Android's folder picker (kept with a lasting permission), searched for GameCube and Wii
 * images in the background so the game list shows every game in them, installed or not.
 * Installing still copies the game's files into the app. Images seen before (same document,
 * size and time) come from a cache instead of being opened again.
 */
object Library {
    /** One disc image found in a game folder. */
    data class Disc(val uri: Uri, val name: String, val gameId: String, val title: String, val known: Boolean, val art: String)

    private const val PREFS = "library"
    private const val FOLDERS = "folders"
    private const val CACHE = "library_cache.json"
    // the image kinds the installer reads (nod), as the desktop's game folders search for
    private val extensions = setOf("iso", "gcm", "ciso", "gcz", "wbfs", "wia", "rvz", "nfs", "tgc")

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
     * Every disc image in the folders and their subfolders (a few levels down), read or taken
     * from the cache. Blocks: call it on a worker thread.
     */
    fun scan(context: Context): List<Disc> {
        val cacheFile = File(context.filesDir, CACHE)
        val old = try { JSONObject(cacheFile.readText()) } catch (_: Exception) { JSONObject() }
        val cache = JSONObject()
        val out = ArrayList<Disc>()
        for (tree in folders(context)) {
            val root = try { DocumentsContract.getTreeDocumentId(tree) } catch (_: Exception) { continue }
            walk(context, tree, root, 0) { doc, name, size, time ->
                val uri = DocumentsContract.buildDocumentUriUsingTree(tree, doc)
                val key = uri.toString()
                val stamp = "$size:$time"
                var entry = old.optJSONObject(key)?.takeIf { it.optString("stamp") == stamp }
                if (entry == null) entry = read(context, uri)?.also { it.put("stamp", stamp) }
                if (entry != null) {
                    cache.put(key, entry)
                    if (entry.optString("id").isNotEmpty())
                        out.add(Disc(uri, name, entry.getString("id"), entry.optString("title"), entry.optBoolean("known"), entry.optString("art")))
                }
            }
        }
        try { cacheFile.writeText(cache.toString()) } catch (_: Exception) {}
        return out.sortedBy { it.title.lowercase() }
    }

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

    /** What a disc image is (through the core), or null if it couldn't be opened. */
    private fun read(context: Context, uri: Uri): JSONObject? {
        val pfd = try { context.contentResolver.openFileDescriptor(uri, "r") } catch (_: Exception) { null } ?: return null
        val info = pfd.use { NativeLibrary.discInfo("/proc/self/fd/${it.fd}") }.split('\t')
        return JSONObject().apply {
            put("id", info.getOrElse(0) { "" })
            put("title", info.getOrElse(1) { "" })
            put("known", info.getOrNull(2) == "1")
            put("art", info.getOrElse(3) { "" })
        }
    }

    /** A game picture from the core ("png:<path>" or "rgba:<path>"), or null. */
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

    fun picture(art: String): Bitmap? = try {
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
