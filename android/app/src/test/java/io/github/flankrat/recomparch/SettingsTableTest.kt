// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import io.github.flankrat.recomparch.SettingsPlan.Part
import io.github.flankrat.recomparch.SettingsPlan.Screen
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/** Where the app shows the rows of the program's table of settings (SettingsTable.kt). */
class SettingsTableTest {
    private fun line(consoles: String, section: String, keys: String, choices: String = "", low: Any = 0, high: Any = 0, restart: Int = 0) =
        listOf(consoles, section, keys, choices, low, high, restart).joinToString("\u001F")
    private fun row(id: String, page: String, kind: String, vararg lines: String, name: String = id, heading: String = "", advanced: Boolean = false) =
        SettingRow.parse(listOf(id, name, "What $id does.", "word", page, "Page", heading, if (advanced) 1 else 0, kind, lines.joinToString("\u001E")).joinToString("\t"))!!

    private val resolution = row("internal_resolution", "shared", "choice", line("gc wii", "[Video]", "internal_scale", "1=1x (640 x 528)|2=2x"),
        line("x360", "[Video]", "xbox_scale", "1=1x (1280 x 720)", restart = 1), name = "Internal resolution", heading = "Picture")
    private val table = listOf(
        row("fullscreen", "window", "switch", line("", "[Video]", "fullscreen")),
        row("vsync", "window", "switch", line("", "[Video]", "vsync")),
        row("volume", "sound", "number", line("", "[System]", "volume", "", 0, 100)),
        resolution,
        row("free_look", "console", "special", line("gc wii", "[Video]", "free_look free_look_control"), advanced = true),
        row("motion_servers", "controllers", "special", line("", "[Input]", "dsu_enabled dsu_servers"), advanced = true),
        row("check_updates", "program", "switch", line("", "[System]", "check_updates")),
        row("slot_a", "console", "choice", line("gc", "[System]", "gc_slot_a", "nothing=Nothing")),
        row("kinect", "console", "special", line("x360", "[Input]", "body_input camera_device camera_mirror")),
        row("players", "console", "special", line("gc", "[Input]", "controller#"), line("x360 xbox", "[Input]", "xbox_profile#"), heading = "Controllers"),
        row("disable_fog", "console", "switch", line("gc wii", "[Video]", "disable_fog"), advanced = true),
    )
    private fun ids(screen: Screen, console: String = "") = SettingsPlan.rows(table, screen, console).map { it.row.id }

    @Test fun rowsAreRead() {
        assertEquals("video/internal_scale", resolution.lines[0].key)
        assertEquals(setOf("gc", "wii"), resolution.lines[0].consoles)
        assertEquals(listOf("1" to "1x (640 x 528)", "2" to "2x"), resolution.lines[0].choices)
        assertEquals("video/xbox_scale", resolution.lineFor("x360")!!.key)
        assertNull(resolution.lineFor("xbox"))
        // (whether a running game takes it differs from console to console)
        assertTrue(!resolution.lines[0].restart && resolution.lines[1].restart)
        assertEquals(100.0, table[2].lines[0].high, 0.0)
        assertNull(SettingRow.parse(""))
        assertNull(SettingRow.parse("a\tb"))
        assertNull(SettingRow.parse(listOf("a", "b", "", "", "window", "", "", 0, "switch", "").joinToString("\t")))
    }

    @Test fun eachScreenHasItsRows() {
        assertEquals(listOf("vsync", "volume", "motion_servers", "check_updates"), ids(Screen.GENERAL))
        // a shared row the consoles keep apart is there for each of them
        assertEquals(listOf("video/internal_scale", "video/xbox_scale"), SettingsPlan.rows(table, Screen.SHARED).map { it.line.key })
        assertEquals(listOf("vsync", "volume", "internal_resolution", "slot_a", "players", "disable_fog"), ids(Screen.CONSOLE, "gc"))
        assertEquals("video/xbox_scale", SettingsPlan.rows(table, Screen.CONSOLE, "x360").single { it.row.id == "internal_resolution" }.line.key)
        assertEquals(listOf("vsync", "volume"), ids(Screen.CONSOLE, "xbox"))
        assertTrue("motion_servers" in ids(Screen.GAME, "wii") && "motion_servers" !in ids(Screen.GAME, "xbox"))
        // the program's own settings are never a console's or a game's
        for (s in listOf(Screen.CONSOLE, Screen.GAME)) for (c in listOf("gc", "wii", "x360", "xbox")) assertFalse("check_updates" in ids(s, c))
        // a game whose console isn't known hides nothing it could need
        assertTrue(ids(Screen.GAME).containsAll(listOf("internal_resolution", "slot_a", "disable_fog", "kinect")))
    }

    /** A camera is only ever offered in one game's own settings. */
    @Test fun theCameraIsOnlyInAGame() {
        assertTrue("kinect" in ids(Screen.GAME, "x360"))
        assertFalse("kinect" in ids(Screen.CONSOLE, "x360") || "kinect" in ids(Screen.GENERAL) || "kinect" in ids(Screen.SHARED) || "kinect" in ids(Screen.GAME, "wii"))
        assertFalse(SettingsPlan.elsewhere(table, listOf("gc", "wii", "x360", "xbox")).any { it.first.id == "kinect" })
    }

    @Test fun partsOfAPage() {
        fun part(id: String) = SettingsPlan.part(table.first { it.id == id })
        assertEquals(Part.OWN, part("slot_a"))
        assertEquals(Part.SHARED, part("internal_resolution"))
        assertEquals(Part.CONTROLLERS, part("players"))
        assertEquals(Part.ADVANCED, part("disable_fog"))
        assertEquals(Part.GENERAL, part("vsync"))
    }

    @Test fun rowsAreFound() {
        assertTrue(resolution.matches("RESOL") && resolution.matches("640 internal") && resolution.matches("word"))
        assertFalse(resolution.matches("fog"))
        assertEquals(listOf("slot_a" to "gc", "disable_fog" to "gc", "disable_fog" to "wii"),
            SettingsPlan.elsewhere(table, listOf("gc", "wii")).filter { it.first.id != "players" }.map { it.first.id to it.second })
    }

    /** The shared page names a console only while its value isn't the general one. */
    @Test fun consolesThatDiffer() {
        val own = listOf(listOf("gc", "video/internal_scale", "2"), listOf("wii", "Video/internal_scale", "4"), listOf("x360", "video/xbox_scale", "1"), listOf("wii"))
        assertEquals(listOf("wii" to "4"), SettingsPlan.differing(own, resolution.lines[0], "2"))
        assertEquals(listOf("gc" to "2"), SettingsPlan.differing(own, resolution.lines[0], "4"))
        assertEquals(listOf("x360" to "1"), SettingsPlan.differing(own, resolution.lines[1], null))
        assertEquals(emptyList<Pair<String, String>>(), SettingsPlan.differing(own, resolution.lines[1], "1"))
    }

    private val repo = generateSequence(File("").absoluteFile) { it.parentFile }.first { File(it, "runtime/settings_table.cpp").isFile }
    private val source = File(repo, "runtime/settings_table.cpp").readText()

    /** Every row of the real table with several values is either drawn by the app or named as left out: a new one can't be forgotten. */
    @Test fun noSpecialRowIsForgotten() {
        val rows = Regex("\\{ \"([a-z0-9_]+)\", \"[^\"]+\", \"").findAll(source).toList()
        assertTrue("found the table's rows", rows.size > 50)
        val special = rows.filterIndexed { i, m ->
            "K::Special" in source.substring(m.range.first, rows.getOrNull(i + 1)?.range?.first ?: source.indexOf("the families' tables"))
        }.map { it.groupValues[1] }.toSet()
        assertTrue("found the special ones", "colour_correction" in special && "vsync" !in special)
        for (id in special) assertTrue("$id is neither drawn nor left out", (id in SettingsPlan.drawn) != (id in SettingsPlan.notHere))
        val all = rows.map { it.groupValues[1] }.toSet()
        for (id in SettingsPlan.drawn + SettingsPlan.notHere.keys) assertTrue("$id isn't in the table", id in all)
    }

    /** The lines SettingsActivity writes for the special rows are the settings file's. */
    @Test fun theScreensOwnKeysAreReal() {
        val screen = File(repo, "android/app/src/main/java/io/github/flankrat/recomparch/SettingsActivity.kt").readText()
        val used = Regex("\"(?:video|system|input|gba)/([a-z0-9_]+)\"").findAll(screen).map { it.groupValues[1] }.toSet()
        assertTrue("found the screen's rows", used.size > 10)
        val config = File(repo, "runtime/config.cpp").readText()
        val made = Regex("rom[1-4]?")
        for (k in used) if (!made.matches(k)) assertTrue("$k isn't a config.ini key", "\"$k\"" in config)
    }
}
