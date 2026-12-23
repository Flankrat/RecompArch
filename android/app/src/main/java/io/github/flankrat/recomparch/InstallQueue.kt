// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/**
 * Games installed one after another, on a thread of its own and apart from any screen: turning the
 * phone, folding it, larger text or a controller that connects can end a screen, and the install goes
 * on; whichever screen is there shows it. One that fails doesn't stop the others.
 *
 * T is what installs a game (the app: its file's address). No Android in it (unit tests: src/test).
 */
class InstallQueue<T> {
    data class Item<T>(val file: T, val title: String)
    /** error "": installed. */
    data class Result<T>(val item: Item<T>, val error: String)

    private var items: List<Item<T>> = emptyList()
    private var done: List<Result<T>> = emptyList()
    private var stop = false
    private var stopped = false   // Cancel ended the one that was being installed (the last of `done`)
    private var active = false
    private var unread = false

    val running: Boolean @Synchronized get() = active
    /** The one being installed (0 on), of how many. */
    val index: Int @Synchronized get() = done.size
    val count: Int @Synchronized get() = items.size
    val current: Item<T>? @Synchronized get() = items.getOrNull(done.size)
    val cancelled: Boolean @Synchronized get() = stop

    /** Starts installing these (false: some are being installed already, or there is nothing to do).
     *  install blocks and answers "" or why not. begin is called once before the first: what is left of an older
     *  Cancel goes there and not in install, which would wipe one pressed just before it. */
    fun start(files: List<Item<T>>, begin: () -> Unit = {}, install: (T) -> String): Boolean {
        synchronized(this) {
            if (active || files.isEmpty()) return false
            items = files
            done = emptyList()
            stop = false
            stopped = false
            active = true
            unread = false
            begin()
        }
        Thread({
            for (item in files) {
                if (cancelled) break
                val error = try { install(item.file) } catch (e: Exception) { e.message ?: e.toString() }
                synchronized(this) { done = done + Result(item, error); stopped = stop && error.isNotEmpty() }
            }
            synchronized(this) { active = false; unread = true }
        }, "install").start()
        return true
    }

    /** Leaves out what hasn't begun. stopCurrent tells the one being installed (NativeLibrary.installCancel). It runs on until it
     *  notices: running stays true, and nothing new can be started, until then. */
    @Synchronized fun cancel(stopCurrent: () -> Unit = {}) { stop = true; if (active) stopCurrent() }

    /** What came of it, once: null while it runs, or when it was taken already. After Cancel, the one it
     *  stopped isn't among the failures. */
    @Synchronized fun takeResults(): List<Result<T>>? {
        if (active || !unread) return null
        unread = false
        return if (stopped) done.dropLast(1) else done
    }
}
