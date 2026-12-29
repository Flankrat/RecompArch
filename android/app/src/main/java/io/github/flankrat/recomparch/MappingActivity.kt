// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.button.MaterialButton
import com.google.android.material.checkbox.MaterialCheckBox
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.divider.MaterialDivider
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout

/**
 * One port's mapping, as the desktop hub's mapping window (ui/controllers_ui.cpp) and Dolphin's:
 * the device it reads, "Use this mapping", each control's binding (tap, then press what should
 * drive it; tap and hold for more: add another, type one, clear), the number settings, the
 * Default and Clear buttons, and profiles. Each control shows what it reads now. Every change is
 * saved at once (controllers/<Kind><N>.ini in the app's folder).
 */
class MappingActivity : AppCompatActivity() {
    companion object {
        private const val EXTRA_KIND = "kind"
        private const val EXTRA_PORT = "port"
        private const val EXTRA_TITLE = "title"

        fun intent(context: Context, kind: String, port: Int, title: String) = Intent(context, MappingActivity::class.java)
            .putExtra(EXTRA_KIND, kind).putExtra(EXTRA_PORT, port).putExtra(EXTRA_TITLE, title)
    }

    private lateinit var kind: String
    private var port = 0
    private lateinit var list: LinearLayout
    private val pads = GamepadInput()
    private lateinit var motion: MotionSensors
    private val ui = Handler(Looper.getMainLooper())
    private val bars = HashMap<Int, LinearProgressIndicator>()   // control index -> its live bar
    private var allDevices = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        GamepadInput.usePorts(filesDir)
        kind = intent.getStringExtra(EXTRA_KIND) ?: "GCPad"
        port = intent.getIntExtra(EXTRA_PORT, 0)
        motion = MotionSensors(this)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = intent.getStringExtra(EXTRA_TITLE) ?: kind
            setNavigationIcon(R.drawable.ic_back)
            setNavigationOnClickListener { finish() }
            menu.add(R.string.map_default).setOnMenuItemClickListener {
                NativeLibrary.mapDefault(kind, port); build(); true
            }
            menu.add(R.string.map_clear).setOnMenuItemClickListener {
                MaterialAlertDialogBuilder(this@MappingActivity).setMessage(R.string.map_clear_ask)
                    .setPositiveButton(R.string.map_clear) { _, _ -> NativeLibrary.mapClear(kind, port); build() }
                    .setNegativeButton(android.R.string.cancel, null).show()
                true
            }
            menu.add(R.string.profile_save).setOnMenuItemClickListener { saveProfile(); true }
            menu.add(R.string.profile_load).setOnMenuItemClickListener { loadProfile(); true }
        })
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(16), 0, dp(16), dp(16)) }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = b.left, top = b.top, right = b.right, bottom = b.bottom)
            insets
        }
        setContentView(root)
        build()
    }

    // what each control reads now, ten times a second
    private val tick = object : Runnable {
        override fun run() {
            val v = NativeLibrary.mapValues(kind, port)
            for ((i, bar) in bars) if (i < v.size) bar.setProgressCompat((v[i] * 100).toInt(), false)
            ui.postDelayed(this, 100)
        }
    }

    override fun onResume() {
        super.onResume()
        motion.start()
        NativeLibrary.mapFocus(true)
        ui.post(tick)
    }

    override fun onPause() {
        ui.removeCallbacks(tick)
        NativeLibrary.mapFocus(false)
        motion.stop()
        pads.releaseAll()
        super.onPause()
    }

    // (a keyboard's keys are bindable too: the core's "Keyboard" device)
    override fun dispatchKeyEvent(event: KeyEvent): Boolean =
        pads.onKey(event) || Keyboard.onKey(event) || super.dispatchKeyEvent(event)
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean = pads.onMotion(event) || super.dispatchGenericMotionEvent(event)

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private class Control(val index: Int, val group: String, val name: String, val binding: String)
    private class Setting(val key: String, val group: String, val label: String, val value: Int, val min: Int, val max: Int,
                          val format: String, val choices: List<String>)

    /** The whole screen again from the mapping as it is now. */
    private fun build() {
        list.removeAllViews()
        bars.clear()
        val rows = NativeLibrary.mapGet(kind, port).map { it.split('\t') }
        val head = rows.firstOrNull { it[0] == "port" } ?: return
        val used = head[1] == "1"
        val device = head[2]
        val always = head[4] == "1"
        val controls = rows.filter { it[0] == "control" && it.size >= 5 }.map { Control(it[1].toInt(), it[2], it[3], it[4]) }
        val settings = rows.filter { it[0] == "setting" && it.size >= 9 }.map {
            Setting(it[1], it[2], it[3], it[4].toInt(), it[5].toInt(), it[6].toInt(), it[7], it[8].split('|').filter { c -> c.isNotEmpty() })
        }
        val columns = rows.filter { it[0] == "column" }.flatMap { it[1].split('|') }

        // the device, and whether the game reads this mapping
        list.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
            text = getString(R.string.map_device, head[3])
            setOnClickListener { pickDevice(device) }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(8) })
        if (!always) list.addView(MaterialSwitch(this).apply {
            text = getString(R.string.map_use)
            isChecked = used
            setOnCheckedChangeListener { _, on -> NativeLibrary.mapSetUsed(kind, port, on); build() }
        })
        list.addView(TextView(this).apply {
            text = getString(if (always) R.string.map_hotkeys_about else if (used) R.string.map_used_about else R.string.map_builtin_about)
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
        })
        list.addView(MaterialCheckBox(this).apply {
            text = getString(R.string.map_all_devices)
            isChecked = allDevices
            setOnCheckedChangeListener { _, on -> allDevices = on }
        })

        // the choices (the Wii Remote's Extension) at the top, as Dolphin's Extension box
        for (s in settings.filter { it.choices.isNotEmpty() }) {
            list.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                text = "${s.label}: ${s.choices.getOrNull(s.value) ?: s.value}"
                setOnClickListener {
                    MaterialAlertDialogBuilder(this@MappingActivity).setTitle(s.label)
                        .setSingleChoiceItems(s.choices.toTypedArray(), s.value) { d, which ->
                            NativeLibrary.mapSetSetting(kind, port, s.key, which); d.dismiss(); build()
                        }.show()
                }
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            // a Wii Remote with a Classic Controller: its own mapping
            if (kind == "Wiimote" && s.key == "extension" && s.value == 2)
                list.addView(MaterialButton(this).apply {
                    text = getString(R.string.map_classic)
                    setOnClickListener {
                        startActivity(intent(this@MappingActivity, "Classic", port, getString(R.string.classic_n, port + 1)))
                    }
                }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }

        // the groups in the kind's order (its columns), each with its controls and settings
        val groups = (columns + controls.map { it.group } + settings.filter { it.choices.isEmpty() }.map { it.group })
            .distinct().filter { it.isNotEmpty() }
        for (g in groups) {
            val cs = controls.filter { it.group == g }
            val ss = settings.filter { it.group == g && it.choices.isEmpty() }
            if (cs.isEmpty() && ss.isEmpty()) continue
            list.addView(MaterialDivider(this), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(12) })
            list.addView(TextView(this).apply {
                text = g
                setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleSmall)
                setPadding(0, dp(8), 0, dp(4))
            })
            for (c in cs) controlRow(c)
            for (s in ss) settingRow(s)
        }
    }

    /** A control: its name, its binding (tap to bind) and what it reads now. */
    private fun controlRow(c: Control) {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(2), 0, dp(2))
        }
        row.addView(TextView(this).apply { text = c.name }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 0.3f))
        row.addView(MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
            text = c.binding.ifEmpty { "—" }
            isAllCaps = false
            maxLines = 2
            setOnClickListener { detect(c, false) }
            setOnLongClickListener { more(c); true }
        }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 0.5f))
        val bar = LinearProgressIndicator(this).apply { max = 100; setPadding(dp(8), 0, 0, 0) }
        bars[c.index] = bar
        row.addView(bar, LinearLayout.LayoutParams(0, WRAP_CONTENT, 0.2f))
        list.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
    }

    /** A number setting (a dead zone, the pointer's speed): a slider. */
    private fun settingRow(s: Setting) {
        fun shown(v: Int) = if (s.format.isNotEmpty()) s.format.replace("%d", "$v").replace("%%", "%") else "$v"
        val label = TextView(this).apply { text = "${s.label}: ${shown(s.value)}" }
        list.addView(label)
        list.addView(SeekBar(this).apply {
            max = s.max - s.min
            progress = s.value - s.min
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, p: Int, fromUser: Boolean) { label.text = "${s.label}: ${shown(p + s.min)}" }
                override fun onStartTrackingTouch(bar: SeekBar) {}
                override fun onStopTrackingTouch(bar: SeekBar) { NativeLibrary.mapSetSetting(kind, port, s.key, bar.progress + s.min) }
            })
        })
    }

    /** Press to bind: waits up to five seconds for an input (several held together: a combination). */
    private fun detect(c: Control, add: Boolean) {
        NativeLibrary.mapDetectStart(kind, port, c.index, allDevices, add)
        var dialog: AlertDialog? = null
        val poll = object : Runnable {
            override fun run() {
                val r = NativeLibrary.mapDetectPoll(kind, port)
                if (r.isEmpty()) { ui.postDelayed(this, 30); return }
                dialog?.dismiss()
                build()
            }
        }
        dialog = MaterialAlertDialogBuilder(this)
            .setTitle(c.name)
            .setMessage(getString(if (allDevices) R.string.map_press_any else R.string.map_press))
            .setNegativeButton(android.R.string.cancel) { _, _ -> ui.removeCallbacks(poll) }
            .setOnCancelListener { ui.removeCallbacks(poll) }
            .show()
        // (the dialog takes the controller's keys while it's open: pass them on)
        dialog.setOnKeyListener { _, _, event -> pads.onKey(event) || Keyboard.onKey(event) }
        ui.postDelayed(poll, 30)
    }

    /** Tap and hold a control: add another binding, type one, or clear it. */
    private fun more(c: Control) {
        val items = arrayOf(getString(R.string.map_add), getString(R.string.map_type), getString(R.string.map_clear_one))
        MaterialAlertDialogBuilder(this).setTitle(c.name).setItems(items) { _, which ->
            when (which) {
                0 -> detect(c, true)
                1 -> typeBinding(c)
                2 -> { NativeLibrary.mapSetBind(kind, port, c.index, ""); build() }
            }
        }.show()
    }

    /** A binding typed in, as Dolphin's expressions in their simple form ("A", "LB & A", "Phone:Accel Up"; '|' between alternatives). */
    private fun typeBinding(c: Control) {
        val field = TextInputEditText(this).apply { setText(c.binding); inputType = InputType.TYPE_CLASS_TEXT }
        val box = TextInputLayout(this).apply {
            hint = getString(R.string.map_type_hint)
            setPadding(dp(20), dp(8), dp(20), 0)
            addView(field)
        }
        MaterialAlertDialogBuilder(this).setTitle(c.name).setView(box)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                NativeLibrary.mapSetBind(kind, port, c.index, field.text?.toString() ?: ""); build()
            }
            .setNegativeButton(android.R.string.cancel, null).show()
    }

    private fun pickDevice(current: String) {
        val devices = NativeLibrary.mapDevices().map { it.split('\t') }.toMutableList()
        if (devices.none { it[0] == current }) devices.add(0, listOf(current, getString(R.string.map_not_connected, current)))
        MaterialAlertDialogBuilder(this).setTitle(R.string.map_device_title)
            .setSingleChoiceItems(devices.map { d -> d.getOrElse(1) { d[0] } }.toTypedArray(), devices.indexOfFirst { it[0] == current }) { d, which ->
                NativeLibrary.mapSetDevice(kind, port, devices[which][0]); d.dismiss(); build()
            }
            .setNeutralButton(R.string.map_refresh) { _, _ -> pickDevice(current) }
            .show()
    }

    private fun saveProfile() {
        val field = TextInputEditText(this).apply { inputType = InputType.TYPE_CLASS_TEXT }
        val box = TextInputLayout(this).apply {
            hint = getString(R.string.profile_name)
            setPadding(dp(20), dp(8), dp(20), 0)
            addView(field)
        }
        MaterialAlertDialogBuilder(this).setTitle(R.string.profile_save).setView(box)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                val name = field.text?.toString()?.trim() ?: ""
                if (name.isNotEmpty()) NativeLibrary.mapSaveProfile(kind, port, name)
            }
            .setNegativeButton(android.R.string.cancel, null).show()
    }

    private fun loadProfile() {
        val names = NativeLibrary.mapProfiles(kind)
        if (names.isEmpty()) {
            MaterialAlertDialogBuilder(this).setMessage(R.string.profile_none).setPositiveButton(android.R.string.ok, null).show()
            return
        }
        MaterialAlertDialogBuilder(this).setTitle(R.string.profile_load).setItems(names) { _, which ->
            NativeLibrary.mapLoadProfile(kind, port, names[which]); build()
        }.show()
    }
}
