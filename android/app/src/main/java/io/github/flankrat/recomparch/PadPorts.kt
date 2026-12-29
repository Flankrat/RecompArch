// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/**
 * Which of the four ports a controller has: the port is the player. It keeps the port until it goes away itself;
 * nobody moves up. Android gives a controller a new device ID each time it connects, but always the same
 * descriptor: one that comes back has its port again (as input/pad_ports.h on a PC).
 *
 * there: whether a controller with this descriptor is connected. keep: takes the numbers as text, whenever they
 * change, for the app's other process (take): the game's numbers are the app's.
 */
class PadPorts(private val there: (String) -> Boolean, private val keep: (String) -> Unit = {}) {
    private val ids = arrayOfNulls<Int>(4)
    private val descriptors = arrayOfNulls<String>(4)

    /** The device in a port, once it was used here; null: none. */
    fun device(port: Int): Int? = ids.getOrNull(port)

    /** The device's port, given to it the first time it is used; null: all four are taken. */
    fun portOf(id: Int, descriptor: String): Int? {
        var port = descriptors.indexOf(descriptor)
        if (port < 0) {
            port = (0..3).firstOrNull { p -> descriptors[p].let { it == null || !there(it) } } ?: return null
            descriptors[port] = descriptor
            keep(descriptors.joinToString(",") { it ?: "" })
        }
        ids[port] = id
        return port
    }

    /** The numbers as they were given to `keep` ("": none). */
    fun take(text: String) {
        val now = text.split(",")
        for (p in 0..3) {
            val descriptor = now.getOrNull(p)?.ifEmpty { null }
            if (descriptor != descriptors[p]) ids[p] = null
            descriptors[p] = descriptor
        }
    }
}
