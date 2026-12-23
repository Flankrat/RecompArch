// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.InputStream

/** The update download's limit (Copy.kt). Run: gradlew :app:testDebugUnitTest */
class CopyTest {
    private fun copy(input: InputStream, most: Long, out: ByteArrayOutputStream) =
        copyAtMost(input, most, { false }) { b, n, _ -> out.write(b, 0, n) }

    @Test fun takesAFileOfTheRightSize() {
        val data = ByteArray(200_000) { it.toByte() }
        for (most in listOf(200_000L, 300_000L, 0L)) {
            val out = ByteArrayOutputStream()
            assertEquals(200_000L, copy(ByteArrayInputStream(data), most, out))
            assertArrayEquals(data, out.toByteArray())
        }
    }

    @Test fun stopsAtTheSizeOfTheRelease() {
        var given = 0L
        val endless = object : InputStream() {
            override fun read() = 0
            override fun read(b: ByteArray, off: Int, len: Int): Int {
                given += len
                check(given < 10_000_000) { "it reads on" }
                return len
            }
        }
        val out = ByteArrayOutputStream()
        assertEquals(-1L, copy(endless, 100_000, out))
        assertTrue(out.size() <= 100_000)
        assertEquals(-1L, copy(ByteArrayInputStream(ByteArray(11)), 10, ByteArrayOutputStream()))
    }

    @Test fun stopsWhenCanceled() {
        var asked = 0
        assertEquals(65536L * 2, copyAtMost(ByteArrayInputStream(ByteArray(1 shl 20)), 0, { ++asked > 2 }) { _, _, _ -> })
    }
}
