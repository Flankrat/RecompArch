// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.content.Intent
import android.os.Bundle
import android.view.MenuItem
import android.provider.OpenableColumns
import androidx.activity.result.contract.ActivityResultContracts
import android.widget.FrameLayout
import android.widget.LinearLayout
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.SearchView
import androidx.core.content.ContextCompat
import androidx.preference.EditTextPreference
import androidx.preference.ListPreference
import androidx.preference.Preference
import androidx.preference.PreferenceCategory
import androidx.preference.PreferenceDataStore
import androidx.preference.PreferenceFragmentCompat
import androidx.preference.PreferenceScreen
import androidx.preference.SwitchPreferenceCompat
import com.google.android.material.dialog.MaterialAlertDialogBuilder

/**
 * Settings, in the desktop hub's three layers: the general ones, a console's page (EXTRA_CONSOLE), which
 * is the general ones with what is set for every game of it on top, and a game's (EXTRA_RELEASE), which is
 * its console's with that game's own changes on top, like Dolphin's per-game settings. "Shared by consoles"
 * (EXTRA_SHARED) has the general value of what several consoles can do, and says which console differs.
 * What a setting is called, its help, its choices and its order come from the core's table
 * (SettingsTable.kt); a console's and a game's page start with what only that console has, rare rows are
 * folded under Advanced, and the magnifying glass finds a row by its name, choices or other words.
 * A row that is set on a page says so and can be put back (touch and hold, or hold A), the menu puts them
 * all back. A game's screen also has its version and options (its build's patches, from its code library).
 * Everything is saved at once in the settings files; a game reads them when it starts.
 */
class SettingsActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_RELEASE = "release"   // a release ID: that game's settings; none: the global ones
        const val EXTRA_TITLE = "title"
        private const val STATE_UNFOLDED = "unfolded"
        const val EXTRA_DATA = "data"         // the release's data folder (Report this game)
        const val EXTRA_CONSOLE = "console"   // a console's id: its page; with EXTRA_RELEASE: that game's console
        const val EXTRA_SHARED = "shared"     // the settings several consoles share

        fun intent(context: Context, release: String? = null, title: String? = null) =
            Intent(context, SettingsActivity::class.java).putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_TITLE, title)

        /** A console's page. */
        fun console(context: Context, c: ConsoleRow) = Intent(context, SettingsActivity::class.java).putExtra(EXTRA_CONSOLE, c.id)
            .putExtra(EXTRA_TITLE, context.getString(R.string.console_settings_of, c.name))

        /** What several consoles share. */
        fun shared(context: Context) = Intent(context, SettingsActivity::class.java).putExtra(EXTRA_SHARED, true).putExtra(EXTRA_TITLE, sharedName())

        /** That page's name, as the table has it. */
        fun sharedName() = HubData.settings.firstOrNull { it.page == "shared" }?.pageName ?: ""
    }

    private lateinit var keys: PlayerKeys

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        val release = intent.getStringExtra(EXTRA_RELEASE)
        val console = intent.getStringExtra(EXTRA_CONSOLE)
        keys = PlayerKeys(this) { (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment)?.build() }
        val toolbar = screen(intent.getStringExtra(EXTRA_TITLE) ?: getString(R.string.settings), FrameLayout(this).apply { id = R.id.settings_frame })
        toolbar.subtitle = if (release != null) getString(R.string.game_settings_note)
            else HubData.console(console ?: "")?.let { getString(R.string.console_settings_note, it.name) }
        val fragment = if (savedInstanceState == null) SettingsFragment().also {
            it.arguments = Bundle().apply {
                putString(EXTRA_RELEASE, release)
                putString(EXTRA_CONSOLE, console)
                putBoolean(EXTRA_SHARED, intent.getBooleanExtra(EXTRA_SHARED, false))
            }
            supportFragmentManager.beginTransaction().replace(R.id.settings_frame, it).commit()
        } else supportFragmentManager.findFragmentById(R.id.settings_frame) as SettingsFragment
        val search = SearchView(this).apply {
            queryHint = getString(R.string.search_settings)
            maxWidth = Int.MAX_VALUE
            setOnQueryTextListener(object : SearchView.OnQueryTextListener {
                override fun onQueryTextChange(text: String?): Boolean {
                    (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment)?.search(text ?: "")
                    return true
                }
                override fun onQueryTextSubmit(text: String?): Boolean { clearFocus(); return true }
            })
        }
        toolbar.menu.add(R.string.search_settings).setIcon(R.drawable.ic_search).setActionView(search)
            .setShowAsAction(MenuItem.SHOW_AS_ACTION_ALWAYS or MenuItem.SHOW_AS_ACTION_COLLAPSE_ACTION_VIEW)
        if (release != null) toolbar.menu.add(R.string.report_game).setOnMenuItemClickListener {
            Reports.reportGame(this, release, intent.getStringExtra(EXTRA_DATA) ?: "")
            true
        }
        if (release != null || console != null) toolbar.menu.add(R.string.reset_page).setOnMenuItemClickListener {
            (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment ?: fragment).resetAll()
            true
        }
    }

    class SettingsFragment : PreferenceFragmentCompat() {
        private var release: String? = null
        private var console = ""   // the page's console, or the game's ("": the general pages, or not known)
        private var shared = false
        private val page get() = when {
            release != null -> SettingsPlan.Screen.GAME
            console.isNotEmpty() -> SettingsPlan.Screen.CONSOLE
            shared -> SettingsPlan.Screen.SHARED
            else -> SettingsPlan.Screen.GENERAL
        }
        /** Whether this page is on top of the general settings (a console's, a game's). */
        private val layered get() = page == SettingsPlan.Screen.GAME || page == SettingsPlan.Screen.CONSOLE
        private var query = ""                       // what is being looked for
        private val unfolded = HashSet<String>()     // the parts the player opened
        private var differences: List<List<String>> = emptyList()   // the shared page: a console's id, a row's key, the console's own value

        // GBA (Integrated): the file being picked (0 the BIOS, 1-4 that port's cartridge). Android
        // hands over a descriptor, so the core copies the file into the app's gba folder
        // (gba_jni.cpp); a cartridge's copy is then saved as config.ini [GBA] romN.
        private var gbaPick = -1
        private val pickGba = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            val which = gbaPick
            if (uri == null || which < 0) return@registerForActivityResult
            val ctx = requireContext()
            var name = "cartridge.gba"
            ctx.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
                if (it.moveToFirst() && !it.isNull(0)) name = it.getString(0)
            }
            val result = ctx.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                val fd = "/proc/self/fd/${pfd.fd}"
                if (which == 0) NativeLibrary.gbaImportBios(fd)
                else NativeLibrary.gbaImportRom(fd, name).let { path ->
                    if (path.startsWith("!")) path.substring(1)
                    else { put("gba/rom$which", path); "" }
                }
            } ?: getString(R.string.gba_read_failed)
            if (result.isNotEmpty())
                MaterialAlertDialogBuilder(ctx).setTitle(R.string.gba_integrated).setMessage(result)
                    .setPositiveButton(android.R.string.ok, null).show()
            load()
            build()
        }
        private val values = HashMap<String, String>()   // "section/key" -> config.ini value
        private val own = HashSet<String>()              // set on this page (for this game, for this console)
        private val fromConsole = HashSet<String>()      // a game's page: set for every game of its console (it has that unless it sets its own)
        private val help = HashMap<String, String>()     // what a row does, under its value

        /** Settings read and written as config.ini lines through the core. */
        private inner class Store : PreferenceDataStore() {
            override fun getString(key: String, defValue: String?) = values[key] ?: defValue
            override fun getBoolean(key: String, defValue: Boolean) = values[key]?.let { isOn(it) } ?: defValue
            override fun putString(key: String, value: String?) { put(key, value ?: "") }
            override fun putBoolean(key: String, value: Boolean) { put(key, if (value) "true" else "false") }
        }

        // (config.ini has true / false, a console family's rows 1 / 0)
        private fun isOn(value: String?) = value == "true" || value == "1"

        private fun put(key: String, value: String) {
            val (section, name) = key.split('/', limit = 2)
            load()   // (this page's settings in use, whatever another screen had opened meanwhile)
            val saved = NativeLibrary.settingsSet(section, name, value)
            load()
            markOwn()
            if (!saved) notSaved()
            // (which consoles differ from the general value has changed with it)
            else if (page == SettingsPlan.Screen.SHARED) view?.post { if (view != null) build() }
        }

        /** The settings file couldn't be written (no space left, most likely): say so, and show what counts, not what was picked. */
        private fun notSaved() {
            val ctx = context ?: return
            MaterialAlertDialogBuilder(ctx).setTitle(R.string.not_saved).setMessage(R.string.not_saved_about).setPositiveButton(android.R.string.ok, null).show()
            view?.post { if (view != null) build() }
        }

        /** One of this page's own settings back to the layer below it. False: that couldn't be saved. */
        private fun reset(key: String): Boolean {
            val (section, name) = key.split('/', limit = 2)
            return NativeLibrary.settingsReset(section, name)
        }

        /** The settings in use, from the core: their values, and which the game sets itself. */
        private fun load() {
            val r = if (page == SettingsPlan.Screen.CONSOLE) NativeLibrary.settingsOpenConsole(console) else NativeLibrary.settingsOpen(release ?: "")
            values.clear()
            var section = ""
            for (line in r[0].lines()) {
                when {
                    line.isEmpty() || line.startsWith(";") -> {}
                    line.startsWith("[") -> section = line.substring(1, line.indexOf(']')).lowercase()
                    " = " in line -> values["$section/" + line.substringBefore(" = ")] = line.substringAfter(" = ")
                }
            }
            own.clear()
            own.addAll(r[1].lines().filter { it.isNotEmpty() })
            fromConsole.clear()
            fromConsole.addAll(r[2].lines().filter { it.isNotEmpty() })
        }

        fun resetAll() {
            load()
            val failed = own.toList().count { !reset(it) }
            load()
            build()
            if (failed > 0) notSaved()
        }

        override fun onSaveInstanceState(outState: Bundle) {
            super.onSaveInstanceState(outState)
            outState.putStringArrayList(STATE_UNFOLDED, ArrayList(unfolded))
        }

        fun search(text: String) {
            if (text.trim() == query) return
            query = text.trim()
            build()
        }

        override fun onCreatePreferences(savedInstanceState: Bundle?, rootKey: String?) {
            release = arguments?.getString(EXTRA_RELEASE)
            console = arguments?.getString(EXTRA_CONSOLE) ?: release?.let { r ->
                // (opened from the running game: which console it is, the list knows)
                HubData.games?.firstOrNull { it.id == r }?.standing?.consoleId
            } ?: ""
            shared = arguments?.getBoolean(EXTRA_SHARED) ?: false
            savedInstanceState?.getStringArrayList(STATE_UNFOLDED)?.let { unfolded.addAll(it) }
            preferenceManager.preferenceDataStore = Store()
            load()
            // (once: it reads every console's file, and the page is made again at each letter of a search)
            if (page == SettingsPlan.Screen.SHARED) differences = NativeLibrary.sharedDifferences().map { it.split('\t') }
            build()
        }

        fun build() {
            val ctx = preferenceManager.context
            val place = if (view != null) listView.layoutManager?.onSaveInstanceState() else null
            val screen = preferenceManager.createPreferenceScreen(ctx)
            preferenceScreen = screen
            help.clear()
            when {
                query.isNotEmpty() -> foundRows(screen)
                page == SettingsPlan.Screen.GENERAL -> generalPage(screen)
                page == SettingsPlan.Screen.SHARED -> {
                    note(screen, getString(R.string.shared_note))
                    for ((heading, rows) in rows().groupBy { it.row.heading }) category(screen, heading).let { cat -> rows.forEach { draw(cat, it) } }
                }
                else -> layeredPage(screen)
            }
            note(screen, getString(R.string.settings_apply_note) + if (layered) "\n" + getString(R.string.settings_put_back_note) else "")
            markOwn()
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in group.preferenceCount - 1 downTo 0) {
                    val p = group.getPreference(i)
                    p.isSingleLineTitle = false   // (large text, a narrow screen: the whole name)
                    if (p is androidx.preference.PreferenceGroup) if (p.preferenceCount == 0) group.removePreference(p) else walk(p)
                }
            }
            walk(screen)
            // (the list is made anew: it stays where the player was)
            if (place != null) listView.post { if (view != null) listView.layoutManager?.onRestoreInstanceState(place) }
        }

        private fun rows() = SettingsPlan.rows(HubData.settings, page, console)

        /** What belongs to the program and not to a console, each once, with the ways to the rest: the pages of the
         *  desktop's Settings window in its order, then the consoles. A page with nothing for a phone is left out (build). */
        private fun generalPage(screen: PreferenceScreen) {
            val rows = rows().groupBy { it.row.page }
            for ((page, name) in HubData.settings.filter { it.pageName.isNotEmpty() }.map { it.page to it.pageName }.distinct()) {
                val cat = category(screen, name)
                if (page == "shared") cat.addPreference(link(getString(R.string.shared_open), getString(R.string.shared_about)) {
                    startActivity(SettingsActivity.shared(requireContext()))
                })
                if (page == "controllers") { touchControls(cat); controllers(cat) }
                rows[page]?.forEach { draw(cat, it) }
                if (page == "playing") {
                    achievements(cat)
                    cat.addPreference(link(getString(R.string.save_manager), getString(R.string.save_manager_about)) { startActivity(SaveManagerActivity.intent(requireContext())) })
                }
                if (page == "program") {
                    if (NativeLibrary.takesKeys()) keyFiles(cat)
                    cat.addPreference(link(getString(R.string.credits_title), null) { startActivity(CreditsActivity.intent(requireContext())) })
                }
            }
            val consoles = category(screen, getString(R.string.consoles))
            for (c in HubData.consoles) consoles.addPreference(link(c.name, HubData.gamesText(requireContext(), c)) {
                startActivity(SettingsActivity.console(requireContext(), c))
            })
            load()   // (counting the games put their settings in use)
        }

        private fun keyFiles(cat: PreferenceCategory) = cat.addPreference(link(getString(R.string.key_files),
            getString(R.string.key_files_about)) { startActivity(KeyFilesActivity.intent(requireContext())) })

        /** A console's page or a game's settings: what only that console has first, then what it shares. */
        private fun layeredPage(screen: PreferenceScreen) {
            release?.let { gameSection(screen, it) }
            val info = HubData.console(console)
            if (page == SettingsPlan.Screen.CONSOLE && info != null) consoleFacts(screen, info)
            val parts = rows().groupBy { SettingsPlan.part(it.row) }
            fun part(p: SettingsPlan.Part) = parts[p] ?: emptyList()

            part(SettingsPlan.Part.OWN).let { rows ->
                if (rows.isNotEmpty()) category(screen, if (info != null) getString(R.string.only_on, info.name) else getString(R.string.only_on_some)).let { cat ->
                    rows.forEach { draw(cat, it) }
                }
            }
            part(SettingsPlan.Part.SHARED).let { rows -> if (rows.isNotEmpty()) category(screen, sharedName()).let { cat -> rows.forEach { draw(cat, it) } } }
            val input = category(screen, getString(R.string.cat_controls))
            controllers(input)
            for (r in part(SettingsPlan.Part.CONTROLLERS)) if (r.row.id != "buttons") draw(input, r)
            part(SettingsPlan.Part.CONTROLLERS).firstOrNull { it.row.id == "buttons" }?.let { fold(screen, "buttons", it.row.name, it.row.help, listOf(it)) }
            part(SettingsPlan.Part.ADVANCED).let { if (it.isNotEmpty()) fold(screen, "advanced", getString(R.string.advanced), null, it) }
            // the general settings that are changed here, and the way to change another one
            val (changed, others) = part(SettingsPlan.Part.GENERAL).partition { changed(it) }
            val general = fold(screen, "general", getString(R.string.general_here), getString(R.string.general_here_about), others)
            changed.forEach { draw(general, it) }
        }

        /** The rows that match what is looked for: on this page, and from the general settings also on the others. */
        private fun foundRows(screen: PreferenceScreen) {
            val cat = category(screen, getString(R.string.search_results))
            rows().filter { it.row.matches(query) }.forEach { draw(cat, it) }
            if (page == SettingsPlan.Screen.GENERAL) {
                if (NativeLibrary.takesKeys() && getString(R.string.key_files).contains(query, ignoreCase = true)) keyFiles(cat)
                SettingsPlan.rows(HubData.settings, SettingsPlan.Screen.SHARED).filter { it.row.matches(query) }.forEach { draw(cat, it) }
                for ((row, id) in SettingsPlan.elsewhere(HubData.settings, HubData.consoles.map { it.id })) {
                    val c = HubData.console(id) ?: continue
                    if (row.matches(query)) cat.addPreference(link(row.name, getString(R.string.on_consoles_page, c.name)) { startActivity(SettingsActivity.console(requireContext(), c)) })
                }
            }
            if (cat.preferenceCount == 0) note(cat, getString(R.string.search_nothing, query))
        }

        /** A part that is closed until the player opens it; how many of its rows are set on this page. */
        private fun fold(screen: PreferenceScreen, id: String, title: String, about: String?, rows: List<PlacedRow>): PreferenceCategory {
            val open = id in unfolded
            val cat = category(screen, title)
            val set = rows.count { changed(it) }
            val text = listOfNotNull(about, if (set > 0) resources.getQuantityString(R.plurals.n_set_here, set, set) else null).joinToString("\n")
            cat.addPreference(link(getString(if (open) R.string.fold_close else R.string.fold_open, title), text.ifEmpty { null }) {
                if (!unfolded.remove(id)) unfolded.add(id)
                build()
            })
            if (open) rows.forEach { draw(cat, it) }
            return cat
        }

        /** Whether the row is set on this page. */
        private fun changed(p: PlacedRow) = p.line.keys.any { k ->
            if ('#' in k) (1..4).any { "${p.line.section}/${k.replace('#', '0' + it)}" in own } else "${p.line.section}/$k" in own
        }

        // ---- a row of the table

        private fun draw(cat: PreferenceCategory, p: PlacedRow) {
            val (row, line) = p
            val key = line.key
            // (one row for each line where the consoles keep it apart and none is chosen)
            val name = if (row.page == "shared" && row.lines.size > 1 && console.isEmpty())
                getString(R.string.row_of, row.name, HubData.consoles.filter { it.id in line.consoles }.joinToString(", ") { it.name }) else row.name
            val about = listOf(row.help, different(line)).filter { it.isNotEmpty() }.joinToString("\n")
            when (row.kind) {
                "switch" -> {
                    switch(cat, key, name, about)
                    // which of Dolphin's graphics mods are on: the game's own list (GraphicsModsActivity)
                    if (row.id == "graphics_mods") release?.let { rel ->
                        cat.addPreference(link(getString(R.string.graphics_mods_pick), getString(R.string.graphics_mods_pick_about)) {
                            startActivity(GraphicsModsActivity.intent(requireContext(), rel))
                        })
                    }
                }
                "choice" -> {
                    // (a shape of its own is typed in on a PC; it is shown here while it is the one in use)
                    val choices = line.choices.filter { it.first != "custom" || values[key] == "custom" }
                    val list = list(cat, key, name, choices.map { it.second }.toTypedArray(), choices.map { it.first }.toTypedArray(), about)
                    if (choices.any { it.first == "microphone" }) asksForMicrophone(list) { it == "microphone" }
                }
                "number" ->
                    if (line.high <= 100 && line.high - line.low >= 90) {   // (volume, rumble strength: percent)
                        val steps = (line.low.toInt()..line.high.toInt() step 10).map { "$it" }.toTypedArray()
                        val list = list(cat, key, name, steps.map { "$it %" }.toTypedArray(), steps, about)
                        if (row.id == "rumble_strength") dependsOn(list, "input/rumble")
                    } else edit(cat, key, name, about, number = true)
                "text" -> edit(cat, key, name, about, number = false)
                else -> special(cat, row.id, name, about)
            }
        }

        /** The shared page: the consoles that have another value than this one. */
        private fun different(line: SettingLine): String {
            val said = SettingsPlan.differing(differences, line, values[line.key]).map { (id, value) ->
                val name = line.choices.firstOrNull { it.first == value }?.second
                    ?: when (value) { "true" -> getString(R.string.on); "false" -> getString(R.string.off); else -> value }
                getString(R.string.row_of, HubData.console(id)?.name ?: id, name)
            }
            return if (said.isEmpty()) "" else getString(R.string.different, said.joinToString(", "))
        }

        /** The rows that have several values (SettingsPlan.drawn). */
        private fun special(cat: PreferenceCategory, id: String, name: String, about: String) {
            val ctx = preferenceManager.context
            when (id) {
                // (Dolphin's shaders, built in, and any in the app's shaders folder; their options come from postprocess.ini)
                "post_processing" -> NativeLibrary.postProcessShaders().let { shaders ->
                    list(cat, "video/post_processing_shader", name, arrayOf(getString(R.string.off)) + shaders, arrayOf("") + shaders, about)
                }
                "motion_servers" -> {
                    switch(cat, "input/dsu_enabled", name, about)
                    edit(cat, "input/dsu_servers", getString(R.string.dsu_servers), "", number = false)
                }
                "toys" -> {
                    // (the figures are put on from the game menu)
                    switch(cat, "system/emulate_skylander_portal", R.string.emulate_skylander_portal, R.string.emulate_skylander_portal_about)
                    switch(cat, "system/emulate_infinity_base", R.string.emulate_infinity_base, R.string.emulate_infinity_base_about)
                }
                "usb_microphones" -> microphones(cat)
                "players" -> players(cat)
                "gba" -> gameBoyAdvance(cat)
                "kinect" -> kinect(cat)
                "stereo_3d" -> {
                    list(cat, "video/stereo_mode", R.string.stereo_mode,
                        arrayOf(getString(R.string.off), getString(R.string.stereo_sbs), getString(R.string.stereo_tab),
                            getString(R.string.stereo_anaglyph), getString(R.string.stereo_passive)),
                        arrayOf("off", "side-by-side", "top-and-bottom", "anaglyph", "passive"))
                    val depths = arrayOf("5", "10", "15", "20", "25", "30", "40", "50", "60", "80", "100")
                    list(cat, "video/stereo_depth", R.string.stereo_depth, depths.map { "$it%" }.toTypedArray(), depths)
                    val convergences = arrayOf("0", "5", "10", "20", "30", "50", "75", "100", "150", "200", "300", "500", "1000")
                    list(cat, "video/stereo_convergence", R.string.stereo_convergence, convergences, convergences)
                    switch(cat, "video/stereo_swap_eyes", R.string.stereo_swap_eyes, R.string.stereo_swap_eyes_about)
                }
                "colour_correction" -> {
                    switch(cat, "video/correct_color_space", R.string.correct_color_space, R.string.correct_color_space_about)
                    list(cat, "video/game_color_space", R.string.game_color_space,
                        arrayOf(getString(R.string.color_space_ntscm), getString(R.string.color_space_ntscj), getString(R.string.color_space_pal)),
                        arrayOf("ntsc-m", "ntsc-j", "pal"))
                    switch(cat, "video/correct_gamma", R.string.correct_gamma, R.string.correct_gamma_about)
                    // (written as config.ini writes them, so the one in use is found)
                    val gammas = arrayOf("2.2", "2.25", "2.3", "2.35", "2.4", "2.45", "2.5", "2.55", "2.6", "2.65", "2.7", "2.75", "2.8")
                    list(cat, "video/game_gamma", R.string.game_gamma, gammas, gammas)
                    switch(cat, "video/sdr_display_gamma_srgb", R.string.sdr_gamma_srgb, R.string.sdr_gamma_srgb_about)
                    list(cat, "video/sdr_display_custom_gamma", R.string.sdr_custom_gamma, gammas, gammas)
                }
                "buttons" -> {
                    val buttons = arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "BACK", "LS", "RS", "UP", "DOWN", "LEFT", "RIGHT", "NONE")
                    for (row in NativeLibrary.bindActions(release ?: "")) {
                        val (key, name) = row.split('\t', limit = 2)
                        // (no game says what a button does there: its key in words)
                        val label = if (name == key) key.replace('_', ' ').replaceFirstChar { it.uppercase() } else name
                        list(cat, "input/$key", label, buttons, buttons)
                    }
                }
            }
        }

        /** The microphones the program makes: they record from the phone's, each with mute and volume. */
        private fun microphones(cat: PreferenceCategory) {
            val volumes = (-50..50 step 5).map { it.toString() }.toTypedArray()
            val volumeNames = volumes.map { if (it.startsWith("-") || it == "0") "$it dB" else "+$it dB" }.toTypedArray()
            val mics = listOf(Triple("wii_speak", getString(R.string.emulate_wii_speak), getString(R.string.emulate_wii_speak_about))) +
                (1..4).map { Triple("logitech_mic$it", getString(R.string.emulate_logitech_mic_n, it), getString(R.string.emulate_logitech_mic_about)) }
            var free = false   // (one more Logitech microphone is offered than are plugged in)
            for ((name, title, about) in mics) {
                val plugged = isOn(values["system/emulate_$name"])
                if (name != "wii_speak") { if (free && !plugged) continue; free = free || !plugged }
                // (the config.ini keys: emulate_wii_speak / wii_speak_muted / wii_speak_volume, and
                // emulate_logitech_micN / logitech_micN_muted / logitech_micN_volume)
                val on = switch(cat, "system/emulate_$name", title, about)
                asksForMicrophone(on) { value ->
                    listView.post { if (view != null) build() }   // (its rows below come and go with it)
                    value == true
                }
                if (!plugged) continue
                switch(cat, "system/${name}_muted", getString(R.string.mic_muted, title), null).dependency = on.key
                list(cat, "system/${name}_volume", getString(R.string.mic_volume, title), volumeNames, volumes).dependency = on.key
            }
        }

        private fun players(cat: PreferenceCategory) {
            // each player's GameCube port and, apart as in Dolphin, Wii Remote (config.ini
            // controllerN / wiimoteN): GameCube games have no Wii Remotes
            val types = arrayOf(getString(R.string.ctl_auto), getString(R.string.ctl_gamecube),
                getString(R.string.ctl_gc_adapter), getString(R.string.ctl_gba), getString(R.string.ctl_gba_emu), getString(R.string.ctl_none))
            for (i in 1..4) list(cat, "input/controller$i", getString(R.string.player_n_gc, i), types,
                arrayOf("auto", "gamecube", "gc_adapter", "gba", "gba_emu", "none"))
            if (console != "gc") {
                val remotes = arrayOf(getString(R.string.ctl_auto), getString(R.string.ctl_wiiremote),
                    getString(R.string.ctl_realwiiremote), getString(R.string.ctl_none))
                for (i in 1..4) list(cat, "input/wiimote$i", getString(R.string.player_n_wiimote, i), remotes,
                    arrayOf("auto", "wiiremote", "realwiiremote", "none"))
            }
            // a game's own controller profiles (Controllers: saved profiles)
            if (release != null) {
                val none = getString(R.string.profile_port_mapping)
                val gc = NativeLibrary.mapProfiles("GCPad")
                val wii = NativeLibrary.mapProfiles("Wiimote")
                if (gc.isNotEmpty()) for (i in 1..4) list(cat, "input/gcpad_profile$i", getString(R.string.gc_profile_n, i),
                    arrayOf(none) + gc, arrayOf("") + gc)
                if (wii.isNotEmpty() && console != "gc") for (i in 1..4) list(cat, "input/wiimote_profile$i", getString(R.string.wii_profile_n, i),
                    arrayOf(none) + wii, arrayOf("") + wii)
            }
        }

        private fun gameBoyAdvance(cat: PreferenceCategory) {
            val ctx = preferenceManager.context
            // GBA (Integrated), Dolphin's: the BIOS (needed; it's the player's own, the app ships
            // none) and each port's cartridge (none: the GBA boots to its BIOS). Its buttons are
            // mapped under Controllers.
            cat.addPreference(Preference(ctx).apply {
                title = getString(R.string.gba_bios)
                summary = getString(if (NativeLibrary.gbaHasBios()) R.string.gba_bios_set else R.string.gba_bios_missing)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { gbaPick = 0; pickGba.launch(arrayOf("*/*")); true }
            })
            for (i in 1..4) {
                val rom = values["gba/rom$i"] ?: ""
                cat.addPreference(Preference(ctx).apply {
                    title = getString(R.string.gba_rom_n, i)
                    summary = if (rom.isEmpty()) getString(R.string.gba_no_cartridge) else rom.substringAfterLast('/')
                    isIconSpaceReserved = false
                    setOnPreferenceClickListener {
                        if (rom.isEmpty()) { gbaPick = i; pickGba.launch(arrayOf("*/*")) }
                        else MaterialAlertDialogBuilder(ctx).setTitle(title)
                            .setItems(arrayOf(getString(R.string.gba_choose), getString(R.string.gba_remove))) { _, which ->
                                if (which == 0) { gbaPick = i; pickGba.launch(arrayOf("*/*")) }
                                else { put("gba/rom$i", ""); build() }
                            }.show()
                        true
                    }
                })
            }
        }

        private fun kinect(cat: PreferenceCategory) {
            // a Kinect game's body (config.ini body_input; runtime/motion, batch 14): Controller
            // by default, or the phone's camera. Only a game's own settings offer the camera
            // (off by default, per game), and the CAMERA permission is asked for only when
            // Webcam is picked here, never before; the pose models are copied out of the APK
            // then too (PoseModels).
            list(cat, "input/body_input", R.string.body_input,
                arrayOf(getString(R.string.body_input_controller), getString(R.string.body_input_webcam)),
                arrayOf("controller", "webcam")).setOnPreferenceChangeListener { _, value ->
                if (value == "webcam") {
                    val app = requireContext().applicationContext
                    Thread { PoseModels.ensure(app) }.start()   // (17 MB: not on the screen's thread)
                    if (ContextCompat.checkSelfPermission(requireContext(), Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED)
                        requestPermissions(arrayOf(Manifest.permission.CAMERA), 2)
                }
                true
            }
            switch(cat, "input/camera_mirror", R.string.camera_mirror, R.string.camera_mirror_about)
        }

        /** Picking a microphone asks for the app's permission to record, which it needs to hear the phone's. */
        private fun asksForMicrophone(p: Preference, on: (Any?) -> Boolean) = p.setOnPreferenceChangeListener { _, value ->
            if (on(value) && ContextCompat.checkSelfPermission(requireContext(), Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
                requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 1)
            true
        }

        private fun touchControls(cat: PreferenceCategory) {
            val ctx = preferenceManager.context
            cat.addPreference(ListPreference(ctx).also {
                // (the app's own setting, not config.ini's)
                it.preferenceDataStore = AppSettings.Store(ctx)
                it.key = AppSettings.TOUCH_CONTROLS
                it.title = getString(R.string.touch_controls)
                it.dialogTitle = it.title
                it.entries = arrayOf(getString(R.string.touch_auto), getString(R.string.touch_always), getString(R.string.touch_off))
                it.entryValues = arrayOf("auto", "always", "off")
                it.setDefaultValue("auto")
                it.isIconSpaceReserved = false
                it.summaryProvider = ListPreference.SimpleSummaryProvider.getInstance()
            })
        }

        private fun controllers(cat: PreferenceCategory) {
            val ctx = preferenceManager.context
            cat.addPreference(Preference(ctx).apply {
                title = getString(R.string.controllers)
                summary = getString(R.string.controllers_about)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { startActivity(ControllersActivity.intent(ctx)); true }
            })
        }

        private fun link(name: CharSequence, about: CharSequence?, open: () -> Unit) = Preference(preferenceManager.context).apply {
            title = name
            summary = about
            isIconSpaceReserved = false
            setOnPreferenceClickListener { open(); true }
        }

        private fun note(group: androidx.preference.PreferenceGroup, text: String) =
            group.addPreference(Preference(preferenceManager.context).apply {
                summary = text
                isSelectable = false
                isIconSpaceReserved = false
            })

        /** A console's page: its games, what it installs from, the key file it may need. */
        private fun consoleFacts(screen: PreferenceScreen, c: ConsoleRow) {
            val ctx = preferenceManager.context
            note(screen, getString(R.string.console_about, HubData.gamesText(ctx, c), c.files))
            load()   // (counting the games put their settings in use)
            if (c.key >= 0) screen.addPreference(Preference(ctx).apply {
                title = c.keyName
                summary = getString(if (NativeLibrary.haveKey(c.key)) R.string.key_here else R.string.key_not_here)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { (activity as? SettingsActivity)?.keys?.ask(c.key); true }
            })
        }

        // ---- RetroAchievements: the account games log in with (not config.ini: the core keeps it,
        // runtime/achievements/achievements.h)

        private fun achievements(cat: PreferenceCategory) {
            val ctx = preferenceManager.context
            val account = NativeLibrary.raAccount()
            val enabled = account[0] == "true"
            val loggedIn = account[2] == "true"
            SwitchPreferenceCompat(ctx).apply {
                isPersistent = false
                title = getString(R.string.ra_enable)
                summary = getString(R.string.ra_about)
                isIconSpaceReserved = false
                setOnPreferenceChangeListener { _, v -> NativeLibrary.raSetEnabled(v as Boolean); build(); true }
            }.also { cat.addPreference(it); it.isChecked = enabled }   // (in this order: gameSection)
            cat.addPreference(Preference(ctx).apply {
                isIconSpaceReserved = false
                isEnabled = enabled
                title = if (loggedIn) getString(R.string.ra_logged_in, account[1]) else getString(R.string.ra_login)
                summary = getString(if (loggedIn) R.string.ra_logout_hint else R.string.ra_login_hint)
                setOnPreferenceClickListener {
                    if (loggedIn) {
                        NativeLibrary.raLogout()
                        build()
                    } else loginDialog()
                    true
                }
            })
            cat.addPreference(Preference(ctx).apply {
                summary = getString(R.string.ra_softcore_note)
                isSelectable = false
                isIconSpaceReserved = false
            })
        }

        private fun loginDialog() {
            val ctx = requireContext()
            val pad = (16 * resources.displayMetrics.density).toInt()
            val user = android.widget.EditText(ctx).apply { hint = getString(R.string.ra_username); isSingleLine = true }
            val password = android.widget.EditText(ctx).apply {
                hint = getString(R.string.ra_password)
                isSingleLine = true
                inputType = android.text.InputType.TYPE_CLASS_TEXT or android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD
            }
            val box = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(pad, pad / 2, pad, 0)
                addView(user)
                addView(password)
            }
            MaterialAlertDialogBuilder(ctx)
                .setTitle(R.string.ra_login)
                .setView(box)
                .setPositiveButton(R.string.ra_login) { _, _ ->
                    val u = user.text.toString().trim()
                    val p = password.text.toString()
                    Thread {
                        val error = NativeLibrary.raLogin(u, p)
                        activity?.runOnUiThread {
                            val msg = if (error.isEmpty()) getString(R.string.ra_login_ok) else getString(R.string.ra_login_failed, error)
                            android.widget.Toast.makeText(ctx, msg, android.widget.Toast.LENGTH_LONG).show()
                            if (isAdded) build()
                        }
                    }.start()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }

        // ---- a game's version and options (switched through the core: config.ini [Options])

        private fun gameSection(screen: PreferenceScreen, release: String) {
            val ctx = preferenceManager.context
            val error = NativeLibrary.gameSelect(release)
            val cat = category(screen, getString(R.string.cat_game))
            if (error.isNotEmpty()) {
                cat.addPreference(Preference(ctx).apply {
                    title = getString(R.string.options_unavailable); summary = error
                    isSelectable = false; isIconSpaceReserved = false
                })
                return
            }
            val presets = NativeLibrary.gamePresets()
            if (presets.size > 1) {
                val names = presets.dropLast(1).map { it.substringBefore('\t') }
                val current = presets.last().toInt()
                // (added first, then its value: a row that isn't kept in the settings by itself is emptied when it is added)
                ListPreference(ctx).apply {
                    title = getString(R.string.version)
                    isPersistent = false
                    isIconSpaceReserved = false
                    entries = (names + getString(R.string.version_custom)).toTypedArray()
                    entryValues = (names.indices.map { "$it" } + "-1").toTypedArray()
                    summary = if (current >= 0) presets[current].substringAfter('\t') else getString(R.string.version_custom_about)
                    setOnPreferenceChangeListener { _, v ->
                        val p = (v as String).toInt()
                        if (p >= 0) {
                            NativeLibrary.applyPreset(p)
                            build()   // every option changed with it
                        }
                        false
                    }
                }.also { cat.addPreference(it); it.value = "$current" }
            }
            var group: PreferenceCategory? = null
            var lastGroup: String? = null
            for (row in NativeLibrary.gameOptions()) {
                val f = row.split('\t')
                if (f.size < 6) continue
                val (index, grp, name, about, credit) = f
                if (grp != lastGroup || group == null) {
                    group = PreferenceCategory(ctx).apply {
                        title = grp.ifEmpty { getString(R.string.options) }; isIconSpaceReserved = false
                    }
                    screen.addPreference(group)
                    lastGroup = grp
                }
                val into = group
                SwitchPreferenceCompat(ctx).apply {
                    title = name
                    summary = about + if (credit.isNotEmpty()) " (by $credit)" else ""
                    isPersistent = false
                    isIconSpaceReserved = false
                    setOnPreferenceChangeListener { _, v ->
                        NativeLibrary.setGameOption(index.toInt(), v as Boolean)
                        true
                    }
                }.also { into.addPreference(it); it.isChecked = f[5] == "1" }
            }
        }

        // ---- building blocks

        private fun category(screen: PreferenceScreen, title: CharSequence) = PreferenceCategory(preferenceManager.context).also {
            it.title = title
            it.isIconSpaceReserved = false
            screen.addPreference(it)
        }

        private fun list(cat: PreferenceCategory, key: String, title: Int, entries: Array<String>, values: Array<String>) =
            list(cat, key, getString(title), entries, values)

        private fun list(cat: PreferenceCategory, key: String, title: String, entries: Array<String>, values: Array<String>, about: String = ""): ListPreference =
            ListPreference(preferenceManager.context).also {
                it.key = key
                it.title = title
                it.entries = entries
                it.entryValues = values
                it.dialogTitle = title
                it.isIconSpaceReserved = false
                help[key] = about
                it.summaryProvider = listSummary(key)
                cat.addPreference(it)
            }

        private fun switch(cat: PreferenceCategory, key: String, title: Int, about: Int) = switch(cat, key, getString(title), getString(about))

        private fun switch(cat: PreferenceCategory, key: String, title: String, about: String?): SwitchPreferenceCompat =
            SwitchPreferenceCompat(preferenceManager.context).also {
                it.key = key
                it.title = title
                it.summary = about
                help[key] = about ?: ""
                it.isIconSpaceReserved = false
                cat.addPreference(it)
            }

        private fun edit(cat: PreferenceCategory, key: String, title: String, about: String, number: Boolean) =
            EditTextPreference(preferenceManager.context).also {
                it.key = key
                it.title = title
                it.dialogTitle = title
                if (about.isNotEmpty()) it.dialogMessage = about
                it.isIconSpaceReserved = false
                if (number) it.setOnBindEditTextListener { e -> e.inputType = android.text.InputType.TYPE_CLASS_NUMBER }
                help[key] = about
                it.summaryProvider = editSummary(key)
                cat.addPreference(it)
            }

        /** Greyed out while that switch is off (when it is on this page at all: a search may show one without the other). */
        private fun dependsOn(p: Preference, key: String) {
            if (preferenceScreen.findPreference<Preference>(key) != null) p.dependency = key
        }

        /** A row's value, where it comes from, and below it what it does. */
        private fun said(key: String, value: CharSequence): CharSequence =
            listOf(marked(key, value), help[key] ?: "").filter { it.isNotEmpty() }.joinToString("\n")

        // (a value the list doesn't have, set on a PC or by hand: as it is)
        private fun listSummary(key: String) = Preference.SummaryProvider<ListPreference> { said(key, it.entry ?: values[key] ?: "") }
        // (it shows its text through a summary provider, like a list: setting its summary directly throws
        // "Preference already has a SummaryProvider set", which crashed every game's Settings once)
        private fun editSummary(key: String) = Preference.SummaryProvider<EditTextPreference> {
            said(key, EditTextPreference.SimpleSummaryProvider.getInstance().provideSummary(it) ?: "")
        }

        /** The preferences in the order the list shows them (categories are rows too). */
        private fun shown(): List<Preference> {
            val out = ArrayList<Preference>()
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in 0 until group.preferenceCount) {
                    val p = group.getPreference(i)
                    if (!p.isVisible) continue
                    out.add(p)
                    if (p is androidx.preference.PreferenceGroup) walk(p)
                }
            }
            preferenceScreen?.let { walk(it) }
            return out
        }

        /** A value with where it comes from: set on this page, or (a game's) from its console's page. */
        private fun marked(key: String, value: CharSequence): CharSequence {
            // (a switch shows its value itself)
            val v = value.ifEmpty { if (values[key] == "true" || values[key] == "1") getString(R.string.on)
                else if (values[key] == "false" || values[key] == "0") getString(R.string.off) else "" }
            return when {
                key in own -> getString(if (release != null) R.string.this_game else R.string.this_console, v)
                key in fromConsole -> getString(R.string.from_console, HubData.console(console)?.name ?: getString(R.string.consoles), v)
                else -> value
            }
        }

        /** A console's or a game's page: the settings that are set there say so (touch and hold: back to the layer below). */
        private fun markOwn() {
            if (!layered) return
            val screen = preferenceScreen ?: return
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in 0 until group.preferenceCount) {
                    val p = group.getPreference(i)
                    if (p is androidx.preference.PreferenceGroup) { walk(p); continue }
                    val key = p.key ?: continue
                    if (p is ListPreference) p.summaryProvider = listSummary(key)
                    else if (p is EditTextPreference) p.summaryProvider = editSummary(key)
                    // (any other kind with a provider of its own keeps it)
                    else if (p.summaryProvider == null && key in help) p.summary = said(key, "")
                    if (p is ListPreference) p.value = values[key]
                    if (p is SwitchPreferenceCompat) p.isChecked = isOn(values[key])
                    if (p is EditTextPreference) p.text = values[key]
                }
            }
            walk(screen)
            if (view != null) for (i in 0 until listView.childCount) holdable(listView.getChildAt(i))
        }

        override fun onViewCreated(view: android.view.View, savedInstanceState: Bundle?) {
            super.onViewCreated(view, savedInstanceState)
            if (!layered) return
            // hold a setting that is set on this page: offer the one below it back. As a long press of the row's
            // view, so a held A button and a screen reader's own gesture do the same as a finger
            listView.addOnChildAttachStateChangeListener(object : androidx.recyclerview.widget.RecyclerView.OnChildAttachStateChangeListener {
                override fun onChildViewAttachedToWindow(row: android.view.View) = holdable(row)
                override fun onChildViewDetachedFromWindow(row: android.view.View) {}
            })
        }

        /** A row can be held while its setting is set on this page. */
        private fun holdable(row: android.view.View) {
            val key = shown().getOrNull(listView.getChildAdapterPosition(row))?.key
            if (key != null && key in own) row.setOnLongClickListener { askReset(it); true }
            else { row.setOnLongClickListener(null); row.isLongClickable = false }
        }

        private fun askReset(row: android.view.View) {
            val p = shown().getOrNull(listView.getChildAdapterPosition(row)) ?: return
            val key = p.key ?: return
            if (key !in own) return
            val from = if (key in fromConsole) HubData.console(console)?.name else null
            MaterialAlertDialogBuilder(requireContext())
                .setTitle(p.title)
                .setMessage(when {
                    from != null -> getString(R.string.use_console_one, from)
                    release != null -> getString(R.string.use_global_one)
                    else -> getString(R.string.use_global_console)
                })
                .setPositiveButton(if (from != null) getString(R.string.use_console_short, from) else getString(R.string.use_global_short)) { _, _ ->
                    load()
                    val saved = reset(key)
                    load(); build()
                    if (!saved) notSaved()
                }
                .setNegativeButton(android.R.string.cancel, null).show()
        }
    }
}
