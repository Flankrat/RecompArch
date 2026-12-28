// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import androidx.appcompat.app.AppCompatActivity
import com.google.android.material.color.MaterialColors

/**
 * The key files the app can use, each with whether it is there; a tap adds or replaces it (PlayerKeys.ask):
 * the desktop hub's Settings > Program > "Key files...". A key itself is never shown.
 */
class KeyFilesActivity : AppCompatActivity() {
    companion object {
        fun intent(context: Context) = Intent(context, KeyFilesActivity::class.java)
    }

    private lateinit var keys: PlayerKeys
    private lateinit var list: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        keys = PlayerKeys(this) { show() }
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), dp(16)) }
        screen(getString(R.string.key_files), ScrollView(this).apply { addView(list) })
    }

    override fun onResume() {
        super.onResume()
        show()
    }

    private fun show() {
        val focused = currentFocus?.tag
        list.removeAllViews()
        list.addView(text(getString(R.string.key_files_note)))
        for (which in PlayerKeys.all) {
            val have = NativeLibrary.haveKey(which)
            // (green and red as on the desktop; the words say it too)
            val state = text(getString(if (have) R.string.key_here else R.string.key_not_here)).apply {
                setTextColor(if (have) statusColor(true) else MaterialColors.getColor(this, androidx.appcompat.R.attr.colorError))
            }
            val row = cardRow(keys.name(which), listOf(state)) { keys.ask(which) }.apply { tag = which }
            list.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
            if (which == focused) row.requestFocus()
        }
    }
}
