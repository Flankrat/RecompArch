// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.divider.MaterialDivider
import com.google.android.material.materialswitch.MaterialSwitch

/**
 * A game's graphics mods, as the desktop hub's Properties > Graphics Mods (Dolphin's game
 * Properties tab): Dolphin's built-in mods for the game, the player's own (games/<game>/graphic_mods)
 * and each one's switch (runtime/gx/graphics_mods.h; kept in the game's graphic_mods.json, which a
 * running game watches). Used only while the Graphics mods setting is on.
 */
class GraphicsModsActivity : AppCompatActivity() {
    private lateinit var list: LinearLayout
    private lateinit var release: String

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        release = intent.getStringExtra(EXTRA_RELEASE) ?: ""
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = getString(R.string.graphics_mods)
            subtitle = intent.getStringExtra(EXTRA_TITLE)
            setNavigationIcon(R.drawable.ic_back)
            setNavigationOnClickListener { finish() }
        })
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = bars.left, top = bars.top, right = bars.right, bottom = bars.bottom)
            insets
        }
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        build()   // (a mod the player added meanwhile shows up)
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun note(text: String) {
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            setPadding(dp(16), dp(8), dp(16), dp(8))
        })
    }

    private fun build() {
        list.removeAllViews()
        note(getString(R.string.gm_off_note))
        val mods = NativeLibrary.graphicsMods(release).map { it.split('\t') }.filter { it.size >= 8 }
        if (mods.isEmpty()) note(getString(R.string.gm_none))
        for (m in mods) {
            val (source, path, title, author, about) = m
            val unsupported = m[6]
            list.addView(MaterialDivider(this))
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(16), dp(10), dp(8), dp(10))
            }
            val text = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            text.addView(TextView(this).apply {
                this.text = title
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodyLarge)
            })
            // (where it's from: built in, the player's own, Dolphin's user folder)
            val from = getString(when (source) { "system" -> R.string.gm_built_in; "user" -> R.string.gm_own; else -> R.string.gm_dolphin })
            text.addView(TextView(this).apply {
                this.text = if (author.isNotEmpty()) getString(R.string.gm_by, author, from) else from
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_LabelSmall)
            })
            if (about.isNotEmpty()) text.addView(TextView(this).apply {
                this.text = about
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            })
            if (unsupported.isNotEmpty()) text.addView(TextView(this).apply {
                this.text = getString(R.string.gm_needs, unsupported)
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
                setTextColor(0xFFE0664C.toInt())
            }) else if (m[7] == "1") text.addView(TextView(this).apply {
                this.text = getString(R.string.gm_nothing)
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
                alpha = 0.7f
            })
            row.addView(text, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            row.addView(MaterialSwitch(this).apply {
                isChecked = m[5] == "1"
                // (a mod that needs what isn't here yet can be turned off, not on)
                isEnabled = unsupported.isEmpty() || isChecked
                setOnCheckedChangeListener { b, on ->
                    if (!NativeLibrary.setGraphicsMod(release, source, path, on)) b.isChecked = !on
                }
            })
            list.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        list.addView(MaterialDivider(this))
        note(getString(R.string.gm_own_where))
    }

    companion object {
        private const val EXTRA_RELEASE = "release"
        private const val EXTRA_TITLE = "title"
        fun intent(context: Context, release: String, title: String = "") =
            Intent(context, GraphicsModsActivity::class.java).putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_TITLE, title)
    }
}
