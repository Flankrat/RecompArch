// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.os.Build
import java.io.File

/**
 * The app's own crashes (a Kotlin/Java exception on one of its screens): written to
 * app_crash.txt in the app's folder before Android ends the process, so the main screen's
 * Share log can send it. The game's crashes have their own reports (crash_reports/); these
 * are the screens' (Settings, Mods, the game list), which otherwise leave nothing behind.
 */
object CrashLog {
    const val FILE = "app_crash.txt"
    @Volatile private var installed = false

    /** Once per process (every activity calls it: the game runs in a process of its own). */
    fun install(context: Context) {
        if (installed) return
        installed = true
        val file = File(context.applicationContext.filesDir, FILE)
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            try {
                // (the newest crash first; the file keeps the last few)
                val old = if (file.isFile) file.readText().take(64 * 1024) else ""
                val now = java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", java.util.Locale.ROOT).format(java.util.Date())
                file.writeText("$now  ${BuildConfig.VERSION_NAME}  Android ${Build.VERSION.RELEASE} (${Build.MODEL})  " +
                    "thread ${thread.name}\n${error.stackTraceToString()}\n$old")
            } catch (_: Throwable) {}
            previous?.uncaughtException(thread, error)
        }
    }
}
