// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import androidx.appcompat.app.AppCompatActivity

/**
 * The consoles this version plays, each leading to its page (SettingsActivity with a console): what the main
 * screen's "Console settings" opens while all games are shown. The list is the core's table of consoles.
 */
class ConsolesActivity : AppCompatActivity() {
    companion object {
        fun intent(context: Context) = Intent(context, ConsolesActivity::class.java)
    }

    private lateinit var list: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), dp(16)) }
        screen(getString(R.string.consoles), ScrollView(this).apply { id = R.id.consoles_scroll; addView(list) })
    }

    override fun onResume() {
        super.onResume()
        val focused = currentFocus?.tag
        list.removeAllViews()
        for (c in HubData.consoles) list.addView(row(c).also { if (c.id == focused) it.requestFocus() },
            LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
    }

    private fun row(c: ConsoleRow): View {
        val small = com.google.android.material.R.style.TextAppearance_Material3_BodySmall
        val lines = arrayListOf<View>(text(HubData.gamesText(this, c), small))
        if (c.key >= 0) lines.add(text(getString(if (NativeLibrary.haveKey(c.key)) R.string.key_in_place else R.string.key_missing, c.keyName), small))
        return cardRow(c.name, lines) { startActivity(SettingsActivity.console(this, c)) }.apply { tag = c.id }
    }
}
