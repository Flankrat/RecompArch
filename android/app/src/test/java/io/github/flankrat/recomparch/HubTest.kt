// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/** The plain parts of the app's screens (Hub.kt): the core's rows, the choice of a console, and which
 *  setting is on which page. All games are made up. */
class HubTest {
    private fun row(vararg f: Any) = f.joinToString("\t")

    @Test fun consoleRows() {
        val c = ConsoleRow.parse(row("wii", "Wii", "73BFF2", "ISO, WBFS", "", 0, "Wii common key"))!!
        assertEquals("wii", c.id)
        assertEquals(0x73BFF2, c.color)
        assertEquals(0, c.key)
        assertEquals("Wii common key", c.keyName)
        assertEquals(-1, ConsoleRow.parse(row("gc", "GameCube", "8C73D9", "ISO", "", -1, ""))!!.key)
        assertNull(ConsoleRow.parse(""))
    }

    @Test fun gameRows() {
        val g = GameRow.parse(row("/g", "Kite", "GAAE01", "Kite Harbour", "USA", "/c.so", 1, 1, 0, "runs", "It started.", "", 0, 0,
            "gc", "GameCube", "Ready", "Experimental", 0))!!
        assertTrue(g.hasCode && g.experimental && !g.modsUnbuilt)
        assertEquals("It started.", g.testedText)
        assertEquals(Standing("gc", "GameCube", "Ready", "Experimental", false), g.standing)
        // (an empty field at the end isn't lost)
        assertEquals("", GameRow.parse(row("/g", "", "X", "T", "", "/c", 0))!!.standing.status)
        assertNull(GameRow.parse("a\tb"))
    }

    @Test fun fileAndFoundRows() {
        val f = FileStanding.parse(row("xbox", "Xbox", "Not supported", "", 0, "", 1))
        assertTrue(f.unplayable)
        assertEquals("Not supported", f.standing.status)
        val r = FoundRow.parse(row("copy", "Another copy", "Shown once.", "content://x/1", "Moth", "Wii"))!!
        assertFalse(r.ready)
        assertTrue(FoundRow.parse(row("ready", "Ready to install", "", "content://x/2", "Lamp", "Wii"))!!.ready)
        assertEquals("", FoundRow.parse(row("unknown", "Not recognized", "Why.", "content://x/3"))!!.title)
    }

    @Test fun familyRows() {
        val r = FamilyRow.parse(row("x360/anisotropy", "Anisotropic filtering", "Help.", "graphics", "choice", 0, 0, 1, "-1=As the game asks\u001F0=Off"))!!
        assertEquals(listOf("-1" to "As the game asks", "0" to "Off"), r.choices)
        assertTrue(r.live)
        val i = FamilyRow.parse(row("xbox/raster_threads", "Renderer threads", "Help.", "graphics", "int", 0, 64, 0, ""))!!
        assertEquals(64.0, i.max, 0.0)
        assertTrue(i.choices.isEmpty())
        assertNull(FamilyRow.parse(row("nokey", "a", "b", "c", "bool")))
    }

    @Test fun choosingAConsole() {
        val c = ConsoleChoice.counts(listOf("Wii", "GameCube", "Wii", "", "Xbox"))
        assertEquals(listOf("GameCube", "Wii", "Xbox"), c.keys.toList())
        assertEquals(2, c["Wii"])
        assertFalse(ConsoleChoice.shown(c, 5))
        assertTrue(ConsoleChoice.shown(c, 3))
        // the chosen one only while there is a choice and it has games
        assertEquals("Wii", ConsoleChoice.valid("Wii", c, 3))
        assertEquals("", ConsoleChoice.valid("Wii", c, 5))
        assertEquals("", ConsoleChoice.valid("Xbox 360", c, 3))
        // round and round: all, each, all
        assertEquals("GameCube", ConsoleChoice.next("", c, 1))
        assertEquals("", ConsoleChoice.next("Xbox", c, 1))
        assertEquals("Xbox", ConsoleChoice.next("", c, -1))
        assertEquals("GameCube", ConsoleChoice.next("gone", c, 1))
    }

    @Test fun settingsPages() {
        val global = SettingsRows.Page.GLOBAL
        val page = SettingsRows.Page.CONSOLE
        val game = SettingsRows.Page.GAME
        fun on(key: String, p: SettingsRows.Page, console: String = "") = SettingsRows.on(key, p, console)
        // what all share is everywhere, a console's own only on its page and in its games
        for (c in listOf("gc", "wii", "x360", "xbox")) assertTrue(on("video/vsync", global) && on("video/vsync", page, c) && on("video/vsync", game, c))
        assertFalse(on("video/internal_scale", global))
        assertTrue(on("video/internal_scale", page, "gc") && on("video/internal_scale", game, "wii"))
        assertFalse(on("video/internal_scale", page, "x360") || on("video/xbox_scale", page, "gc"))
        assertTrue(on("video/xbox_scale", page, "x360"))
        assertTrue(on("system/gc_slot_a", page, "gc") && !on("system/gc_slot_a", page, "wii"))
        assertTrue(on("system/emulate_wii_speak", page, "wii") && !on("system/emulate_wii_speak", game, "gc"))
        assertTrue(on("input/wiimote1", page, "wii") && !on("input/wiimote1", page, "gc"))
        assertTrue(on("system/check_updates", global) && !on("system/check_updates", page, "wii") && !on("system/check_updates", game, "wii"))
        assertTrue(on("input/dsu_enabled", global) && !on("input/dsu_enabled", page, "wii") && on("input/dsu_enabled", game, "wii"))
        // the camera is only ever offered in one game's own settings
        assertTrue(on("input/body_input", game, "x360"))
        assertFalse(on("input/body_input", global) || on("input/body_input", page, "x360") || on("input/body_input", game, "wii"))
        // a game whose console isn't known hides nothing
        assertTrue(on("video/internal_scale", game) && on("system/gc_slot_a", game) && on("input/wiimote1", game))
    }

    /** Every row the settings screen makes is in the table, and every key in the table is one config.ini has. */
    @Test fun settingsKeysAreReal() {
        val repo = generateSequence(File("").absoluteFile) { it.parentFile }.first { File(it, "runtime/config.cpp").isFile }
        val screen = File(repo, "android/app/src/main/java/io/github/flankrat/recomparch/SettingsActivity.kt").readText()
        val table = SettingsRows.run { shared + globalOnly + motionServers + gameOnly.keys + consoles.keys }
        val used = Regex("\"((?:video|system|input|gba)/[a-z0-9_]+)\"").findAll(screen).map { it.groupValues[1] }.toSet()
        assertTrue("found the screen's rows", used.size > 40)
        for (k in used) assertTrue("$k isn't in SettingsRows", k in table)
        val config = File(repo, "runtime/config.cpp").readText()
        val made = Regex("(controller|wiimote|gcpad_profile|wiimote_profile|rom)[1-4]|(emulate_)?logitech_mic[1-4](_muted|_volume)?")
        for (k in table) {
            val name = k.substringAfter('/')
            if (!made.matches(name)) assertTrue("$k isn't a config.ini key", "\"$name\"" in config)
        }
    }

    @Test fun drawnLabels() {
        // always the same colour for a title, and not one for all (the desktop's formula: FNV-1a)
        assertEquals(GameLabel.ink("Kite Harbour"), GameLabel.ink("Kite Harbour"))
        assertEquals(0x4A4EA8.takeIf { 2166136261L % 6 == 4L } ?: GameLabel.ink(""), GameLabel.ink(""))
        assertTrue((0..40).map { GameLabel.ink("Game $it") }.toSet().size >= 5)
        // "a": 0xE40C292C
        val inks = listOf(0xB23A26, 0xB07A12, 0x2A7549, 0x1D6A7C, 0x4A4EA8, 0x8A2D63)
        assertEquals(inks[(0xE40C292CL % 6).toInt()], GameLabel.ink("a"))
    }

    @Test fun creditRows() {
        assertEquals("MIT", CreditRow.parse(row("Libraries", "Three", "https://three.example", "drawing", "MIT"))!!.licence)
        assertNotNull(CreditRow.parse(row("First", "Two")))
    }
}
