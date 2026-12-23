// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.text.method.LinkMovementMethod
import android.util.LruCache
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.tabs.TabLayout
import java.io.File
import java.util.concurrent.Executors

/**
 * A game's mods and cheats, as the desktop hub's Mods tab and Gecko codes tab: the installed
 * mods (on/off, load order, removal) and installing a mod archive from the phone; the game's
 * mods on GameBanana (browse, read, install, update); and its Gecko codes with the code
 * database's download. Changes apply the next time the game starts. A mod that changes the
 * game's code needs the code built again with it (the main screen's Build).
 */
class ModsActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_RELEASE = "release"
        const val EXTRA_DATA = "data"
        const val EXTRA_TITLE = "title"

        fun intent(context: Context, release: String, data: String, title: String) = Intent(context, ModsActivity::class.java)
            .putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_DATA, data).putExtra(EXTRA_TITLE, title)

        // GameBanana thumbnails and screenshots, kept while the app runs
        private val images = object : LruCache<String, Bitmap>(24 shl 20) {
            override fun sizeOf(key: String, value: Bitmap) = value.byteCount
        }
    }

    private lateinit var content: LinearLayout
    private val ui = Handler(Looper.getMainLooper())
    private val work = Executors.newSingleThreadExecutor()      // installs, lists (one at a time)
    private val imageWork = Executors.newFixedThreadPool(3)
    private var tab = 0
    private var gbRows: List<List<String>>? = null              // GameBanana's list, once loaded
    private var gbError: String? = null
    private var busy = false

    private val pickArchive = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let { installFile(it) } }
    // a mod made as a patch for the whole disc image: the player's image of the game
    private val pickImage = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) { NativeLibrary.modsRetryCancel(); return@registerForActivityResult }
        val pfd = try { contentResolver.openFileDescriptor(uri, "r") } catch (_: Exception) { null }
        if (pfd == null) { NativeLibrary.modsRetryCancel(); message(null, getString(R.string.cant_open)); return@registerForActivityResult }
        runWithProgress(getString(R.string.mods_patching_image)) {
            pfd.use { NativeLibrary.modsRetry("/proc/self/fd/${it.fd}") }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = getString(R.string.mods)
            subtitle = intent.getStringExtra(EXTRA_TITLE)
            setNavigationIcon(R.drawable.ic_back)
            setNavigationOnClickListener { finish() }
        })
        val tabs = TabLayout(this).apply {
            addTab(newTab().setText(R.string.mods_installed))
            addTab(newTab().setText(R.string.mods_gamebanana))
            addTab(newTab().setText(R.string.gecko_codes))
            addOnTabSelectedListener(object : TabLayout.OnTabSelectedListener {
                override fun onTabSelected(t: TabLayout.Tab) { tab = t.position; show() }
                override fun onTabUnselected(t: TabLayout.Tab) {}
                override fun onTabReselected(t: TabLayout.Tab) {}
            })
        }
        root.addView(tabs)
        // RetroAchievements on: mods, codes and game options keep achievements off (runtime/achievements)
        val ra = NativeLibrary.raAccount()
        if (ra[0] == "true" && ra[2] == "true") root.addView(android.widget.TextView(this).apply {
            text = getString(R.string.ra_mods_note)
            setPadding(dp(16), dp(8), dp(16), 0)
        })
        content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), dp(16)) }
        root.addView(ScrollView(this).apply { addView(content) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = b.left, top = b.top, right = b.right, bottom = b.bottom)
            insets
        }
        setContentView(root)
        show()
    }

    override fun onDestroy() {
        work.shutdownNow()
        imageWork.shutdownNow()
        super.onDestroy()
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()
    private val release get() = intent.getStringExtra(EXTRA_RELEASE) ?: ""
    private val data get() = intent.getStringExtra(EXTRA_DATA) ?: ""

    private fun show() {
        content.removeAllViews()
        when (tab) {
            0 -> installedTab()
            1 -> gameBananaTab()
            else -> geckoTab()
        }
    }

    private fun text(s: String, style: Int = com.google.android.material.R.style.TextAppearance_Material3_BodyMedium) =
        TextView(this).apply { text = s; setTextAppearance(style) }

    private fun small(s: String) = text(s, com.google.android.material.R.style.TextAppearance_Material3_BodySmall)

    private fun message(title: String?, text: String) {
        MaterialAlertDialogBuilder(this).setTitle(title).setMessage(text).setPositiveButton(android.R.string.ok, null).show()
    }

    // ---- installed mods

    private fun installedTab() {
        val rows = NativeLibrary.modsOpen(release, data).map { it.split('\t') }
        content.addView(small(getString(R.string.mods_about)))
        content.addView(MaterialButton(this).apply {
            text = getString(R.string.mods_install_file)
            setOnClickListener { pickArchive.launch(arrayOf("*/*")) }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        val code = rows.firstOrNull { it[0] == "code" }
        if (code != null && code[1] != "0" && code[2] != "1")
            content.addView(text(getString(R.string.mods_code_build, code[1].toInt())).apply { setPadding(0, dp(8), 0, dp(8)) })
        val mods = rows.filter { it.size >= 10 && it[0] != "dir" && it[0] != "code" }
        if (mods.isEmpty()) {
            content.addView(small(getString(R.string.mods_none)).apply { setPadding(0, dp(24), 0, 0); gravity = Gravity.CENTER })
            return
        }
        content.addView(small(getString(R.string.mods_order)).apply { setPadding(0, dp(12), 0, dp(4)) })
        for ((i, m) in mods.withIndex()) {
            val (folder, title, author, version) = m
            val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(12), dp(8), dp(12), dp(8)) }
            box.addView(MaterialSwitch(this).apply {
                text = title
                isChecked = m[5] == "1"
                setOnCheckedChangeListener { _, on -> NativeLibrary.modsSetEnabled(folder, on) }
            })
            val about = listOf(author, version, if (m[8] != "asset") getString(R.string.mods_kind_code) else "",
                if (m[6] != "1") getString(R.string.mods_other_release) else "").filter { it.isNotEmpty() }.joinToString(" · ")
            if (about.isNotEmpty()) box.addView(small(about))
            if (m[4].isNotEmpty()) box.addView(small(m[4]))
            val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.END }
            fun flat(label: Int, enabled: Boolean, click: () -> Unit) = buttons.addView(
                MaterialButton(this, null, androidx.appcompat.R.attr.borderlessButtonStyle).apply {
                    text = getString(label); isEnabled = enabled; setOnClickListener { click() }
                })
            flat(R.string.move_up, i > 0) { NativeLibrary.modsMove(folder, -1); show() }
            flat(R.string.move_down, i < mods.size - 1) { NativeLibrary.modsMove(folder, 1); show() }
            flat(R.string.remove, true) {
                MaterialAlertDialogBuilder(this).setTitle(title).setMessage(R.string.mods_remove_ask)
                    .setPositiveButton(R.string.remove) { _, _ ->
                        val error = NativeLibrary.modsRemove(folder)
                        if (error.isNotEmpty()) message(title, error)
                        show()
                    }
                    .setNegativeButton(android.R.string.cancel, null).show()
            }
            box.addView(buttons, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            content.addView(MaterialCardView(this).apply { addView(box) },
                LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
        }
    }

    /** A mod archive from the phone: copied into the app's cache under its own name (the
     *  installer tells the kind of archive by it), then installed. */
    private fun installFile(uri: Uri) {
        var name = "mod.zip"
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0)?.let { name = it }
        }
        runWithProgress(getString(R.string.mods_installing, name)) {
            val dir = File(cacheDir, "mod_import").apply { mkdirs() }
            val file = File(dir, plainFileName(name.replace(Regex("[^A-Za-z0-9._ -]"), "_")))
            contentResolver.openInputStream(uri)?.use { input -> file.outputStream().use { input.copyTo(it) } }
            // (the core removes its copy when it's done, or keeps it until the disc image is given)
            NativeLibrary.modsInstallFile(file.absolutePath, name.substringBeforeLast('.'))
        }
    }

    /** A blocking install on the worker thread with a progress dialog; its message after. */
    private fun runWithProgress(title: String, job: () -> Array<String>) {
        if (busy) return
        busy = true
        val bar = LinearProgressIndicator(this).apply { isIndeterminate = true }
        val line = small("")
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), 0)
            addView(bar); addView(line)
        }
        val dialog = MaterialAlertDialogBuilder(this).setTitle(title).setView(box).setCancelable(false)
            .setNegativeButton(android.R.string.cancel) { _, _ -> NativeLibrary.modsCancel() }.show()
        val tick = object : Runnable {
            override fun run() {
                val p = NativeLibrary.modsProgress()
                if (p[1] > 0) {
                    bar.isIndeterminate = false
                    bar.setProgressCompat((p[0] * 100 / p[1]).toInt().coerceIn(0, 100), true)
                    line.text = getString(R.string.mb_of_mb, p[0] / 1e6, p[1] / 1e6)
                }
                ui.postDelayed(this, 250)
            }
        }
        ui.post(tick)
        work.execute {
            val r = try { job() } catch (e: Exception) { arrayOf("0", e.message ?: e.javaClass.simpleName) }
            ui.post {
                ui.removeCallbacks(tick)
                busy = false
                if (!isFinishing) {
                    dialog.dismiss()
                    if (r.getOrNull(2) == "image") {
                        // a patch for the whole disc image: it needs the player's image of the game
                        MaterialAlertDialogBuilder(this).setTitle(R.string.mods_needs_image)
                            .setMessage(getString(R.string.mods_needs_image_about, r.getOrNull(1) ?: ""))
                            .setPositiveButton(R.string.mods_pick_image) { _, _ -> pickImage.launch(arrayOf("*/*")) }
                            .setNegativeButton(android.R.string.cancel) { _, _ -> NativeLibrary.modsRetryCancel() }
                            .setCancelable(false).show()
                    } else message(getString(if (r.getOrNull(0) == "1") R.string.mods_installed_ok else R.string.mods_install_failed),
                        r.getOrNull(1) ?: "")
                    show()
                }
            }
        }
    }

    // ---- GameBanana

    private fun gameBananaTab() {
        val rows = gbRows
        content.addView(small(getString(R.string.gb_about)))
        if (rows == null) {
            if (gbError == null) {
                content.addView(LinearProgressIndicator(this).apply { isIndeterminate = true },
                    LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(16) })
                // (Installed opened the game: modsOpen comes first)
                NativeLibrary.modsOpen(release, data)
                work.execute {
                    val r = NativeLibrary.gbList().map { it.split('\t') }
                    ui.post {
                        if (r.firstOrNull()?.getOrNull(0) == "error") gbError = r[0].getOrElse(1) { "" } else gbRows = r
                        if (tab == 1 && !isFinishing) show()
                    }
                }
            } else {
                content.addView(text(gbError!!.ifEmpty { getString(R.string.gb_no_page) }).apply { setPadding(0, dp(16), 0, 0) })
                content.addView(MaterialButton(this).apply {
                    text = getString(R.string.retry)
                    setOnClickListener { gbError = null; show() }
                })
            }
            return
        }
        if (rows.isEmpty()) content.addView(text(getString(R.string.gb_none)))
        for (m in rows) if (m.size >= 11) content.addView(gbCard(m), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
    }

    private fun gbCard(m: List<String>): View {
        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(dp(8), dp(8), dp(8), dp(8)) }
        val thumb = ImageView(this).apply { scaleType = ImageView.ScaleType.CENTER_CROP }
        row.addView(thumb, LinearLayout.LayoutParams(dp(96), dp(64)))
        loadImage(m[6], thumb)
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(12), 0, 0, 0) }
        box.addView(text(m[1], com.google.android.material.R.style.TextAppearance_Material3_TitleSmall))
        box.addView(small(listOf(m[2], m[3], m[4]).filter { it.isNotEmpty() }.joinToString(" · ")))
        if (m[5].isNotEmpty()) box.addView(small(m[5]).apply { maxLines = 2 })
        row.addView(box, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
        return MaterialCardView(this).apply {
            addView(row)
            setOnClickListener { gbDetails(m) }
        }
    }

    /** One mod: its description, screenshots and files to install. */
    private fun gbDetails(m: List<String>) {
        val id = m[0].toLongOrNull() ?: return
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(20), dp(8), dp(20), 0) }
        box.addView(LinearProgressIndicator(this).apply { isIndeterminate = true })
        val dialog = MaterialAlertDialogBuilder(this).setTitle(m[1]).setView(ScrollView(this).apply { addView(box) })
            .setNeutralButton(R.string.gb_open_page) { _, _ ->
                if (m[10].startsWith("https://")) startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(m[10])))
            }
            .setNegativeButton(R.string.close, null).show()
        work.execute {
            val rows = NativeLibrary.gbDetails(id).map { it.split('\t') }
            ui.post { if (!isFinishing) fillDetails(box, rows, id, dialog, m[1]) }
        }
    }

    private fun fillDetails(box: LinearLayout, rows: List<List<String>>, id: Long, dialog: AlertDialog, name: String) {
        box.removeAllViews()
        rows.firstOrNull { it[0] == "error" }?.let { box.addView(text(it.getOrElse(1) { "" })); return }
        val installed = rows.firstOrNull { it[0] == "installed" }?.getOrNull(1)
        for (r in rows.filter { it[0] == "image" }.take(3)) {
            val img = ImageView(this).apply { adjustViewBounds = true; scaleType = ImageView.ScaleType.FIT_CENTER }
            box.addView(img, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { bottomMargin = dp(8) })
            loadImage(r[1], img)
        }
        box.addView(small(getString(R.string.gb_files)).apply { setPadding(0, dp(8), 0, dp(4)) })
        for (f in rows.filter { it[0] == "file" && it.size >= 9 }) {
            val fileId = f[1].toLongOrNull() ?: continue
            val line = listOf(f[2], getString(R.string.mb, (f[3].toLongOrNull() ?: 0) / 1e6), f[5],
                if (f[6] == "1") getString(R.string.gb_older) else "", if (f[7] != "1") getString(R.string.gb_flagged) else "")
                .filter { it.isNotEmpty() }.joinToString(" · ")
            box.addView(small(line))
            if (f[8].isNotEmpty()) box.addView(small(f[8]))
            box.addView(MaterialButton(this).apply {
                text = getString(when {
                    installed == f[1] -> R.string.gb_reinstall
                    installed != null -> R.string.gb_update
                    else -> R.string.gb_install
                })
                setOnClickListener {
                    dialog.dismiss()
                    runWithProgress(getString(R.string.mods_installing, name)) { NativeLibrary.gbInstall(id, fileId) }
                }
            })
        }
        rows.firstOrNull { it[0] == "text" }?.getOrNull(1)?.let { t ->
            if (t.isNotBlank()) box.addView(small(t.replace('\r', '\n')).apply {
                setPadding(0, dp(12), 0, 0)
                movementMethod = LinkMovementMethod.getInstance()
            })
        }
    }

    /** A web picture into an image view (cached, scaled down to the view's size class). */
    private fun loadImage(url: String, view: ImageView) {
        if (!url.startsWith("https://")) return
        images.get(url)?.let { view.setImageBitmap(it); return }
        view.tag = url
        imageWork.execute {
            val bmp = try {
                val c = java.net.URL(url).openConnection() as java.net.HttpURLConnection
                c.connectTimeout = 10_000
                c.readTimeout = 20_000
                val bytes = c.inputStream.use { it.readBytes() }
                c.disconnect()
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
                var sample = 1
                while (bounds.outWidth / sample > 1280) sample *= 2
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size, BitmapFactory.Options().apply { inSampleSize = sample })
            } catch (e: Exception) {
                null
            } ?: return@execute
            images.put(url, bmp)
            ui.post { if (view.tag == url) view.setImageBitmap(bmp) }
        }
    }

    // ---- Gecko codes

    private fun geckoTab() {
        NativeLibrary.modsOpen(release, data)
        content.addView(small(getString(R.string.gecko_about)))
        content.addView(MaterialButton(this).apply {
            text = getString(R.string.gecko_download)
            setOnClickListener {
                isEnabled = false
                work.execute {
                    val r = NativeLibrary.geckoDownload()
                    ui.post { if (!isFinishing) { message(getString(R.string.gecko_codes), r.getOrElse(1) { "" }); show() } }
                }
            }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        val codes = NativeLibrary.geckoList().map { it.split('\t') }
        if (codes.isEmpty()) {
            content.addView(small(getString(R.string.gecko_none)).apply { setPadding(0, dp(24), 0, 0); gravity = Gravity.CENTER })
            return
        }
        for ((i, c) in codes.withIndex()) {
            if (c.size < 6) continue
            val needsValue = c[4] == "1"
            content.addView(MaterialSwitch(this).apply {
                text = c[0]
                isChecked = c[2] == "1"
                isEnabled = !needsValue || isChecked   // (can always be turned off)
                setOnCheckedChangeListener { _, on ->
                    val error = NativeLibrary.geckoSet(i, on)
                    if (error.isNotEmpty()) message(c[0], error)
                }
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(6) })
            val about = listOfNotNull(c[1].ifEmpty { null }?.let { getString(R.string.by_n, it) },
                if (needsValue) getString(R.string.gecko_needs_value) else null,
                if (c[5] == "1") getString(R.string.gecko_needs_build) else null,
                c[3].replace('\r', '\n').ifEmpty { null }).joinToString("\n")
            if (about.isNotEmpty()) content.addView(small(about))
        }
    }
}
