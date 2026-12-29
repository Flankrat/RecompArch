// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/**
 * Which of the four ports a controller has: the port is the player. It keeps the port until it goes away itself;
 * nobody moves up. Android gives a controller a new device ID each time it connects, but always the same
 * descriptor: one that comes back has its port again (as input/pad_ports.h on a PC).
 */
class PadPorts(private val gone: (Int) -> Boolean) {
    private val ids = arrayOfNulls<Int>(4)
    private val descriptors = arrayOfNulls<String>(4)

    /** The device in a port; null: none so far. */
    fun device(port: Int): Int? = ids.getOrNull(port)

    /** The device's port, given to it the first time it is used; null: all four are taken. */
    fun portOf(id: Int, descriptor: String): Int? {
        val has = ids.indexOf(id)
        if (has >= 0) return has
        val free = (0..3).filter { p -> ids[p].let { it == null || gone(it) } }
        val port = free.firstOrNull { descriptors[it] == descriptor } ?: free.firstOrNull() ?: return null
        ids[port] = id
        descriptors[port] = descriptor
        return port
    }
}
