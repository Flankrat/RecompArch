// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.flankrat.recomparch

import android.app.Activity
import android.os.Handler
import android.os.Looper
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.widget.LinearLayout
import android.widget.TextView
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout

/**
 * Reports to the developers, as the desktop launcher offers them (report_send.h): a crash
 * report from the last game played, or "Report this game", shown with what it holds, a note
 * the player may add, and Send / Don't send. Nothing is sent unless the player presses Send.
 */
object Reports {
    private var askedThisLaunch = false

    /** The newest report not sent or declined yet, once per launch of the app. */
    fun offerPending(activity: Activity) {
        if (askedThisLaunch) return
        askedThisLaunch = true
        Thread {
            val row = NativeLibrary.reportsPending().firstOrNull() ?: return@Thread
            Handler(Looper.getMainLooper()).post { if (!activity.isFinishing) show(activity, row, crash = true) }
        }.start()
    }

    /** "Report this game": a new report for the release, then the same dialog. */
    fun reportGame(activity: Activity, release: String, dataDir: String) {
        // the new report's row (as reportsPending's), "" if it couldn't be made
        val row = NativeLibrary.reportMakeGame(release, dataDir)
        if (row.isEmpty()) {
            MaterialAlertDialogBuilder(activity).setMessage(R.string.report_cant_make).setPositiveButton(android.R.string.ok, null).show()
            return
        }
        show(activity, row, crash = false)
    }

    private fun show(activity: Activity, row: String, crash: Boolean) {
        val f = row.split('\t')
        if (f.size < 6) return
        val (dir, kind, what, game, whenText) = f
        val files = f[5].split('|').filter { it.isNotEmpty() }
        val d = activity.resources.displayMetrics.density
        fun dp(v: Int) = (v * d).toInt()
        val note = TextInputEditText(activity).apply { minLines = 2 }
        val box = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(8), dp(24), 0)
            addView(TextView(activity).apply {
                text = buildString {
                    if (crash) append(activity.getString(R.string.report_intro, kind)).append("\n\n")
                    if (what.isNotEmpty()) append(what).append("\n")
                    if (game.isNotEmpty()) append(game).append("\n")
                    if (whenText.isNotEmpty()) append(whenText).append("\n")
                    append("\n").append(activity.getString(R.string.report_files, files.joinToString(", ")))
                }
            })
            addView(TextInputLayout(activity).apply {
                hint = activity.getString(R.string.report_note)
                addView(note)
            }, LinearLayout.LayoutParams(MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = dp(8) })
        }
        MaterialAlertDialogBuilder(activity)
            .setTitle(if (crash) R.string.report_title_crash else R.string.report_title_game)
            .setView(box)
            .setPositiveButton(R.string.report_send) { _, _ -> send(activity, dir, note.text?.toString() ?: "") }
            .setNegativeButton(R.string.report_dont) { _, _ -> NativeLibrary.reportDecline(dir) }
            .setNeutralButton(R.string.report_later, null)
            .show()
    }

    private fun send(activity: Activity, dir: String, note: String) {
        val wait = MaterialAlertDialogBuilder(activity).setMessage(R.string.report_sending).setCancelable(false).show()
        Thread {
            val r = NativeLibrary.reportSend(dir, note)
            Handler(Looper.getMainLooper()).post {
                wait.dismiss()
                // sent: dismissed by itself, a short note instead of a dialog to close (as the
                // desktop hub's status bar); one that couldn't be sent says why in a dialog
                if (r[0] == "1") android.widget.Toast.makeText(activity, r[1], android.widget.Toast.LENGTH_SHORT).show()
                else MaterialAlertDialogBuilder(activity).setMessage(r[1]).setPositiveButton(android.R.string.ok, null).show()
            }
        }.start()
    }
}
