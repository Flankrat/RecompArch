// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.graphics.Typeface
import android.net.Uri
import android.text.InputType
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout

/**
 * The console keys (the player's own: typed or pasted in, or from their key file; none is included):
 * the Wii common key, the Xbox 360 executable key. For the screens that ask for one: make it while the
 * activity is made (it registers a file picker). changed: called when a key was saved.
 */
class PlayerKeys(private val activity: AppCompatActivity, private val changed: () -> Unit = {}) {
    companion object {
        /** The keys this app can take. */
        val all = listOf(NativeLibrary.KEY_WII, NativeLibrary.KEY_XBOX360)
    }

    // a file picker for each key: Android gives the file to the same one again, also when it ended the app meanwhile,
    // so a file picked for one key is never checked as the other
    private val pickKey = all.associateWith { which ->
        activity.registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let { fromFile(which, it) } }
    }

    fun name(which: Int): String = activity.getString(if (which == NativeLibrary.KEY_XBOX360) R.string.xbox360_key else R.string.wii_key)

    /** Why a game of this console can't be read yet, and where the app takes its key (Settings, Key files). */
    fun why(console: String): String =
        activity.getString(R.string.needs_key_why, console, name(if (console == "Xbox 360") NativeLibrary.KEY_XBOX360 else NativeLibrary.KEY_WII))

    fun ask(which: Int) {
        val pad = (24 * activity.resources.displayMetrics.density).toInt()
        val field = TextInputEditText(activity).apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS or
                InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            typeface = Typeface.MONOSPACE
            isSingleLine = true
        }
        val box = TextInputLayout(activity).apply {
            hint = activity.getString(R.string.key_hint, name(which))
            addView(field)
            setPadding(pad, pad / 3, pad, 0)
        }
        val dialog = MaterialAlertDialogBuilder(activity)
            .setTitle(name(which))
            .setMessage(if (NativeLibrary.haveKey(which)) activity.getString(R.string.key_have, name(which))
                        else activity.getString(if (which == NativeLibrary.KEY_WII) R.string.wii_key_enter else R.string.xbox360_key_enter))
            .setView(box)
            .setPositiveButton(R.string.save, null)
            .setNeutralButton(R.string.choose_key) { _, _ -> pickKey.getValue(which).launch(arrayOf("*/*")) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
        // (checked before it closes: a wrong key keeps the box open with the reason under it)
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val error = NativeLibrary.setKeyText(which, field.text?.toString() ?: "")
            if (error.isEmpty()) {
                dialog.dismiss()
                saved(which)
            } else box.error = error
        }
    }

    private fun fromFile(which: Int, uri: Uri) {
        val error = try {
            activity.contentResolver.openFileDescriptor(uri, "r")?.use { NativeLibrary.setKeyFile(which, "/proc/self/fd/${it.fd}") }
        } catch (_: Exception) { null } ?: activity.getString(R.string.cant_open)
        if (error.isEmpty()) saved(which) else message(name(which), error)
    }

    private fun saved(which: Int) {
        message(name(which), activity.getString(R.string.key_saved, name(which)))
        changed()
    }

    private fun message(title: String, text: String) {
        MaterialAlertDialogBuilder(activity).setTitle(title).setMessage(text).setPositiveButton(android.R.string.ok, null).show()
    }
}
