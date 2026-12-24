// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

class InstallQueueTest {
    private fun items(vararg names: String) = names.map { InstallQueue.Item(it, "Title $it") }
    private fun <T> InstallQueue<T>.finish() {
        val until = System.nanoTime() + 30_000_000_000L
        while (running) { assertTrue("still running", System.nanoTime() < until); Thread.sleep(5) }
    }

    @Test fun oneAfterAnotherAndOneFailureStopsNothing() {
        val q = InstallQueue<String>()
        val order = CopyOnWriteArrayList<String>()
        assertTrue(q.start(items("a", "b", "c", "d")) {
            order.add(it)
            when (it) { "b" -> "damaged"; "c" -> throw IllegalStateException("gone"); else -> "" }
        })
        q.finish()
        assertEquals(listOf("a", "b", "c", "d"), order)
        val r = q.takeResults()!!
        assertEquals(listOf("", "damaged", "gone", ""), r.map { it.error })
        assertEquals("Title b", r[1].item.title)
        assertNull("told once", q.takeResults())
    }

    @Test fun whatItSaysWhileItRuns() {
        val q = InstallQueue<String>()
        val begun = CountDownLatch(1)
        val go = CountDownLatch(1)
        assertNull(q.takeResults())
        assertFalse("nothing to do", q.start(emptyList()) { "" })
        q.start(items("a", "b")) { if (it == "b") { begun.countDown(); go.await(30, TimeUnit.SECONDS) }; "" }
        assertTrue(begun.await(30, TimeUnit.SECONDS))
        assertTrue(q.running)
        assertEquals(1, q.index)
        assertEquals(2, q.count)
        assertEquals("Title b", q.current!!.title)
        assertNull(q.takeResults())
        assertFalse("one set at a time", q.start(items("c")) { "" })
        go.countDown()
        q.finish()
        assertEquals(2, q.takeResults()!!.size)
        assertTrue("and again", q.start(items("c")) { "" })
        q.finish()
        assertEquals(listOf("Title c"), q.takeResults()!!.map { it.item.title })
    }

    @Test fun cancel() {
        val q = InstallQueue<String>()
        val begun = CountDownLatch(1)
        val go = CountDownLatch(1)
        val order = CopyOnWriteArrayList<String>()
        q.start(items("a", "bad", "b", "c")) {
            order.add(it)
            if (it == "b") { begun.countDown(); go.await(30, TimeUnit.SECONDS); "stopped" } else if (it == "bad") "damaged" else ""
        }
        assertTrue(begun.await(30, TimeUnit.SECONDS))
        q.cancel()
        go.countDown()
        q.finish()
        assertEquals("the next one isn't begun", listOf("a", "bad", "b"), order)
        // what was done before stands; the one Cancel stopped is no failure
        assertEquals(listOf("a", "bad"), q.takeResults()!!.map { it.item.file })
    }

    /** Cancel pressed while a file is only being opened: the core's mark stays, and an old one doesn't stop the next queue. */
    @Test fun cancelJustBeforeAnInstall() {
        val q = InstallQueue<String>()
        val mark = AtomicBoolean(true)   // (left from an older Cancel; the core's: InstallProgress::cancel)
        val opening = CountDownLatch(1)
        val go = CountDownLatch(1)
        val written = CopyOnWriteArrayList<String>()
        fun install(file: String): String {
            if (file == "b") { opening.countDown(); go.await(30, TimeUnit.SECONDS) }
            if (mark.get()) return "stopped"
            written.add(file)
            return ""
        }
        q.start(items("a", "b", "c"), { mark.set(false) }, ::install)
        assertTrue(opening.await(30, TimeUnit.SECONDS))
        q.cancel { mark.set(true) }
        assertTrue("until the one being stopped has ended", q.running && q.cancelled)
        assertFalse(q.start(items("d"), { mark.set(false) }, ::install))
        assertTrue("a start that was refused doesn't undo the Cancel", mark.get())
        go.countDown()
        q.finish()
        assertEquals(listOf("a"), written)
        assertEquals(listOf("a"), q.takeResults()!!.map { it.item.file })
        q.cancel { mark.set(true) }
        assertTrue(q.start(items("d"), { mark.set(false) }, ::install))
        q.finish()
        assertEquals("nothing is left of the old Cancel", listOf("a", "d"), written)
    }

    /** One that failed by itself before Cancel is still told. */
    @Test fun aFailureBeforeCancelIsTold() {
        val q = InstallQueue<String>()
        q.start(items("bad", "b")) { if (it == "b") { q.cancel(); "" } else "damaged" }
        q.finish()
        assertEquals(listOf("damaged", ""), q.takeResults()!!.map { it.error })
    }
}
