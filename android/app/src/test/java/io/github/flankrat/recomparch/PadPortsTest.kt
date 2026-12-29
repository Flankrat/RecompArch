// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertEquals
import org.junit.Test

/** Which port each of the phone's controllers has (PadPorts.kt). */
class PadPortsTest {
    @Test
    fun aControllerKeepsItsPort() {
        val there = mutableSetOf(10, 11, 12)
        val ports = PadPorts { it !in there }
        assertEquals(listOf(0, 1, 2), listOf(ports.portOf(10, "a"), ports.portOf(11, "b"), ports.portOf(12, "c")))
        there -= 10
        assertEquals(listOf(1, 2), listOf(ports.portOf(11, "b"), ports.portOf(12, "c")))    // nobody moves up
        there += 13
        assertEquals(0, ports.portOf(13, "a"))                                              // back, with a new number
        assertEquals(13, ports.device(0))
        there -= setOf(11, 12)
        there += 14
        assertEquals(2, ports.portOf(14, "c"))                                              // before the other one is
        there += 15
        assertEquals(1, ports.portOf(15, "new"))                                            // a new one: the lowest free port
        there += 16
        assertEquals(3, ports.portOf(16, "b"))
        there += 17
        assertEquals(null, ports.portOf(17, "fifth"))
    }
}
