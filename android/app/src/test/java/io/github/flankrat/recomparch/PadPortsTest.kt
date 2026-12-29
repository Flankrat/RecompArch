// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertEquals
import org.junit.Test

/** Which port each of the phone's controllers has (PadPorts.kt). */
class PadPortsTest {
    @Test
    fun aControllerKeepsItsPort() {
        val there = mutableSetOf("a", "b", "c")
        val ports = PadPorts({ it in there })
        assertEquals(listOf(0, 1, 2), listOf(ports.portOf(10, "a"), ports.portOf(11, "b"), ports.portOf(12, "c")))
        there -= "a"
        assertEquals(listOf(1, 2), listOf(ports.portOf(11, "b"), ports.portOf(12, "c")))    // nobody moves up
        there += "a"
        assertEquals(0, ports.portOf(13, "a"))                                              // back, with a new number
        assertEquals(13, ports.device(0))
        there -= setOf("b", "c")
        there += "c"
        assertEquals(2, ports.portOf(14, "c"))                                              // before the other one is
        there += "new"
        assertEquals(1, ports.portOf(15, "new"))                                            // a new one: the lowest free port
        there += "b"
        assertEquals(3, ports.portOf(16, "b"))
        there += "fifth"
        assertEquals(null, ports.portOf(17, "fifth"))
    }

    @Test
    fun aGameHasTheAppsNumbers() {
        val there = mutableSetOf("a", "b", "c")
        var kept = ""
        val app = PadPorts({ it in there }) { kept = it }
        app.portOf(1, "a"); app.portOf(2, "b"); app.portOf(3, "c")
        there -= "a"
        var game = PadPorts({ it in there }) { kept = it }
        game.take(kept)
        assertEquals(listOf(2, 1), listOf(game.portOf(3, "c"), game.portOf(2, "b")))        // 2 and 3 without 1
        there -= "c"
        game = PadPorts({ it in there }) { kept = it }
        game.take(kept)
        assertEquals(1, game.portOf(2, "b"))                                                // only controller 2: player 2
        there += "new"
        assertEquals(0, game.portOf(4, "new"))
        app.take(kept)                                                                      // the app hears of it
        assertEquals(listOf(0, 1), listOf(app.portOf(4, "new"), app.portOf(2, "b")))
        // one that is connected but not used yet keeps its number while another one comes
        there += setOf("c", "d")
        game = PadPorts({ it in there })
        game.take(kept)
        assertEquals(3, game.portOf(6, "d"))
        game = PadPorts({ it in there })
        game.take("")
        assertEquals(0, game.portOf(2, "b"))                                                // nothing known: from 1
    }
}
