// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Intent
import android.net.Uri
import android.graphics.Typeface
import android.os.Bundle
import android.text.InputType
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.FileProvider
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout
import java.io.File

/**
 * The app's main screen: the installed games (Play), installing a game from the player's own
 * disc image, and the Wii common key. Runs in the app's main process; the game runs in its own
 * (GameActivity).
 */
class MainActivity : AppCompatActivity() {
    companion object {
        // the game menu's Reset: start this game again once its process has ended
        const val EXTRA_RESTART_DATA = "restart_data"
        const val EXTRA_RESTART_RELEASE = "restart_release"
        const val EXTRA_RESTART_TITLE = "restart_title"
    }

    /** One installed release (NativeLibrary.listGames' row). */
    private data class Game(val data: String, val folder: String, val id: String, val title: String,
                            val release: String, val codePath: String, val hasCode: Boolean, val experimental: Boolean,
                            val modsUnbuilt: Boolean,
                            /** An experimental game we have tried: plays / runs / problem, else "" (and that in words) */
                            val tested: String = "", val testedText: String = "",
                            /** "x360" / "xbox": another console's game, whose code is its family library
                             *  (built here with the Xbox 360 build kit, or built on a PC and imported);
                             *  "" GameCube/Wii */
                            val console: String = "",
                            /** another console's game: this app's kit builds it here */
                            val kitBuilds: Boolean = false,
                            /** another console's game: its library wasn't built by this app's kit */
                            val outdated: Boolean = false)

    private lateinit var list: LinearLayout
    private val ui = Handler(Looper.getMainLooper())
    private var importFor: Game? = null    // the game a picked code library is for

    // ---- the file pickers (Android's own: the app needs no storage permission). A picked file
    // is read through its descriptor, /proc/self/fd/<n>, which the core opens like any path.
    private val pickDisc = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let { install(it) } }
    private val pickKey = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let { setKey(it) } }
    private var keyPicked = NativeLibrary.KEY_WII   // which key the file being picked is for
    private val pickCode = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val game = importFor
        if (uri != null && game != null) importCode(uri, game)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        NativeLibrary.setBuildEnv(applicationInfo.nativeLibraryDir, cacheDir.absolutePath)
        UsbHid.context = applicationContext

        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val toolbar = MaterialToolbar(this).apply {
            title = getString(R.string.app_name)
            menu.add(R.string.settings).setOnMenuItemClickListener { startActivity(SettingsActivity.intent(this@MainActivity)); true }
            menu.add(R.string.game_folders).setOnMenuItemClickListener { foldersDialog(); true }
            menu.add(R.string.build_all).setOnMenuItemClickListener { buildAll(); true }
            menu.add(R.string.controllers).setOnMenuItemClickListener { startActivity(ControllersActivity.intent(this@MainActivity)); true }
            // (as the desktop hub's Tools > Save Manager: every installed game's saves, importing them)
            menu.add(R.string.save_manager).setOnMenuItemClickListener { startActivity(SaveManagerActivity.intent(this@MainActivity)); true }
            if (NativeLibrary.takesKeys()) {
                menu.add(R.string.wii_key).setOnMenuItemClickListener { keyDialog(NativeLibrary.KEY_WII); true }
                menu.add(R.string.xbox360_key).setOnMenuItemClickListener { keyDialog(NativeLibrary.KEY_XBOX360); true }
            }
            menu.add(R.string.share_log).setOnMenuItemClickListener { shareLog(); true }
            menu.add(R.string.share_fifo).setOnMenuItemClickListener { shareFifo(); true }
            menu.add(R.string.update_check).setOnMenuItemClickListener { Updater.checkNow(this@MainActivity); true }
            menu.add(R.string.about).setOnMenuItemClickListener { about(); true }
        }
        root.addView(toolbar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), dp(16)) }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        val installButton = MaterialButton(this).apply {
            text = getString(R.string.install_disc)
            setOnClickListener { pickDisc.launch(arrayOf("*/*")) }
        }
        root.addView(installButton, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
            setMargins(dp(16), dp(8), dp(16), dp(16))
        })
        // (edge to edge: keep clear of the status and navigation bars)
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = bars.left, top = bars.top, right = bars.right, bottom = bars.bottom)
            insets
        }
        setContentView(root)
        restartIfAsked(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        restartIfAsked(intent)
    }

    /** The game menu's Reset: the game's process is ending; start the game again in a new one. */
    private fun restartIfAsked(intent: Intent?) {
        val data = intent?.getStringExtra(EXTRA_RESTART_DATA) ?: return
        val release = intent.getStringExtra(EXTRA_RESTART_RELEASE)
        val title = intent.getStringExtra(EXTRA_RESTART_TITLE)
        intent.removeExtra(EXTRA_RESTART_DATA)
        ui.postDelayed({ startGame(data, release, title) }, 700)   // (once the old process is gone)
    }

    override fun onResume() {
        super.onResume()
        refresh()
        if (BuildService.running) buildDialog()
        scanFolders()
        Reports.offerPending(this)
        Updater.resumePending(this)
        Updater.checkAtStart(this)
        if (BuildKit.inApk(this) && !unpacking) Thread {
            if (!BuildKit.upToDate(this)) ui.post { unpackKit() }
        }.start()
    }

    // ---- the build kit: unpacked from the APK into the app's folder when it changed

    private var unpacking = false

    private fun unpackKit() {
        if (unpacking) return
        unpacking = true
        val bar = LinearProgressIndicator(this).apply { isIndeterminate = true; setPadding(dp(24), dp(16), dp(24), 0) }
        val dialog = MaterialAlertDialogBuilder(this).setTitle(R.string.unpacking_kit).setView(bar).setCancelable(false).show()
        Thread {
            val error = try {
                BuildKit.unpack(this) { done, total -> ui.post { bar.isIndeterminate = false; bar.max = total; bar.progress = done } }
                null
            } catch (e: Exception) { e.toString() }
            ui.post {
                dialog.dismiss()
                unpacking = false
                if (error != null) message(getString(R.string.unpacking_kit), error)
                refresh()
            }
        }.start()
    }

    // ---- building a game's code on the phone (cpu/game_build.h through the core)

    private fun build(g: Game) {
        // an Xbox 360 game: hours of compiling on a phone; said first (a stopped build goes on
        // from where it was the next time: the compiled parts are kept, tools/build_xbox_code.py)
        if (g.console.isNotEmpty()) {
            MaterialAlertDialogBuilder(this).setTitle(R.string.build_x360_title)
                .setMessage(R.string.build_x360_text)
                .setPositiveButton(R.string.build_code) { _, _ -> startBuild(g) }
                .setNegativeButton(android.R.string.cancel, null).show()
            return
        }
        startBuild(g)
    }

    private fun startBuild(g: Game) {
        val error = NativeLibrary.buildStart(g.id)
        if (error.isNotEmpty()) { message(getString(R.string.build_code), error); return }
        // the build goes on in the background (BuildService), its notification showing how far
        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) != android.content.pm.PackageManager.PERMISSION_GRANTED)
            askNotifications.launch(android.Manifest.permission.POST_NOTIFICATIONS)
        BuildService.start(this, g.id, g.title)
        buildTitle = g.title
        buildDialog()
    }

    /** Build all: the games whose code needs building (not built, built by an older version, or
     *  not with their code mods), picked, then built one after another (cpu/build_queue.h). */
    private fun buildAll() {
        if (BuildService.running) { buildDialog(); return }
        val wait = MaterialAlertDialogBuilder(this).setTitle(R.string.build_all)
            .setView(LinearProgressIndicator(this).apply { isIndeterminate = true; setPadding(dp(24), dp(16), dp(24), 0) })
            .setCancelable(false).show()
        Thread {
            val rows = NativeLibrary.buildAllFind().map { it.split('\t') }.filter { it.size >= 3 }
            ui.post {
                wait.dismiss()
                if (rows.isEmpty()) { message(getString(R.string.build_all), getString(R.string.build_all_none)); return@post }
                val picked = BooleanArray(rows.size) { true }
                MaterialAlertDialogBuilder(this).setTitle(R.string.build_all)
                    .setMultiChoiceItems(rows.map { "${it[1]} (${it[2]})" }.toTypedArray(), picked) { _, i, on -> picked[i] = on }
                    .setPositiveButton(R.string.build_all_start) { _, _ ->
                        val ids = rows.filterIndexed { i, _ -> picked[i] }.map { it[0] }.toTypedArray()
                        if (ids.isEmpty()) return@setPositiveButton
                        val error = NativeLibrary.buildAllStart(ids)
                        if (error.isNotEmpty()) { message(getString(R.string.build_all), error); return@setPositiveButton }
                        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) != android.content.pm.PackageManager.PERMISSION_GRANTED)
                            askNotifications.launch(android.Manifest.permission.POST_NOTIFICATIONS)
                        BuildService.start(this, "", getString(R.string.build_all))
                        buildTitle = getString(R.string.build_all)
                        buildDialog()
                    }
                    .setNegativeButton(android.R.string.cancel, null).show()
            }
        }.start()
    }

    private val askNotifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}
    private var buildTitle = ""
    private var buildShown: AlertDialog? = null

    /** The build's progress over the main screen (BuildService polls it; this shows what it read). */
    private fun buildDialog() {
        if (buildShown != null) return
        window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val bar = LinearProgressIndicator(this).apply { isIndeterminate = true }
        val what = TextView(this).apply { setPadding(0, 0, 0, dp(8)) }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(16), dp(24), 0)
            addView(what); addView(bar)
            addView(TextView(this@MainActivity).apply {
                text = getString(R.string.build_background)
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
                setPadding(0, dp(12), 0, 0)
            })
        }
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle(getString(R.string.building_title, buildTitle))
            .setView(box)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel) { _, _ -> NativeLibrary.buildCancel() }
            .setPositiveButton(R.string.hide) { _, _ -> }
            .show()
        buildShown = dialog
        val poll = object : Runnable {
            override fun run() {
                if (!dialog.isShowing) {
                    buildShown = null
                    window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    return
                }
                // [running, step, steps, done, total, text, finished, ok, message, log]
                val s = BuildService.state
                if (s != null) {
                    val done = s[3].toLong(); val total = s[4].toLong()
                    what.text = if (total > 0) "${s[5]} ($done / $total)" else s[5]
                    // (Build all: which game, of how many)
                    if (s.size > 10) what.text = getString(R.string.build_all_game, s[10], s[11], s[12]) + "\n" + what.text
                    if (total > 0) { bar.isIndeterminate = false; bar.max = 1000; bar.progress = (done * 1000 / total).toInt() }
                    else bar.isIndeterminate = true
                }
                if (!BuildService.running && s != null) {
                    dialog.dismiss()
                    buildShown = null
                    window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    refresh()
                    if (s[6] == "1" && s.size > 10) message(getString(R.string.build_all_done), s[8])
                    else if (s[6] == "1" && s[7] == "1") message(getString(R.string.build_code), getString(R.string.build_done, buildTitle))
                    else if (s[6] == "1") MaterialAlertDialogBuilder(this@MainActivity)
                        .setTitle(R.string.build_code)
                        .setMessage(getString(R.string.build_failed, s[8]))
                        .setPositiveButton(R.string.share_build_log) { _, _ -> share(listOf(File(s[9])).filter { it.isFile }) }
                        .setNegativeButton(android.R.string.ok, null).show()
                    return
                }
                ui.postDelayed(this, 300)
            }
        }
        ui.postDelayed(poll, 300)
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    // ---- the game list

    private fun games(): List<Game> = NativeLibrary.listGames().mapNotNull { row ->
        val f = row.split('\t')
        if (f.size < 7) null else Game(f[0], f[1], f[2], f[3], f[4], f[5], f[6] == "1", f.getOrNull(7) == "1", f.getOrNull(8) == "1",
                                  f.getOrNull(9) ?: "", f.getOrNull(10) ?: "", f.getOrNull(11) ?: "",
                                  f.getOrNull(12) == "1", f.getOrNull(13) == "1")
    }

    private var discs: List<Library.Disc> = emptyList()   // the game folders, as last searched
    private var scanning = false

    private fun refresh() {
        list.removeAllViews()
        val games = games()
        val installed = games.map { it.id }.toSet()
        val others = discs.filter { it.gameId !in installed }.distinctBy { it.gameId }
        if (games.isEmpty() && others.isEmpty()) {
            list.addView(TextView(this).apply {
                text = getString(if (Library.folders(this@MainActivity).isEmpty()) R.string.no_games else R.string.no_games_folders)
                gravity = Gravity.CENTER
                setPadding(dp(16), dp(48), dp(16), dp(16))
            })
        }
        for (g in games) list.addView(card(g), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
        // the game folders' discs that aren't installed yet, as the desktop's game list shows them
        if (others.isNotEmpty()) {
            list.addView(TextView(this).apply {
                text = getString(R.string.in_game_folders)
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleSmall)
                setPadding(dp(4), dp(20), dp(4), dp(4))
            })
            for (d in others) list.addView(discCard(d), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
        }
    }

    /** The game folders searched again (in the background), then the list. */
    private fun scanFolders() {
        if (scanning || Library.folders(this).isEmpty()) return
        scanning = true
        Thread {
            val found = try { Library.scan(this) } catch (_: Exception) { discs }
            ui.post { scanning = false; discs = found; if (!isFinishing) refresh() }
        }.start()
    }

    /** A picture at the start of a card (loaded in the background). */
    private fun artView(art: () -> String): android.widget.ImageView {
        val v = android.widget.ImageView(this).apply {
            scaleType = android.widget.ImageView.ScaleType.FIT_CENTER
            setPadding(dp(12), dp(8), 0, dp(8))
        }
        Thread {
            val bmp = Library.picture(art())
            if (bmp != null) ui.post { v.setImageBitmap(bmp) }
        }.start()
        return v
    }

    private fun withArt(box: View, art: () -> String): View {
        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        // (a GameCube banner is 96×32, a Wii icon or a built game's icon square: 160×72 dp shows a
        // banner at 1.5× and an icon at 56 dp; the old 104×44 left a banner about 84 dp wide)
        row.addView(artView(art), LinearLayout.LayoutParams(dp(160), dp(72)))
        row.addView(box, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
        return row
    }

    private fun discCard(d: Library.Disc): View {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(12), dp(16), dp(12)) }
        box.addView(TextView(this).apply {
            text = d.title.ifEmpty { d.name }
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleMedium)
        })
        box.addView(TextView(this).apply {
            text = "${d.gameId} · ${getString(if (d.known) R.string.status_not_installed else R.string.status_not_installed_exp)} · ${d.name}"
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
        })
        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.END }
        buttons.addView(MaterialButton(this).apply {
            text = getString(R.string.install)
            setOnClickListener { install(d.uri) }
        })
        box.addView(buttons, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        return MaterialCardView(this).apply { addView(withArt(box) { d.art }) }
    }

    /** Game folders: add one (Android's folder picker) or remove one. */
    private fun foldersDialog() {
        val folders = Library.folders(this)
        val names = folders.map { Library.describe(it) }.toTypedArray()
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.game_folders)
            .setMessage(if (folders.isEmpty()) getString(R.string.game_folders_about) else null)
            .setItems(if (folders.isEmpty()) null else names) { _, which ->
                MaterialAlertDialogBuilder(this).setTitle(names[which]).setMessage(R.string.game_folder_remove_ask)
                    .setPositiveButton(R.string.remove) { _, _ ->
                        Library.removeFolder(this, folders[which]); discs = emptyList(); refresh(); scanFolders()
                    }
                    .setNegativeButton(android.R.string.cancel, null).show()
            }
            .setPositiveButton(R.string.game_folder_add) { _, _ -> pickFolder.launch(null) }
            .setNeutralButton(R.string.rescan) { _, _ -> scanFolders() }
            .setNegativeButton(R.string.close, null)
            .show()
    }

    private val pickFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) { Library.addFolder(this, uri); scanFolders() }
    }

    private fun card(g: Game): View {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(12), dp(16), dp(12)) }
        box.addView(TextView(this).apply {
            text = g.title
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleMedium)
        })
        box.addView(TextView(this).apply {
            // the status the desktop hub's game list shows (ui/game_list.cpp): Not built yet,
            // Experimental (a game nobody has played yet), or Functional (also an experimental
            // game we have played: the tested-games list, install/tested_games.h)
            val status = getString(when { !g.hasCode -> R.string.status_not_built
                                          g.experimental && g.tested != "plays" -> R.string.experimental
                                          else -> R.string.status_functional })
            text = "${g.release} · ${g.id} · $status"
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
        })
        // an experimental game we have tried: what we saw, before it is built (as the hub shows it)
        if (g.experimental && g.testedText.isNotEmpty() && !g.hasCode) box.addView(TextView(this).apply {
            text = g.testedText
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
        })
        // The buttons go under the picture and title, across the whole card, a few to a row,
        // each row right-aligned with the main action (Build / Play) last. (Next to the picture
        // a phone has room for about two: one long row there squeezed Build game code to a
        // letter per line, wrapped Settings, and pushed Play off the card.)
        val actions = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(8), 0, dp(8), dp(8)) }
        fun row(vararg views: View?) {
            val r = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.END }
            for (v in views) if (v != null) r.addView(v, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))
            if (r.childCount > 0) actions.addView(r, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        fun textButton(label: Int, click: () -> Unit) =
            MaterialButton(this, null, androidx.appcompat.R.attr.borderlessButtonStyle).apply {
                text = getString(label); setOnClickListener { click() }
            }
        fun mainButton(label: Int, click: () -> Unit) =
            MaterialButton(this).apply { text = getString(label); setOnClickListener { click() } }
        // Mods (GameCube/Wii games' mods and cheats) and Settings
        row(if (g.console.isEmpty()) textButton(R.string.mods) { startActivity(ModsActivity.intent(this@MainActivity, g.id, g.data, "${g.title} (${g.release})")) } else null,
            textButton(R.string.settings) {
                startActivity(SettingsActivity.intent(this@MainActivity, g.id, "${g.title} (${g.release})").putExtra(SettingsActivity.EXTRA_DATA, g.data))
            })
        // another console's game (Xbox 360): built here when the APK has the Xbox 360 build kit
        // (tools/package_android.sh -x; batch 12 stage 3), as a GameCube/Wii game is
        val canBuild = BuildKit.inApk(this) && (g.console.isEmpty() || g.kitBuilds)
        if (!g.hasCode) {
            // the game's code: built here from the installed disc, or (for testing) one built on a PC
            row(textButton(R.string.import_code) { importFor = g; pickCode.launch(arrayOf("*/*")) })
            if (canBuild) row(mainButton(R.string.build_code) { build(g) })
        } else {
            // code mods that are on and not built in yet: the game's code again, with them; an
            // Xbox 360 game's library from an older kit or from a PC: built again here
            row(if (g.modsUnbuilt && canBuild) textButton(R.string.build_with_mods) { build(g) }
                else if (g.console.isNotEmpty() && g.outdated && canBuild) textButton(R.string.build_again) { build(g) }
                else null,
                mainButton(R.string.play) { play(g) })
        }
        val content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        content.addView(withArt(box) { NativeLibrary.gameArt(g.id, g.data) })
        content.addView(actions, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        return MaterialCardView(this).apply { addView(content) }
    }

    private fun play(g: Game) = startGame(g.data, g.id, "${g.title} (${g.release})")

    private fun startGame(data: String, release: String?, title: String?) {
        startActivity(Intent(this, GameActivity::class.java).putExtra(GameActivity.EXTRA_DATA, data)
            .putExtra(GameActivity.EXTRA_RELEASE, release).putExtra(GameActivity.EXTRA_TITLE, title)
            .putExtra(GameActivity.EXTRA_LAYOUT, if (release != null) NativeLibrary.touchLayout(release) else "gc")
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    }

    // ---- installing a game from a disc image

    private fun install(uri: Uri) {
        val pfd = try { contentResolver.openFileDescriptor(uri, "r") } catch (e: Exception) { null }
        if (pfd == null) { message(getString(R.string.install_disc), getString(R.string.cant_open)); return }
        val bar = LinearProgressIndicator(this).apply { isIndeterminate = true; setPadding(dp(24), dp(16), dp(24), 0) }
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle(R.string.installing)
            .setView(bar)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel) { _, _ -> NativeLibrary.installCancel() }
            .show()
        // progress: polled from the installer while it runs
        val poll = object : Runnable {
            override fun run() {
                val p = NativeLibrary.installProgress()
                if (p[1] > 0) { bar.isIndeterminate = false; bar.max = 1000; bar.progress = (p[0] * 1000 / p[1]).toInt() }
                ui.postDelayed(this, 250)
            }
        }
        ui.post(poll)
        Thread {
            val error = NativeLibrary.installDisc("/proc/self/fd/${pfd.fd}")
            pfd.close()
            ui.post {
                ui.removeCallbacks(poll)
                dialog.dismiss()
                refresh()
                when {
                    error.isEmpty() -> {}
                    error.startsWith("key-") -> {
                        // "key-<which>: <why>"
                        val which = error.substring(4).substringBefore(':').toIntOrNull() ?: NativeLibrary.KEY_WII
                        MaterialAlertDialogBuilder(this).setTitle(getString(R.string.key_needed, keyName(which)))
                            .setMessage(error.substringAfter(": "))
                            .setPositiveButton(R.string.enter_key) { _, _ -> keyDialog(which) }
                            .setNegativeButton(android.R.string.cancel, null).show()
                    }
                    else -> message(getString(R.string.install_disc), error)
                }
            }
        }.start()
    }

    // ---- the console keys (the player's own: typed or pasted in, or from their key file; none is
    // included): the Wii common key, the Xbox 360 executable key

    private fun keyName(which: Int) =
        getString(if (which == NativeLibrary.KEY_XBOX360) R.string.xbox360_key else R.string.wii_key)

    private fun keyDialog(which: Int) {
        val wii = which == NativeLibrary.KEY_WII
        val field = TextInputEditText(this).apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS or
                InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            typeface = Typeface.MONOSPACE
            isSingleLine = true
        }
        val box = TextInputLayout(this).apply {
            hint = getString(R.string.key_hint, keyName(which))
            addView(field)
            setPadding(dp(24), dp(8), dp(24), 0)
        }
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle(keyName(which))
            .setMessage(if (NativeLibrary.haveKey(which)) getString(R.string.key_have, keyName(which))
                        else getString(if (wii) R.string.wii_key_enter else R.string.xbox360_key_enter))
            .setView(box)
            .setPositiveButton(R.string.save, null)
            .setNeutralButton(R.string.choose_key) { _, _ -> keyPicked = which; pickKey.launch(arrayOf("*/*")) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
        // (checked before it closes: a wrong key keeps the box open with the reason under it)
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val error = NativeLibrary.setKeyText(which, field.text?.toString() ?: "")
            if (error.isEmpty()) {
                dialog.dismiss()
                message(keyName(which), getString(R.string.key_saved, keyName(which)))
            } else box.error = error
        }
    }

    private fun setKey(uri: Uri) {
        val error = contentResolver.openFileDescriptor(uri, "r")?.use { NativeLibrary.setKeyFile(keyPicked, "/proc/self/fd/${it.fd}") }
            ?: getString(R.string.cant_open)
        message(keyName(keyPicked), error.ifEmpty { getString(R.string.key_saved, keyName(keyPicked)) })
    }

    // ---- a game's code library built elsewhere (a stop-gap until the app builds it on the phone)

    private fun importCode(uri: Uri, g: Game) {
        val error = contentResolver.openFileDescriptor(uri, "r")?.use {
            NativeLibrary.importGameCode("/proc/self/fd/${it.fd}", g.codePath)
        } ?: getString(R.string.cant_open)
        message(getString(R.string.import_code), error.ifEmpty { getString(R.string.code_imported, g.title) })
        refresh()
    }

    // ---- Share log: the game's log (RecompArch.log, from the last game played) and the newest
    // crash report's files, to whichever app the player picks (email, a chat, Drive...)

    private fun shareLog() {
        val files = ArrayList<File>()
        File(filesDir, "RecompArch.log").takeIf { it.isFile }?.let { files.add(it) }
        File(filesDir, CrashLog.FILE).takeIf { it.isFile }?.let { files.add(it) }   // the app's own crashes
        File(filesDir, "crash_reports").listFiles()?.filter { it.isDirectory }?.maxByOrNull { it.lastModified() }
            ?.listFiles()?.filter { it.isFile && it.length() < (32L shl 20) }?.let { files.addAll(it) }
        // the newest game code build's log (games/<game>/game_code/<id>-build.log)
        File(filesDir, "games").listFiles()?.flatMap { File(it, "game_code").listFiles()?.toList() ?: emptyList() }
            ?.filter { it.isFile && it.name.endsWith("-build.log") }?.maxByOrNull { it.lastModified() }?.let { files.add(it) }
        share(files)
    }

    // ---- Share FIFO recording: the newest recording made with the game menu's "Start/stop FIFO
    // recording" (games/<game>/fifo/<id>_<time>.rafifo, runtime/input/hotkeys.cpp). The app's
    // files are private, so this is the only way to get one off the phone for --fifo-play.

    private fun shareFifo() {
        val newest = File(filesDir, "games").listFiles()
            ?.flatMap { File(it, "fifo").listFiles()?.toList() ?: emptyList() }
            ?.filter { it.isFile && it.name.endsWith(".rafifo") }?.maxByOrNull { it.lastModified() }
        if (newest == null) { message(getString(R.string.share_fifo), getString(R.string.no_fifo)); return }
        share(listOf(newest), "application/octet-stream", R.string.share_fifo)
    }

    private fun share(files: List<File>, type: String = "text/plain", title: Int = R.string.share_log) {
        if (files.isEmpty()) { message(getString(R.string.share_log), getString(R.string.no_log)); return }
        val uris = ArrayList<Uri>(files.map { FileProvider.getUriForFile(this, "$packageName.files", it) })
        val send = Intent(Intent.ACTION_SEND_MULTIPLE).setType(type)
            .putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        startActivity(Intent.createChooser(send, getString(title)))
    }

    private fun about() = message(getString(R.string.about), getString(R.string.credits))

    private fun message(title: String, text: String) {
        MaterialAlertDialogBuilder(this).setTitle(title).setMessage(text).setPositiveButton(android.R.string.ok, null).show()
    }
}
