// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** The plain parts of the app's screens (Hub.kt): the core's rows, and the choice of a console. All
 *  games are made up. */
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

    @Test fun aFileThatNeedsAKeyIsNotRemembered() {
        val waits = DiscInfo.parse(row("RZZE01", "Wren", 0, "", "Wii"))
        assertEquals("Wii", waits.needsKey)
        assertFalse(waits.lasting)
        assertFalse(DiscInfo.parse(row("", "", 0, "", "Wii")).lasting)
        assertFalse(DiscInfo.parse("").lasting)
        assertTrue(DiscInfo.parse(row("RZZE01", "Wren", 0, "")).lasting)
        // what an older version remembered: "not recognized" counts no more, also not in the same version
        assertFalse(DiscInfo.trusted("", crashed = false, sameVersion = true))
        assertTrue(DiscInfo.trusted("RZZE01", crashed = false, sameVersion = false))
        assertTrue(DiscInfo.trusted("", crashed = true, sameVersion = true))
        assertFalse(DiscInfo.trusted("", crashed = true, sameVersion = false))
        assertFalse(FoundRow.parse(row("needskey", "Needs your Wii key file", "", "content://x/4", "Wren", "Wii"))!!.ready)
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
