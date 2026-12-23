// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/*
 * The program's table of settings (runtime/settings_table.h) as the app gets it from the core
 * (NativeLibrary.settingsRows): what each setting is called, what it does, its choices, and which line of
 * the settings files it is for which console. The desktop hub's Settings window goes by the same table, so
 * no name, help text or choice is written down again here. What is here is only where a phone shows a row.
 * Without any Android in it (unit tests: src/test).
 */

/** Where a row's value is kept for some consoles. */
data class SettingLine(
    val consoles: Set<String>,                 // their ids; empty: every console
    val section: String,                       // "video"
    val keys: List<String>,                    // "internal_scale"
    val choices: List<Pair<String, String>>,   // value as in the file, name
    val low: Double, val high: Double,
    val restart: Boolean = false,              // a running game of these consoles takes it only when it starts again
) {
    /** As the core and this app name a line: "video/internal_scale". */
    val key get() = "$section/${keys.first()}"
    fun has(console: String) = console.isEmpty() || consoles.isEmpty() || console in consoles
}

data class SettingRow(
    val id: String, val name: String, val help: String,
    val search: String,      // other words it is found by
    val page: String,        // "window", "sound", "shared", "playing", "controllers", "games", "program", "console"
    val pageName: String,    // "Window and screen"; "" for a console's own
    val heading: String,
    val advanced: Boolean,   // rarely needed: folded away
    val kind: String,        // "switch", "choice", "number", "text", "special"
    val lines: List<SettingLine>,
) {
    fun lineFor(console: String) = lines.firstOrNull { it.has(console) }

    /** Whether every word looked for is in its name, help, choices or other words. */
    fun matches(query: String): Boolean {
        val all = (listOf(name, help, search) + lines.flatMap { l -> l.choices.map { it.second } }).joinToString(" ").lowercase()
        return query.lowercase().split(' ').all { it in all }
    }

    companion object {
        fun parse(row: String): SettingRow? {
            val f = row.split('\t')
            if (f.size < 10 || f[0].isEmpty()) return null
            val lines = f[9].split('\u001E').mapNotNull { l ->
                val p = l.split('\u001F')
                if (p.size < 6 || p[2].isEmpty()) null
                else SettingLine(words(p[0]).toSet(), p[1].trim('[', ']').lowercase(), words(p[2]),
                    p[3].split('|').filter { it.isNotEmpty() }.map { it.substringBefore('=') to it.substringAfter('=') },
                    p[4].toDoubleOrNull() ?: 0.0, p[5].toDoubleOrNull() ?: 0.0, p.getOrNull(6) == "1")
            }
            return if (lines.isEmpty()) null
                else SettingRow(f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7] == "1", f[8], lines)
        }

        private fun words(s: String) = s.split(' ').filter { it.isNotEmpty() }
    }
}

/** A row on a screen, with the line it changes there. */
data class PlacedRow(val row: SettingRow, val line: SettingLine)

/** Which rows are on which of the app's settings screens, and in which part of it. */
object SettingsPlan {
    enum class Screen { GENERAL, SHARED, CONSOLE, GAME }

    /** The parts of a screen, in their order (hubui's design: what only the console has comes first). */
    enum class Part { OWN, SHARED, CONTROLLERS, ADVANCED, GENERAL }

    /** Rows of the table the app leaves out, and why. */
    val notHere = mapOf(
        "render_to_main" to "a phone has one window",
        "fullscreen" to "a phone has one window",
        "window_size" to "a phone has one window",
        "auto_window_size" to "a phone has one window",
        "keep_on_top" to "a phone has one window",
        "mouse_cursor" to "no mouse cursor over the game",
        "pause_background" to "Android itself stops an app that isn't in front",
        "box_art" to "the app has no covers from GameTDB yet",
        "console_list" to "the choice of a console is a button here",
        "graphics_api" to "only Vulkan here",
        "usb_devices" to "Android hands USB devices over in its own way (Controllers, USB)",
        "wiimote_scan" to "real Wii Remotes come through a DolphinBar or Android's Bluetooth (Controllers)",
        "keys" to "a keyboard is bound under Controllers",
        "cut_edges" to "no control for the four edges yet",
        "free_look" to "no control for the camera yet",
    )

    /** Rows with several values, which SettingsActivity draws itself (special()). */
    val drawn = setOf("post_processing", "motion_servers", "gba", "toys", "usb_microphones", "kinect", "players", "buttons",
        "colour_correction", "stereo_3d")

    private const val SHARED = "shared"
    private const val CONSOLE = "console"
    private val both = setOf("gc", "wii")

    /** What a console's games get doesn't matter to these: they are the program's own. */
    private val programPages = setOf("program", "games")

    private fun here(row: SettingRow, screen: Screen, console: String): Boolean = when {
        row.id in notHere || row.kind == "special" && row.id !in drawn -> false
        screen == Screen.GENERAL -> row.page != SHARED && row.page != CONSOLE
        screen == Screen.SHARED -> row.page == SHARED
        row.page in programPages || row.lineFor(console) == null -> false
        // Motion servers belong to the controllers; a GameCube or Wii game could always have its own
        row.id == "motion_servers" -> screen == Screen.GAME && (console.isEmpty() || console in both)
        // (a camera is chosen for one game, never for all)
        row.id == "kinect" -> screen == Screen.GAME
        // (which pad an Xbox or Xbox 360 player has isn't chosen on a phone)
        row.id == "players" -> console.isEmpty() || console in both
        else -> true
    }

    fun part(row: SettingRow): Part = when {
        row.page == SHARED -> Part.SHARED
        row.page != CONSOLE -> Part.GENERAL
        row.advanced -> Part.ADVANCED
        row.heading == "Controllers" -> Part.CONTROLLERS
        else -> Part.OWN
    }

    /** The rows of a screen in the table's order. console: the page's or the game's ("": not known, nothing
     *  is left out). A shared row the consoles keep in different lines is there once for each on SHARED. */
    fun rows(all: List<SettingRow>, screen: Screen, console: String = ""): List<PlacedRow> = all.filter { here(it, screen, console) }.flatMap { r ->
        if (screen == Screen.SHARED || screen != Screen.GENERAL && console.isEmpty()) r.lines.map { PlacedRow(r, it) }
        else listOf(PlacedRow(r, r.lineFor(console)!!))
    }

    /** The consoles whose own value of a shared row isn't the general one: their ids and values. own: a console's id,
     *  a line's key and the value (NativeLibrary.sharedDifferences). */
    fun differing(own: List<List<String>>, line: SettingLine, general: String?): List<Pair<String, String>> =
        own.filter { it.size == 3 && it[1].lowercase() == line.key && line.has(it[0]) && it[2] != general }.map { it[0] to it[2] }

    /** The rows only some consoles' pages have, for a search from the general settings: row and a console's id. */
    fun elsewhere(all: List<SettingRow>, consoles: List<String>): List<Pair<SettingRow, String>> =
        all.filter { it.page == CONSOLE }.flatMap { r -> consoles.filter { here(r, Screen.CONSOLE, it) }.map { r to it } }
}
