// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import java.io.File

/**
 * Who made what the program is built on: CREDITS.md (the package holds the repository's file), read by
 * the core as for the desktop hub's Help > Credits. With EXTRA_LICENCE: one of the licence texts of the
 * app's licences folder (tools/package_android.sh puts them there).
 */
class CreditsActivity : AppCompatActivity() {
    companion object {
        private const val EXTRA_LICENCE = "licence"
        fun intent(context: Context) = Intent(context, CreditsActivity::class.java)

        /** The licence texts the app holds, by name. */
        fun licences(context: Context): List<File> =
            File(context.filesDir, "licenses").listFiles()?.filter { it.isFile }?.sortedBy { it.name.lowercase() } ?: emptyList()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        val name = intent.getStringExtra(EXTRA_LICENCE)
        // (only one of the folder's own files, whatever the name says)
        val file = name?.let { n -> licences(this).firstOrNull { it.name == n } }
        val rows: List<Any> = if (name != null) paragraphs(file) else entries()
        screen(name ?: getString(R.string.credits_title), RecyclerView(this).apply {
            id = R.id.credits_list
            layoutManager = LinearLayoutManager(this@CreditsActivity)
            adapter = Rows(rows)
            clipToPadding = false
            setPadding(dp(16), dp(8), dp(16), dp(16))
        })
    }

    /** A section's title in the list. */
    private class Section(val title: String)
    /** The button for the licence texts. */
    private object Licences

    private fun entries(): List<Any> {
        val credits = try {
            NativeLibrary.credits(assets.open("CREDITS.md").use { it.readBytes() }).mapNotNull { CreditRow.parse(it) }
        } catch (_: Exception) { emptyList() }
        val out = ArrayList<Any>()
        out.add(getString(if (credits.isEmpty()) R.string.credits_missing else R.string.credits_intro))
        if (licences(this).isNotEmpty()) out.add(Licences)
        var section: String? = null
        for (c in credits) {
            if (c.section != section) out.add(Section(c.section))
            section = c.section
            out.add(c)
        }
        return out
    }

    /** A long text a paragraph at a time, so only what is on the screen is laid out. */
    private fun paragraphs(file: File?): List<Any> {
        val text = try { file?.readText() } catch (_: Exception) { null } ?: return listOf(getString(R.string.cant_open))
        return text.replace("\r\n", "\n").split(Regex("\n[ \t]*\n")).map { it.trimEnd() }.filter { it.isNotBlank() }
    }

    private fun open(url: String) {
        try {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(this, url, Toast.LENGTH_LONG).show()   // (no browser: the address to type)
        }
    }

    private fun pickLicence() {
        val files = licences(this)
        MaterialAlertDialogBuilder(this).setTitle(R.string.licence_texts)
            .setItems(files.map { it.name }.toTypedArray()) { _, i -> startActivity(intent(this).putExtra(EXTRA_LICENCE, files[i].name)) }
            .setNegativeButton(R.string.close, null).show()
    }

    private inner class Rows(val rows: List<Any>) : RecyclerView.Adapter<Rows.Holder>() {
        inner class Holder(val box: FrameLayout) : RecyclerView.ViewHolder(box)

        override fun getItemCount() = rows.size
        override fun onCreateViewHolder(parent: ViewGroup, viewType: Int) =
            Holder(FrameLayout(parent.context).apply { layoutParams = RecyclerView.LayoutParams(MATCH_PARENT, WRAP_CONTENT) })

        override fun onBindViewHolder(holder: Holder, position: Int) {
            holder.box.removeAllViews()
            holder.box.addView(when (val r = rows[position]) {
                is Section -> heading(r.title)
                is CreditRow -> credit(r)
                is Licences -> MaterialButton(this@CreditsActivity, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                    text = getString(R.string.licence_texts)
                    setOnClickListener { pickLicence() }
                    layoutParams = FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT)
                }
                // (each paragraph can be reached with a controller, so the list scrolls)
                else -> text(r as String).apply { setPadding(0, dp(6), 0, dp(6)); isFocusable = true }
            })
        }

        private fun credit(c: CreditRow) = LinearLayout(this@CreditsActivity).apply {
            orientation = LinearLayout.VERTICAL
            minimumHeight = dp(48)
            setPadding(dp(4), dp(8), dp(4), dp(8))
            addView(text(c.name, com.google.android.material.R.style.TextAppearance_Material3_TitleMedium).apply {
                if (c.url.isNotEmpty()) setTextColor(com.google.android.material.color.MaterialColors.getColor(this, androidx.appcompat.R.attr.colorPrimary))
            })
            val about = if (c.licence.isEmpty()) c.text else if (c.text.isEmpty()) c.licence else "${c.text} (${c.licence})"
            if (about.isNotEmpty()) addView(text(about, com.google.android.material.R.style.TextAppearance_Material3_BodySmall))
            isFocusable = true
            ViewCompat.setScreenReaderFocusable(this, true)
            if (c.url.isNotEmpty()) {
                val ripple = android.util.TypedValue()
                theme.resolveAttribute(android.R.attr.selectableItemBackground, ripple, true)
                setBackgroundResource(ripple.resourceId)
                setOnClickListener { open(c.url) }
                ViewCompat.replaceAccessibilityAction(this,
                    androidx.core.view.accessibility.AccessibilityNodeInfoCompat.AccessibilityActionCompat.ACTION_CLICK,
                    getString(R.string.open_page), null)
            }
        }
    }
}
