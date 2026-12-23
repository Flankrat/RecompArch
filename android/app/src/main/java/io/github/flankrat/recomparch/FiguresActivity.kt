// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.OpenableColumns
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.ArrayAdapter
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.divider.MaterialDivider
import com.google.android.material.materialswitch.MaterialSwitch
import java.io.File

/**
 * The emulated Skylanders portal or Disney Infinity base, from the game menu: the desktop hub's
 * Tools > Skylanders Portal / Infinity Base windows and Dolphin's SkylanderPortalWindow /
 * InfinityBaseWindow. It runs in the game's process (the manifest's ":game"), so it talks to the
 * running game directly: the Emulate switch plugs the device in or out, and each slot's Load and
 * Clear send the hub's figure commands (runtime/ios/usb/figures.h). Figure files live in the app's
 * skylanders / infinity folders; a file picked elsewhere is copied there first, since the game
 * writes the figure's data back into its file as Dolphin does.
 */
class FiguresActivity : AppCompatActivity() {
    private var skylander = true
    private lateinit var list: LinearLayout
    private var pickingSlot = -1   // the slot a file from the picker goes to

    // a figure file from anywhere on the phone: copied into the app's folder, then put on
    private val pickFile = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null && pickingSlot >= 0) copyIn(uri)?.let { load(pickingSlot, it) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        skylander = intent.getBooleanExtra(EXTRA_SKYLANDER, true)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = getString(if (skylander) R.string.skylanders_portal else R.string.infinity_base)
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
        build()
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun note(text: String) {
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            setPadding(dp(16), dp(8), dp(16), dp(8))
        })
    }

    /** The slots' names: the portal's numbered slots, or the base's places as Dolphin names them. */
    private fun slotName(i: Int) =
        if (skylander) getString(R.string.figure_slot_n, i + 1) else resources.getStringArray(R.array.infinity_positions)[i]

    private fun build() {
        list.removeAllViews()
        // Dolphin's Emulate switch: the device plugged into the game or not
        val on = NativeLibrary.figureEmulated(skylander)
        list.addView(MaterialSwitch(this).apply {
            text = getString(if (skylander) R.string.emulate_skylander_portal else R.string.emulate_infinity_base)
            isChecked = on
            setPadding(dp(16), dp(8), dp(16), dp(8))
            setOnCheckedChangeListener { _, v -> NativeLibrary.figureSetEmulated(skylander, v); build() }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        if (!on) note(getString(R.string.figures_off_note))
        val shown = NativeLibrary.figureSlots(skylander)
        for (i in shown.indices) {
            list.addView(MaterialDivider(this))
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(16), dp(6), dp(8), dp(6))
            }
            val text = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            text.addView(TextView(this).apply {
                this.text = slotName(i)
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_LabelSmall)
            })
            // (what the game said: a name, nothing, or why the last one failed)
            val s = shown[i]
            text.addView(TextView(this).apply {
                this.text = when {
                    s.isEmpty() || s == "-" -> getString(R.string.figure_empty)
                    s.startsWith("!") -> s.substring(1)
                    else -> s
                }
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodyLarge)
                if (s.startsWith("!")) setTextColor(0xFFE0664C.toInt())
                if (s.isEmpty() || s == "-") alpha = 0.6f
            })
            row.addView(text, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            row.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                this.text = getString(R.string.figure_load)
                isEnabled = on
                setOnClickListener { loadMenu(i) }
            })
            row.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                this.text = getString(R.string.figure_clear)
                isEnabled = on && s.isNotEmpty() && s != "-" && !s.startsWith("!")
                setOnClickListener {
                    NativeLibrary.gameCommand(if (skylander) "skylander-clear $i" else "infinity-clear $i")
                    build()
                }
            })
            list.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        list.addView(MaterialDivider(this))
        note(getString(R.string.figures_where, NativeLibrary.figureFolder(skylander)))
    }

    /** Puts a figure file on a slot (the game answers at once: the rows are made again). */
    private fun load(slot: Int, path: String) {
        NativeLibrary.gameCommand(if (skylander) "skylander-load $slot $path" else "infinity-load $slot $path")
        build()
    }

    /** Load: a new figure, one of the files made before, or a file from elsewhere on the phone. */
    private fun loadMenu(slot: Int) {
        val files = NativeLibrary.figureFiles(skylander)
        val labels = listOf(getString(R.string.figure_new), getString(R.string.figure_other)) + files.map { File(it).name }
        MaterialAlertDialogBuilder(this)
            .setTitle(slotName(slot))
            .setItems(labels.toTypedArray()) { _, which ->
                when (which) {
                    0 -> newFigure(slot)
                    1 -> { pickingSlot = slot; pickFile.launch(arrayOf("*/*")) }
                    else -> load(slot, files[which - 2])
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** A new, empty figure of any kind Dolphin knows (searchable list), made and put on. */
    private fun newFigure(slot: Int) {
        val names = NativeLibrary.figureNames(skylander)
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), dp(8), dp(16), 0) }
        val search = EditText(this).apply { hint = getString(R.string.figure_search); isSingleLine = true }
        val adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, names.toMutableList())
        val view = ListView(this).apply { this.adapter = adapter }
        box.addView(search)
        box.addView(view, LinearLayout.LayoutParams(MATCH_PARENT, dp(360)))
        search.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun afterTextChanged(s: Editable?) {
                adapter.clear()
                adapter.addAll(names.filter { it.contains(s.toString(), ignoreCase = true) })
            }
        })
        val dialog = MaterialAlertDialogBuilder(this).setTitle(R.string.figure_new).setView(box)
            .setNegativeButton(R.string.cancel, null).create()
        view.setOnItemClickListener { _, _, position, _ ->
            dialog.dismiss()
            val name = adapter.getItem(position) ?: return@setOnItemClickListener
            val made = NativeLibrary.figureCreate(skylander, names.indexOf(name))
            if (made.startsWith("!")) {
                MaterialAlertDialogBuilder(this).setTitle(R.string.figure_new).setMessage(made.substring(1))
                    .setPositiveButton(android.R.string.ok, null).show()
            } else load(slot, made)
        }
        dialog.show()
    }

    /** Copies a picked file into the figure folder (keeping its name); its path there, or null. */
    private fun copyIn(uri: Uri): String? {
        var name = "figure"
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst() && !it.isNull(0)) name = plainFileName(it.getString(0))
        }
        val folder = File(NativeLibrary.figureFolder(skylander))
        var file = File(folder, name)
        var n = 2
        while (file.exists()) file = File(folder, "${name.substringBeforeLast('.')} ($n).${name.substringAfterLast('.', "bin")}").also { n++ }
        return try {
            contentResolver.openInputStream(uri)?.use { input -> file.outputStream().use { input.copyTo(it) } }
            file.absolutePath
        } catch (e: Exception) {
            MaterialAlertDialogBuilder(this).setTitle(R.string.figure_load).setMessage(e.message ?: e.toString())
                .setPositiveButton(android.R.string.ok, null).show()
            null
        }
    }

    companion object {
        private const val EXTRA_SKYLANDER = "skylander"
        private const val EXTRA_TITLE = "title"
        fun intent(context: Context, skylander: Boolean, title: String = "") =
            Intent(context, FiguresActivity::class.java).putExtra(EXTRA_SKYLANDER, skylander).putExtra(EXTRA_TITLE, title)
    }
}
