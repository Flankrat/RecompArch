// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import androidx.activity.result.contract.ActivityResultContract
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.button.MaterialButton
import com.google.android.material.checkbox.MaterialCheckBox

/**
 * What is in a folder the player just added (HubData.found): every game file with what can be done with
 * it, in the desktop hub's order and words (ui/found_games.h). The games that are ready are ticked;
 * Install hands the ticked ones back to the main screen.
 */
class FoundGamesActivity : AppCompatActivity() {
    /** Shows it; the answer: the files to install. */
    class Pick : ActivityResultContract<Unit, List<Uri>>() {
        override fun createIntent(context: Context, input: Unit) = Intent(context, FoundGamesActivity::class.java)
        override fun parseResult(resultCode: Int, intent: Intent?): List<Uri> =
            intent?.getStringArrayExtra(EXTRA_FILES)?.map { Uri.parse(it) } ?: emptyList()
    }

    companion object {
        const val EXTRA_FILES = "files"
        private const val STATE_OFF = "off"
    }

    private lateinit var rows: List<FoundRow>
    private val off = HashSet<String>()   // ready games the player doesn't want now
    private lateinit var install: MaterialButton

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        rows = HubData.found
        if (rows.isEmpty()) { finish(); return }   // (the app was ended meanwhile: the main screen lists the games anyway)
        savedInstanceState?.getStringArrayList(STATE_OFF)?.let { off.addAll(it) }
        val list = RecyclerView(this).apply {
            id = R.id.found_list
            layoutManager = LinearLayoutManager(this@FoundGamesActivity)
            adapter = Rows()
            clipToPadding = false
            setPadding(0, dp(8), 0, dp(8))
        }
        val later = MaterialButton(this, null, androidx.appcompat.R.attr.borderlessButtonStyle).apply {
            text = getString(R.string.not_now)
            setOnClickListener { finish() }
        }
        install = MaterialButton(this).apply {
            setOnClickListener {
                setResult(RESULT_OK, Intent().putExtra(EXTRA_FILES, picked().map { it.file }.toTypedArray()))
                finish()
            }
        }
        val buttons = WrapRow(this, atEnd = true, gap = dp(8)).apply {
            setPadding(dp(16), dp(8), dp(16), dp(8))
            addView(later)
            addView(install)
        }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(list, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
            addView(buttons, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        screen(getString(R.string.games_found), box)
        count()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putStringArrayList(STATE_OFF, ArrayList(off))
    }

    private fun picked() = rows.filter { it.ready && it.file !in off }

    private fun count() {
        val n = picked().size
        install.isEnabled = n > 0
        install.text = if (n > 0) resources.getQuantityString(R.plurals.install_n, n, n) else getString(R.string.install)
    }

    private inner class Rows : RecyclerView.Adapter<Rows.Holder>() {
        inner class Holder(val box: LinearLayout) : RecyclerView.ViewHolder(box)

        override fun getItemCount() = rows.size
        override fun onCreateViewHolder(parent: ViewGroup, viewType: Int) = Holder(LinearLayout(parent.context).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = RecyclerView.LayoutParams(MATCH_PARENT, WRAP_CONTENT)
            setPadding(dp(16), dp(4), dp(16), dp(4))
        })

        override fun onBindViewHolder(holder: Holder, position: Int) {
            val r = rows[position]
            val file = r.file.let { Uri.parse(it).lastPathSegment ?: it }.substringAfterLast('/').substringAfterLast(':')
            val name = r.title.ifEmpty { file }
            val about = listOf(r.stateText, r.console, if (r.title.isEmpty()) "" else file).filter { it.isNotEmpty() }.joinToString(" · ")
            holder.box.removeAllViews()
            if (r.ready) holder.box.addView(MaterialCheckBox(this@FoundGamesActivity).apply {
                text = name
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleMedium)
                minimumHeight = dp(48)
                contentDescription = "$name. $about"   // (read as one with its tick)
                isChecked = r.file !in off
                setOnCheckedChangeListener { _, on -> if (on) off.remove(r.file) else off.add(r.file); count() }
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            else holder.box.addView(text(name, com.google.android.material.R.style.TextAppearance_Material3_TitleMedium).apply {
                setPadding(0, dp(8), 0, 0)
            })
            holder.box.addView(text(about, com.google.android.material.R.style.TextAppearance_Material3_BodySmall).apply {
                if (r.ready) { setPadding(dp(32), 0, 0, 0); importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO }
            })
            if (r.why.isNotEmpty()) holder.box.addView(text(r.why, com.google.android.material.R.style.TextAppearance_Material3_BodySmall))
            // (a file there is nothing to do with: one stop for a screen reader, and one for a controller, so
            // the list scrolls to it)
            ViewCompat.setScreenReaderFocusable(holder.box, !r.ready)
            holder.box.isFocusable = !r.ready
        }
    }
}
