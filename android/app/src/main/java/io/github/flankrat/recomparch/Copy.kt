// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import java.io.InputStream

/**
 * Reads input to its end and hands each piece to take(buffer, its length, bytes so far). Returns the
 * bytes read, or -1 when there are more than most: reading stops there and the piece that goes past
 * it isn't handed on, so a wrong file can't fill the phone (0: the size isn't known, no limit).
 * Stops early, too, once canceled() is true.
 */
fun copyAtMost(input: InputStream, most: Long, canceled: () -> Boolean, take: (ByteArray, Int, Long) -> Unit): Long {
    val buf = ByteArray(1 shl 16)
    var sum = 0L
    while (!canceled()) {
        val n = input.read(buf)
        if (n < 0) break
        sum += n
        if (most > 0 && sum > most) return -1
        take(buf, n, sum)
    }
    return sum
}
