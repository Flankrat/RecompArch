// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Intent
import android.content.res.Configuration
import android.graphics.drawable.Drawable
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.FileProvider
import androidx.core.view.ViewCompat
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File

/**
 * The app's main screen: the installed games (Play), the games in the player's folders that aren't
 * installed yet, the choice of one console's games (from as many consoles on as in the desktop hub),
 * and installing games. Runs in the app's main process; the game runs in its own (GameActivity).
 */
class MainActivity : AppCompatActivity() {
    companion object {
        // the game menu's Reset: start this game again once its process has ended
        const val EXTRA_RESTART_DATA = "restart_data"
        const val EXTRA_RESTART_RELEASE = "restart_release"
        const val EXTRA_RESTART_TITLE = "restart_title"
    }

    private lateinit var list: RecyclerView
    private lateinit var consoleBar: WrapRow          // the choice of a console above the games ...
    private lateinit var consoleButton: MaterialButton
    private lateinit var consoleSide: LinearLayout    // ... or, where there is room, beside them
    private lateinit var sideScroll: ScrollView
    private var rows: List<Any> = emptyList()         // what the list shows: Heading, GameRow, Library.Disc, String
    private val ui = Handler(Looper.getMainLooper())
    private var importFor: GameRow? = null    // the game a picked code library is for

    // ---- the file pickers (Android's own: the app needs no storage permission). A picked file
    // is read through its descriptor, /proc/self/fd/<n>, which the core opens like any path.
    private val pickDisc = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let { install(listOf(it)) } }
    private val showFound = registerForActivityResult(FoundGamesActivity.Pick()) { if (it.isNotEmpty()) install(it) }
    private val keys = PlayerKeys(this) { scanFolders() }   // (the game folders' games may have waited for it)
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
            // (as the desktop hub's Options > Consoles: a page for each, with its own settings)
            menu.add(R.string.consoles).setOnMenuItemClickListener { startActivity(ConsolesActivity.intent(this@MainActivity)); true }
            menu.add(R.string.controllers).setOnMenuItemClickListener { startActivity(ControllersActivity.intent(this@MainActivity)); true }
            // (as the desktop hub's Tools > Save Manager: every installed game's saves, importing them)
            menu.add(R.string.save_manager).setOnMenuItemClickListener { startActivity(SaveManagerActivity.intent(this@MainActivity)); true }
            if (NativeLibrary.takesKeys()) {
                menu.add(R.string.wii_key).setOnMenuItemClickListener { keys.ask(NativeLibrary.KEY_WII); true }
                menu.add(R.string.xbox360_key).setOnMenuItemClickListener { keys.ask(NativeLibrary.KEY_XBOX360); true }
            }
            menu.add(R.string.share_log).setOnMenuItemClickListener { shareLog(); true }
            menu.add(R.string.share_fifo).setOnMenuItemClickListener { shareFifo(); true }
            menu.add(R.string.update_check).setOnMenuItemClickListener { Updater.checkNow(this@MainActivity); true }
            menu.add(R.string.credits_title).setOnMenuItemClickListener { startActivity(CreditsActivity.intent(this@MainActivity)); true }
            menu.add(R.string.about).setOnMenuItemClickListener { about(); true }
        }
        root.addView(toolbar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        root.addView(consoleChoice(), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        list = RecyclerView(this).apply {
            id = R.id.games_list
            layoutManager = LinearLayoutManager(this@MainActivity)
            adapter = Rows()
            clipToPadding = false
            setPadding(dp(16), 0, dp(16), dp(16))
        }
        consoleSide = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(8), dp(8), dp(8), dp(8)) }
        sideScroll = ScrollView(this).apply { addView(consoleSide) }
        root.addView(LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(sideScroll, LinearLayout.LayoutParams(dp(240), MATCH_PARENT))
            addView(list, LinearLayout.LayoutParams(0, MATCH_PARENT, 1f))
        }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        val installButton = MaterialButton(this).apply {
            text = getString(R.string.install_disc)
            setOnClickListener { pickDisc.launch(arrayOf("*/*")) }
        }
        root.addView(installButton, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
            setMargins(dp(16), dp(8), dp(16), dp(16))
        })
        keepClearOfBars(root)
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

    private var resumed = false

    override fun onPause() {
        resumed = false
        super.onPause()
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        refresh()
        if (BuildService.running) buildDialog()
        showInstall()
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

    private fun build(g: GameRow) {
        // an Xbox 360 game: hours of compiling on a phone; said first (a stopped build goes on
        // from where it was the next time: the compiled parts are kept, tools/build_xbox_code.py)
        if (g.family.isNotEmpty()) {
            MaterialAlertDialogBuilder(this).setTitle(R.string.build_x360_title)
                .setMessage(R.string.build_x360_text)
                .setPositiveButton(R.string.build_code) { _, _ -> startBuild(g) }
                .setNegativeButton(android.R.string.cancel, null).show()
            return
        }
        startBuild(g)
    }

    private fun startBuild(g: GameRow) {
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
            val all = NativeLibrary.buildAllFind().map { it.split('\t') }.filter { it.size >= 3 }
            ui.post {
                wait.dismiss()
                // (with a console chosen: its games, as the desktop's "Build all its games")
                val mine = HubData.games.orEmpty().filter { it.standing.console == console }.map { it.id }.toSet()
                val rows = if (console.isEmpty()) all else all.filter { it[0] in mine }
                if (rows.isEmpty()) { message(getString(R.string.build_all), getString(R.string.build_all_none)); return@post }
                val picked = BooleanArray(rows.size) { true }
                MaterialAlertDialogBuilder(this).setTitle(if (console.isEmpty()) getString(R.string.build_all) else getString(R.string.build_all_of, console))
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

    // ---- the choice of a console (Hub.kt ConsoleChoice; the desktop hub's console list)

    private var console = ""   // the console whose games are shown, by name; "" all
    private var consoleCounts: Map<String, Int> = emptyMap()

    private fun consoleChoice(): View {
        console = AppSettings.console(this)
        val arrow: Drawable? = getDrawable(R.drawable.ic_drop_down)
        consoleButton = MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
            setCompoundDrawablesRelativeWithIntrinsicBounds(null, null, arrow, null)
            setOnClickListener { pickConsole() }
            // (R1 / L1 change it while something else has the focus: said then)
            ViewCompat.setAccessibilityLiveRegion(this, ViewCompat.ACCESSIBILITY_LIVE_REGION_POLITE)
        }
        consoleBar = WrapRow(this, gap = dp(8)).apply {
            setPadding(dp(16), 0, dp(16), 0)
            addView(consoleButton)
            addView(MaterialButton(this@MainActivity, null, androidx.appcompat.R.attr.borderlessButtonStyle).apply {
                text = getString(R.string.console_settings)
                setOnClickListener { openConsolePage() }
            })
        }
        return consoleBar
    }

    private fun label(name: String, games: Int) = getString(R.string.console_count, name.ifEmpty { getString(R.string.all_games) }, games)
    private fun gamesInAll() = (HubData.games?.size ?: 0) + notInstalled().size

    private fun pickConsole() {
        val names = listOf("") + consoleCounts.keys
        MaterialAlertDialogBuilder(this).setTitle(R.string.consoles)
            .setSingleChoiceItems(names.map { label(it, consoleCounts[it] ?: gamesInAll()) }.toTypedArray(), names.indexOf(console)) { d, i ->
                d.dismiss()
                chooseConsole(names[i])
            }
            .setNegativeButton(android.R.string.cancel, null).show()
    }

    private fun chooseConsole(name: String) {
        console = name
        AppSettings.setConsole(this, name)
        showRows()
        list.scrollToPosition(0)
    }

    private fun openConsolePage() {
        val c = HubData.consoleNamed(console)
        startActivity(if (c != null) SettingsActivity.console(this, c) else ConsolesActivity.intent(this))
    }

    /** A controller's L1 / R1: the previous or next console. */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val step = when (event.keyCode) { KeyEvent.KEYCODE_BUTTON_R1 -> 1; KeyEvent.KEYCODE_BUTTON_L1 -> -1; else -> 0 }
        if (step == 0 || !ConsoleChoice.shown(consoleCounts, HubData.consoleListFrom)) return super.dispatchKeyEvent(event)
        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) chooseConsole(ConsoleChoice.next(console, consoleCounts, step))
        return true
    }

    /** The choice drawn: a button over the list, or (from 840 dp on: a tablet, an unfolded phone) a list beside it. */
    private fun showConsoleChoice() {
        val shown = ConsoleChoice.shown(consoleCounts, HubData.consoleListFrom)
        val wide = resources.configuration.screenWidthDp >= 840
        consoleBar.visibility = if (shown && !wide) View.VISIBLE else View.GONE
        sideScroll.visibility = if (shown && wide) View.VISIBLE else View.GONE
        if (!shown) return
        consoleButton.text = label(console, consoleCounts[console] ?: gamesInAll())
        if (!wide) return
        val focused = consoleSide.findFocus()?.tag
        consoleSide.removeAllViews()
        for (name in listOf("") + consoleCounts.keys)
            consoleSide.addView(sideRow(label(name, consoleCounts[name] ?: gamesInAll()), name == console) { chooseConsole(name) }.apply {
                tag = name
                if (name == focused) post { requestFocus() }
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        consoleSide.addView(sideRow(getString(R.string.console_settings), false) { openConsolePage() },
            LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(12) })
    }

    private fun sideRow(label: String, chosen: Boolean, click: () -> Unit) = MaterialButton(this, null,
        if (chosen) com.google.android.material.R.attr.materialButtonTonalStyle else androidx.appcompat.R.attr.borderlessButtonStyle).apply {
        text = label
        isSelected = chosen   // (a screen reader says so)
        gravity = Gravity.START or Gravity.CENTER_VERTICAL
        setOnClickListener { click() }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)   // (turned, folded: AndroidManifest.xml; the screen stays)
        showRows()
    }

    // ---- the game list

    private class Heading(val text: String)

    private var found = Library.Found()   // the game folders, as last searched
    private var scanning = false
    private var scanAgain = false         // a folder was added while they were being searched
    private var newFolder: Uri? = null    // the folder just added: what is in it is shown once it is searched
    private val standings = HashMap<String, FileStanding>()
    private fun standing(d: Library.Disc): FileStanding {
        val s = standings.getOrPut(d.gameId) { FileStanding.parse(NativeLibrary.fileStatus(d.gameId)) }
        // (without the key its ID, which tells the console, may be missing)
        return if (d.needsKey.isEmpty()) s else s.copy(standing = s.standing.copy(console = d.needsKey, status = getString(R.string.needs_key, d.needsKey)))
    }

    /** The game folders' games that aren't installed, each once. */
    private fun notInstalled(): List<Library.Disc> {
        val installed = HubData.games.orEmpty().map { it.id }.toSet()
        return found.discs.filter { it.gameId !in installed }.distinctBy { it.gameId.ifEmpty { it.uri.toString() } }
    }

    /** The installed games read again. Only while this screen is in front: reading them puts each game's
     *  settings in use, and a settings screen over this one is changing one's. */
    private fun refresh() {
        if (!resumed) return
        HubData.readGames()
        showRows()
    }

    /** What the list shows, from what was last read. */
    private fun showRows() {
        val games = HubData.games.orEmpty()
        val others = notInstalled()
        consoleCounts = ConsoleChoice.counts(games.map { it.standing.console } + others.map { standing(it).standing.console })
        // (the chosen console's last game is gone: all of them. What was chosen stays remembered: its games
        // may only not have been found yet)
        val chosen = ConsoleChoice.valid(AppSettings.console(this), consoleCounts, HubData.consoleListFrom)
        console = chosen
        fun shown(name: String) = chosen.isEmpty() || name == chosen
        val out = ArrayList<Any>()
        if (games.isEmpty() && others.isEmpty())
            out.add(getString(if (Library.folders(this).isEmpty()) R.string.no_games else R.string.no_games_folders))
        out.addAll(games.filter { shown(it.standing.console) })
        // the game folders' games that aren't installed yet, as the desktop's game list shows them
        val more = others.filter { shown(standing(it).standing.console) }
        if (more.isNotEmpty()) out.add(Heading(getString(R.string.in_game_folders)))
        out.addAll(more)
        rows = out
        showConsoleChoice()
        list.adapter?.notifyDataSetChanged()
    }

    /** The list's rows: a card is made when it comes into view. */
    private inner class Rows : RecyclerView.Adapter<Rows.Holder>() {
        inner class Holder(val box: FrameLayout) : RecyclerView.ViewHolder(box)

        init { setHasStableIds(true) }   // (the focus of a controller stays on its card when the list is read again)
        override fun getItemId(position: Int): Long = when (val r = rows[position]) {
            is GameRow -> "game ${r.data}"
            is Library.Disc -> "file ${r.uri}"
            is Heading -> "heading"
            else -> "text"
        }.let { id -> id.fold(1125899906842597L) { h, c -> 31 * h + c.code } }

        override fun getItemCount() = rows.size
        override fun onCreateViewHolder(parent: ViewGroup, viewType: Int) = Holder(FrameLayout(parent.context).apply {
            layoutParams = RecyclerView.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) }
        })

        override fun onBindViewHolder(holder: Holder, position: Int) {
            holder.box.removeAllViews()
            holder.box.addView(when (val r = rows[position]) {
                is GameRow -> card(r)
                is Library.Disc -> discCard(r)
                is Heading -> heading(r.text)
                else -> text(r as String).apply { gravity = Gravity.CENTER; setPadding(dp(16), dp(48), dp(16), dp(16)) }
            })
        }
    }

    /** The game folders searched again (in the background), then the list. */
    private fun scanFolders() {
        if (scanning) { scanAgain = true; return }
        val folders = Library.folders(this)
        if (folders.isEmpty()) return
        scanning = true
        val added = newFolder
        val app = applicationContext
        Thread {
            val new = try { Library.scan(app) } catch (_: Exception) { found }
            ui.post {
                scanning = false
                if (Library.folders(app) == folders) found = new   // (else a folder removed meanwhile would come back)
                if (isDestroyed) return@post
                if (HubData.games != null) showRows()
                if (scanAgain) { scanAgain = false; scanFolders() }
                else if (added != null) { newFolder = null; showFoundGames(added) }
            }
        }.start()
    }

    /** What is in a folder just added (ui/found_games.h, as in the desktop hub): a line per file. */
    private fun showFoundGames(folder: Uri) {
        fun here(files: List<Uri>) = files.map { found.addressIn(folder, it).toString() }.toTypedArray()
        val games = HubData.games.orEmpty().map { "${it.id}\t${it.title}\t${it.standing.console}\t\t1\t0" } + notInstalled().map {
            val s = standing(it)
            "${it.gameId}\t${it.title.ifEmpty { it.name }}\t${s.standing.console}\t${found.addressIn(folder, it.uri)}\t0\t${if (s.unplayable) 1 else 0}"
        }
        HubData.found = NativeLibrary.foundGames(arrayOf(Library.documentsIn(folder)), found.discs.map { "${found.addressIn(folder, it.uri)}\t${it.gameId}\t${it.needsKey}" }.toTypedArray(),
            here(found.unknown), here(found.crashed), here(found.locked), games.toTypedArray())
            .mapNotNull { FoundRow.parse(it) }.map { if (it.state == "needskey") it.copy(why = keys.why(it.console)) else it }
        if (HubData.found.isEmpty()) message(getString(R.string.games_found), getString(R.string.games_found_none))
        else showFound.launch(Unit)
    }

    private val pictures = java.util.concurrent.Executors.newFixedThreadPool(2)   // (a fast scroll asks for many)

    /** What stands in front of a card's title: the game's picture (loaded in the background), or its drawn label. */
    private fun artView(title: String, art: () -> String): View {
        val box = FrameLayout(this).apply {
            setPadding(dp(12), dp(8), 0, dp(8))
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS   // (the title says it)
        }
        pictures.execute {
            val bmp = Library.picture(art())
            ui.post {
                if (bmp != null) box.addView(ImageView(this).apply { scaleType = ImageView.ScaleType.FIT_CENTER; setImageBitmap(bmp) })
                else box.addView(LabelView(this, title), FrameLayout.LayoutParams(dp(104), MATCH_PARENT, Gravity.CENTER))
            }
        }
        return box
    }

    private fun withArt(box: View, title: String, art: () -> String): View {
        // (large text on a narrow screen: the title needs the whole width, so the picture stands above it)
        val config = resources.configuration
        val above = config.fontScale > 1.3f && config.screenWidthDp < 600
        val row = LinearLayout(this).apply {
            orientation = if (above) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
            gravity = if (above) Gravity.START else Gravity.CENTER_VERTICAL
        }
        // (a GameCube banner is 96×32, a Wii icon or a built game's icon square: 160×72 dp shows a
        // banner at 1.5× and an icon at 56 dp; the old 104×44 left a banner about 84 dp wide)
        row.addView(artView(title, art), LinearLayout.LayoutParams(dp(160), dp(72)))
        row.addView(box, if (above) LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT) else LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
        return row
    }

    /** A game's title, its console and version, and the two things said about it: status and compatibility. */
    private fun about(title: String, details: List<String>, s: Standing, note: String): View {
        val line = details.filter { it.isNotEmpty() }.joinToString(" · ")
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(12), dp(16), dp(12)) }
        box.addView(text(title, com.google.android.material.R.style.TextAppearance_Material3_TitleMedium))
        box.addView(text(line, com.google.android.material.R.style.TextAppearance_Material3_BodySmall))
        val said = WrapRow(this, gap = dp(8)).apply { setPadding(0, dp(4), 0, 0) }
        said.addView(text(s.status, com.google.android.material.R.style.TextAppearance_Material3_LabelLarge))
        if (s.compat.isNotEmpty()) said.addView(badge(s.compat, s.runsWell))
        box.addView(said)
        if (note.isNotEmpty()) box.addView(text(note, com.google.android.material.R.style.TextAppearance_Material3_BodySmall).apply { setPadding(0, dp(4), 0, 0) })
        // one stop for a screen reader, with what is a colour or an outline here in words
        box.contentDescription = listOf(title, line, getString(R.string.said_status, s.status),
            if (s.compat.isEmpty()) "" else getString(R.string.said_compat, s.compat), note).filter { it.isNotEmpty() }.joinToString(". ")
        for (i in 0 until box.childCount) box.getChildAt(i).importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        ViewCompat.setScreenReaderFocusable(box, true)
        return box
    }

    private fun textButton(label: Int, title: String, click: () -> Unit) =
        MaterialButton(this, null, androidx.appcompat.R.attr.borderlessButtonStyle).apply { say(label, title); setOnClickListener { click() } }
    private fun mainButton(label: Int, title: String, click: () -> Unit) =
        MaterialButton(this).apply { say(label, title); setOnClickListener { click() } }
    /** A button's words, and with the game's name for a screen reader: every card has the same buttons. */
    private fun MaterialButton.say(label: Int, title: String) {
        id = label   // (the list gives a controller's focus back to the button with this id when it is read again)
        text = getString(label)
        contentDescription = getString(R.string.button_of_game, text, title)
    }

    /** A card: what the game is, and under it its buttons across the whole width, the main one last. (Next to
     *  the picture a phone has room for about two: one long row there squeezed Build game code to a letter
     *  per line, wrapped Settings, and pushed Play off the card.) */
    private fun gameCard(title: String, about: View, art: () -> String, vararg buttons: View?): View {
        val actions = WrapRow(this, atEnd = true).apply { setPadding(dp(8), 0, dp(8), dp(8)) }
        for (b in buttons) if (b != null) actions.addView(b)
        val content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        content.addView(withArt(about, title, art))
        if (actions.childCount > 0) content.addView(actions, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        return MaterialCardView(this).apply { addView(content) }
    }

    private fun discCard(d: Library.Disc): View {
        val title = d.title.ifEmpty { d.name }
        val s = standing(d)
        val note = if (d.needsKey.isEmpty()) s.testedText else keys.why(d.needsKey)
        return gameCard(title, about(title, listOf(s.standing.console, d.gameId, d.name), s.standing, note), { d.art },
            if (s.unplayable) null else mainButton(R.string.install, title) { install(listOf(d.uri)) })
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
                        Library.removeFolder(this, folders[which]); found = Library.Found(); refresh(); scanFolders()
                    }
                    .setNegativeButton(android.R.string.cancel, null).show()
            }
            .setPositiveButton(R.string.game_folder_add) { _, _ -> pickFolder.launch(null) }
            .setNeutralButton(R.string.rescan) { _, _ -> scanFolders() }
            .setNegativeButton(R.string.close, null)
            .show()
    }

    private val pickFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) { Library.addFolder(this, uri); newFolder = uri; scanFolders() }
    }

    private val kitInApk by lazy { BuildKit.inApk(this) }

    private fun card(g: GameRow): View {
        // another console's game (Xbox 360): built here when the APK has the Xbox 360 build kit
        // (tools/package_android.sh -x; batch 12 stage 3), as a GameCube/Wii game is
        val canBuild = kitInApk && (g.family.isEmpty() || g.kitBuilds)
        val name = "${g.title} (${g.release})"
        return gameCard(g.title,
            // (an experimental game we have tried: what we saw, before it is built, as the hub shows it)
            about(g.title, listOf(g.standing.console, g.release, g.id), g.standing, if (g.experimental && !g.hasCode) g.testedText else ""),
            { NativeLibrary.gameArt(g.id, g.data) },
            // Mods (GameCube/Wii games' mods and cheats) and Settings
            if (g.family.isEmpty()) textButton(R.string.mods, g.title) { startActivity(ModsActivity.intent(this, g.id, g.data, name)) } else null,
            textButton(R.string.settings, g.title) {
                startActivity(SettingsActivity.intent(this, g.id, name).putExtra(SettingsActivity.EXTRA_DATA, g.data)
                    .putExtra(SettingsActivity.EXTRA_CONSOLE, g.standing.consoleId))
            },
            // the game's code: built here from the installed disc, or (for testing) one built on a PC
            if (!g.hasCode) textButton(R.string.import_code, g.title) { importFor = g; pickCode.launch(arrayOf("*/*")) } else null,
            when {
                !g.hasCode -> if (canBuild) mainButton(R.string.build_code, g.title) { build(g) } else null
                // code mods that are on and not built in yet: the game's code again, with them; an
                // Xbox 360 game's library from an older kit or from a PC: built again here
                g.modsUnbuilt && canBuild -> textButton(R.string.build_with_mods, g.title) { build(g) }
                g.family.isNotEmpty() && g.outdated && canBuild -> textButton(R.string.build_again, g.title) { build(g) }
                else -> null
            },
            if (g.hasCode) mainButton(R.string.play, g.title) { play(g) } else null)
    }

    private fun play(g: GameRow) = startGame(g.data, g.id, "${g.title} (${g.release})")

    private fun startGame(data: String, release: String?, title: String?) {
        startActivity(Intent(this, GameActivity::class.java).putExtra(GameActivity.EXTRA_DATA, data)
            .putExtra(GameActivity.EXTRA_RELEASE, release).putExtra(GameActivity.EXTRA_TITLE, title)
            .putExtra(GameActivity.EXTRA_LAYOUT, if (release != null) NativeLibrary.touchLayout(release) else "gc")
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    }

    // ---- installing games from their files (InstallQueue: one after another, apart from this screen)

    private fun install(files: List<Uri>) {
        val titles = found.discs.associate { it.uri to it.title.ifEmpty { it.name } }
        val items = files.map { InstallQueue.Item(it, titles[found.foundAs(it)] ?: Library.nameOf(this, it).ifEmpty { getString(R.string.this_file) }) }
        val app = applicationContext
        val started = HubData.installs.start(items, { NativeLibrary.installBegin() }) { uri -> installOne(app, uri) }
        val busy = !started && HubData.installs.running
        showInstall()
        if (busy) message(getString(R.string.install_disc), getString(R.string.install_busy))
    }

    private fun installOne(app: android.content.Context, uri: Uri): String {
        val pfd = try { app.contentResolver.openFileDescriptor(uri, "r") } catch (_: Exception) { null } ?: return app.getString(R.string.cant_open)
        return pfd.use { NativeLibrary.installDisc("/proc/self/fd/${it.fd}", Library.nameOf(app, uri)) }
    }

    private var installShown: AlertDialog? = null

    /** The install's progress over this screen, and at its end what came of it; also when this screen was
     *  made again meanwhile. */
    private fun showInstall() {
        val queue = HubData.installs
        if (installShown != null || isFinishing) return
        if (!queue.running) { installsDone(); return }
        val bar = LinearProgressIndicator(this).apply { isIndeterminate = true }
        val what = text("").apply {
            setPadding(0, 0, 0, dp(12))
            ViewCompat.setAccessibilityLiveRegion(this, ViewCompat.ACCESSIBILITY_LIVE_REGION_POLITE)   // (each game is said once)
        }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(24), dp(16), dp(24), 0); addView(what); addView(bar) }
        window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle(R.string.installing)
            .setView(box)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel, null)
            .show()
        installShown = dialog
        // (the window stays until the one being installed has really stopped: nothing new can begin before)
        val cancel = dialog.getButton(AlertDialog.BUTTON_NEGATIVE)
        fun stopping() {
            cancel.isEnabled = false
            dialog.setTitle(R.string.install_stopping)
        }
        cancel.setOnClickListener { queue.cancel { NativeLibrary.installCancel() }; stopping() }
        if (queue.cancelled) stopping()
        // progress: polled from the installer while it runs
        ui.post(object : Runnable {
            override fun run() {
                if (isDestroyed) return
                if (!queue.running) {
                    installShown = null
                    if (dialog.isShowing) dialog.dismiss()
                    window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    if (resumed) installsDone()   // (else when this screen is in front again: onResume)
                    return
                }
                val now = queue.current?.title ?: ""
                val line = if (queue.count > 1) getString(R.string.install_n_of_m, queue.index + 1, queue.count, now) else now
                if (what.text.toString() != line) what.text = line
                val p = NativeLibrary.installProgress()
                if (p[1] > 0) { bar.isIndeterminate = false; bar.max = 1000; bar.progress = (p[0] * 1000 / p[1]).toInt() }
                ui.postDelayed(this, 250)
            }
        })
    }

    override fun onDestroy() {
        installShown?.dismiss()   // (the screen is made again: the new one shows it)
        installShown = null
        pictures.shutdown()
        super.onDestroy()
    }

    private fun installsDone() {
        val results = HubData.installs.takeResults() ?: return
        refresh()
        val failed = results.filter { it.error.isNotEmpty() }
        // "key-<which>: <why>"
        val key = failed.firstOrNull { it.error.startsWith("key-") }?.error
        val which = key?.substring(4)?.substringBefore(':')?.toIntOrNull()
        fun why(error: String) = if (error.startsWith("key-")) error.substringAfter(": ") else error
        when {
            failed.isEmpty() && results.size < 2 -> {}   // (its card is there)
            results.size < 2 && which != null -> askKey(which, why(failed[0].error))
            results.size < 2 -> message(getString(R.string.install_disc), failed[0].error)
            else -> {
                val good = results.size - failed.size
                val text = (listOf(resources.getQuantityString(R.plurals.n_installed, good, good)) +
                    failed.map { "${it.item.title}: ${why(it.error)}" }).joinToString("\n\n")
                val b = MaterialAlertDialogBuilder(this).setTitle(R.string.install_done).setMessage(text)
                    .setNegativeButton(R.string.close, null)
                if (which != null) b.setNeutralButton(R.string.enter_key) { _, _ -> keys.ask(which) }
                if (good > 0 && kitInApk) b.setPositiveButton(R.string.build_their_code) { _, _ -> buildAll() }
                b.show()
            }
        }
    }

    private fun askKey(which: Int, why: String) {
        MaterialAlertDialogBuilder(this).setTitle(getString(R.string.key_needed, keys.name(which)))
            .setMessage(why)
            .setPositiveButton(R.string.enter_key) { _, _ -> keys.ask(which) }
            .setNegativeButton(android.R.string.cancel, null).show()
    }

    // ---- a game's code library built elsewhere (a stop-gap until the app builds it on the phone)

    private fun importCode(uri: Uri, g: GameRow) {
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

    private fun about() {
        MaterialAlertDialogBuilder(this).setTitle(getString(R.string.about_title, BuildConfig.VERSION_NAME)).setMessage(R.string.about_text)
            .setPositiveButton(android.R.string.ok, null)
            .setNeutralButton(R.string.credits_title) { _, _ -> startActivity(CreditsActivity.intent(this)) }.show()
    }

    private fun message(title: String, text: String) {
        MaterialAlertDialogBuilder(this).setTitle(title).setMessage(text).setPositiveButton(android.R.string.ok, null).show()
    }
}
