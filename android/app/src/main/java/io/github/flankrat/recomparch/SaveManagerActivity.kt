// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.DocumentsContract
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.divider.MaterialDivider
import com.google.android.material.tabs.TabLayout
import java.io.File

/**
 * Save Manager, as the desktop hub's Tools > Save Manager: a tab per console (GameCube, Wii for
 * now; a console added later gets a tab of its own) with every installed game of it and how
 * many saves it has, and importing saves: each save in what's picked goes to the installed game
 * it's of (runtime/save_import.h SaveImport_All, as Dolphin's Memory Card Manager and Import
 * Wii Save). A picked file is read through its descriptor; a picked folder's saves are copied
 * into the app's cache first (the core opens paths, not content:// documents).
 * And exporting (runtime/save_export.h, the other way round): one game's saves or every game's,
 * laid out as Dolphin's user folder, written into the cache by the core and then copied into the
 * folder the player picks. ("To Dolphin" of the desktop hub has no counterpart here: Dolphin on
 * Android keeps its user folder in its own app storage, which other apps can't write to.)
 */
class SaveManagerActivity : AppCompatActivity() {
    private lateinit var list: LinearLayout
    private var wii = false        // the tab shown
    private var result = ""        // what the last import did

    private val pickFile = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { importFile(it) }
    }
    private val pickFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { importFolder(it) }
    }
    private var exportId = ""      // the game being exported ("" every game of the tab)
    private val pickExport = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { exportTo(it) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = getString(R.string.save_manager)
            setNavigationIcon(R.drawable.ic_back)
            setNavigationOnClickListener { finish() }
        })
        // a tab per console
        val tabs = TabLayout(this)
        tabs.addTab(tabs.newTab().setText("GameCube"))
        tabs.addTab(tabs.newTab().setText("Wii"))
        tabs.addOnTabSelectedListener(object : TabLayout.OnTabSelectedListener {
            override fun onTabSelected(tab: TabLayout.Tab) {
                wii = tab.position == 1
                result = ""
                build()
            }
            override fun onTabUnselected(tab: TabLayout.Tab) {}
            override fun onTabReselected(tab: TabLayout.Tab) {}
        })
        root.addView(tabs)
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = bars.left, top = bars.top, right = bars.right, bottom = bars.bottom)
            insets
        }
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        build()   // (the counts again: a game played meanwhile may have saved)
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    /** Whether the game is running (its ":game" process): it would write its own saves back over imported ones. */
    private fun gameRunning(): Boolean {
        val am = getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        return am.runningAppProcesses?.any { it.processName.endsWith(":game") } == true
    }

    private fun build() {
        list.removeAllViews()
        val console = if (wii) "Wii" else "GameCube"
        // the installed games of this console and their saves
        header(getString(R.string.sm_installed))
        val games = NativeLibrary.saveGames().map { it.split('\t') }.filter { it.size >= 4 && (it[1] == "1") == wii }
        if (games.isEmpty()) note(getString(R.string.sm_none_installed, console))
        for (g in games) {
            val n = g[3].toIntOrNull() ?: 0
            val row = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), dp(8)) }
            row.addView(TextView(this).apply {
                text = g[2]
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodyLarge)
            })
            row.addView(TextView(this).apply {
                // (GameCube: memory card saves; Wii: the files of the game's save)
                text = when {
                    n == 0 -> getString(R.string.sm_no_saves, g[0])
                    wii -> getString(R.string.sm_files, g[0], n)
                    else -> getString(R.string.sm_saves, g[0], n)
                }
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            })
            // this game's saves out to a folder (none: nothing to export)
            if (n > 0) row.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                text = getString(R.string.sm_export_game)
                setOnClickListener { exportId = g[0]; pickExport.launch(null) }
            }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))
            list.addView(row)
        }
        // importing: each save to the installed game it's of
        header(getString(R.string.sm_import))
        note(getString(if (wii) R.string.sm_wii_about else R.string.sm_gc_about))
        note(getString(R.string.sm_dolphin_note))
        val running = gameRunning()
        if (running) note(getString(R.string.sm_stop_game))
        fun button(label: Int, click: () -> Unit) = list.addView(MaterialButton(this).apply {
            text = getString(label)
            isEnabled = !running   // (also with no game installed: its saves wait for it, save_import.h)
            setOnClickListener { click() }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { setMargins(dp(16), dp(4), dp(16), 0) })
        if (wii) button(R.string.sm_pick_wii) { pickFolder.launch(null) }
        else {
            button(R.string.sm_pick_file) { pickFile.launch(arrayOf("*/*")) }
            button(R.string.sm_pick_folder) { pickFolder.launch(null) }
        }
        // exporting: for Dolphin and programs that read its files
        header(getString(R.string.sm_export))
        note(getString(R.string.sm_export_about))
        list.addView(MaterialButton(this).apply {
            text = getString(R.string.sm_export_all)
            isEnabled = games.any { (it[3].toIntOrNull() ?: 0) > 0 }
            setOnClickListener { exportId = ""; pickExport.launch(null) }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { setMargins(dp(16), dp(4), dp(16), 0) })
        if (result.isNotEmpty()) {
            list.addView(MaterialDivider(this).apply { setPadding(0, dp(12), 0, 0) })
            note(result)
        }
    }

    private fun header(text: String) {
        list.addView(MaterialDivider(this))
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleSmall)
            setPadding(dp(16), dp(16), dp(16), dp(4))
        })
    }

    private fun note(text: String) {
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            setPadding(dp(16), dp(4), dp(16), dp(8))
        })
    }

    /** A GameCube save or memory card file: read by the core through its descriptor. */
    private fun importFile(uri: Uri) {
        result = contentResolver.openFileDescriptor(uri, "r")?.use {
            NativeLibrary.importSave("/proc/self/fd/${it.fd}", wii)
        } ?: getString(R.string.cant_open)
        build()
    }

    /**
     * A folder: what in it can be a save is copied into the cache (a folder named as the picked
     * one), then imported from there, and the copy removed. GameCube: its .gci/.gcs/.sav files.
     * Wii: the places save_import.cpp WiiDataFolder looks in (the data folder itself, <hex>/data,
     * title/00010000/<hex>/data, Wii/title/00010000/<hex>/data, the same in 00010004 (a disc that
     * installs a channel), all below a data folder),
     * so picking Dolphin's whole user folder doesn't copy its games.
     */
    private fun importFolder(tree: Uri) {
        val work = File(cacheDir, "save_import")
        work.deleteRecursively()
        val rootId = try { DocumentsContract.getTreeDocumentId(tree) } catch (_: Exception) { result = getString(R.string.cant_open); build(); return }
        val rootName = plainFileName(name(tree, rootId) ?: "saves")
        // (a data folder alone doesn't say whose save it is: its parent, the title's hex
        // digits, does, and a picked folder's parent can't be seen from here)
        if (wii && rootName.equals("data", ignoreCase = true)) { result = getString(R.string.sm_pick_above); build(); return }
        val dest = File(work, rootName)
        var bytes = 0L
        var tooBig = false
        fun wanted(path: List<String>, isDir: Boolean): Boolean {
            if (!wii) return path.size == 1 && !isDir && path[0].substringAfterLast('.').lowercase() in setOf("gci", "gcs", "sav")
            // (path: below the picked folder; inside a data folder everything is the save)
            val full = listOf(rootName) + path
            val d = full.indexOfFirst { it.equals("data", ignoreCase = true) }
            if (d in 0 until full.size - 1) return true
            val patterns = listOf(listOf("data"), listOf("*", "data"), listOf("title", "00010000", "*", "data"),
                                  listOf("Wii", "title", "00010000", "*", "data"), listOf("title", "00010004", "*", "data"),
                                  listOf("Wii", "title", "00010004", "*", "data"))
            // a folder on the way to one of those, or one of them (files only inside a data
            // folder, above: a disc image next to the saves is never copied); "*" is a title's
            // 8 hex digits
            val hex = Regex("[0-9a-fA-F]{8}")
            return isDir && patterns.any { p ->
                path.size <= p.size && path.indices.all { i -> if (p[i] == "*") hex.matches(path[i]) else p[i].equals(path[i], ignoreCase = true) }
            }
        }
        fun copy(docId: String, to: File, path: List<String>) {
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId)
            val cols = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                               DocumentsContract.Document.COLUMN_MIME_TYPE)
            contentResolver.query(children, cols, null, null, null)?.use { c ->
                while (c.moveToNext() && !tooBig) {
                    val id = c.getString(0); val n = plainFileName(c.getString(1) ?: continue)
                    val isDir = c.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR
                    val p = path + n
                    if (!wanted(p, isDir)) continue
                    val f = File(to, n)
                    if (isDir) { f.mkdirs(); copy(id, f, p) }
                    else {
                        contentResolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, id))?.use { input ->
                            f.outputStream().use { bytes += input.copyTo(it) }
                        }
                        if (bytes > 64L * 1024 * 1024) tooBig = true
                    }
                }
            }
        }
        dest.mkdirs()
        try { copy(rootId, dest, emptyList()) } catch (_: Exception) {}
        result = if (tooBig) getString(R.string.sm_too_big) else NativeLibrary.importSave(dest.absolutePath, wii)
        work.deleteRecursively()
        build()
    }

    /**
     * The export: the core writes it into the cache (it writes paths), then it's copied into the
     * picked folder, folders made as needed. A file there already is left alone when it's the
     * same, otherwise renamed to <name>.before-export first, as the core does on the desktop:
     * nothing in the player's folder is overwritten.
     */
    private fun exportTo(tree: Uri) {
        val work = File(cacheDir, "save_export")
        work.deleteRecursively()
        work.mkdirs()
        val out = NativeLibrary.exportSaves(exportId, wii, work.absolutePath)
        if (out.startsWith("!")) { result = out.substring(1); work.deleteRecursively(); build(); return }
        val rootId = try { DocumentsContract.getTreeDocumentId(tree) } catch (_: Exception) { null }
        var failed = false
        fun child(parentId: String, n: String): Pair<String, String>? {   // (its document ID and MIME type)
            val cols = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                               DocumentsContract.Document.COLUMN_MIME_TYPE)
            contentResolver.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId), cols, null, null, null)?.use { c ->
                while (c.moveToNext()) if (c.getString(1) == n) return c.getString(0) to (c.getString(2) ?: "")
            }
            return null
        }
        fun put(from: File, parentId: String) {
            val parent = DocumentsContract.buildDocumentUriUsingTree(tree, parentId)
            for (f in from.listFiles()?.sortedBy { it.name } ?: emptyList()) {
                val there = child(parentId, f.name)
                if (f.isDirectory) {
                    val id = there?.takeIf { it.second == DocumentsContract.Document.MIME_TYPE_DIR }?.first
                        ?: DocumentsContract.createDocument(contentResolver, parent, DocumentsContract.Document.MIME_TYPE_DIR, f.name)
                            ?.let { DocumentsContract.getDocumentId(it) }
                    if (id == null) { failed = true; continue }
                    put(f, id)
                    continue
                }
                val bytes = f.readBytes()
                if (there != null) {
                    val old = DocumentsContract.buildDocumentUriUsingTree(tree, there.first)
                    val same = try { contentResolver.openInputStream(old)?.use { it.readBytes() }?.contentEquals(bytes) == true } catch (_: Exception) { false }
                    if (same) continue
                    // (a provider that can't rename: the new file gets a name of its own instead)
                    try { DocumentsContract.renameDocument(contentResolver, old, f.name + ".before-export") } catch (_: Exception) {}
                }
                val doc = DocumentsContract.createDocument(contentResolver, parent, "application/octet-stream", f.name)
                if (doc == null) { failed = true; continue }
                contentResolver.openOutputStream(doc, "w")?.use { it.write(bytes) } ?: run { failed = true }
            }
        }
        if (rootId == null) failed = true
        else try { put(work, rootId) } catch (_: Exception) { failed = true }
        work.deleteRecursively()
        result = if (failed) getString(R.string.sm_export_failed)
                 else getString(R.string.sm_exported_to, name(tree, rootId!!) ?: "") + "\n" + out
        build()
    }

    private fun name(tree: Uri, docId: String): String? =
        contentResolver.query(DocumentsContract.buildDocumentUriUsingTree(tree, docId),
            arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0) else null
        }

    companion object {
        fun intent(context: Context) = Intent(context, SaveManagerActivity::class.java)
    }
}
