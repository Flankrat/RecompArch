// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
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
 * Controllers, as the desktop hub's Options > Controllers: each GameCube controller port and
 * each Wii Remote with its mapping (own or built-in), the hotkeys, and the phone's motion
 * controls. A port opens its mapping (MappingActivity). Which controller each player is stays
 * in Settings > Controls, as on the desktop. Controllers used here count for press-to-bind.
 */
class ControllersActivity : AppCompatActivity() {
    private lateinit var list: LinearLayout
    private val pads = GamepadInput()
    private lateinit var motion: MotionSensors

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        GamepadInput.usePorts(filesDir)
        UsbHid.context = applicationContext
        motion = MotionSensors(this)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(MaterialToolbar(this).apply {
            title = getString(R.string.controllers)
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
        motion.start()
        NativeLibrary.mapFocus(true)
        build()
    }

    override fun onPause() {
        NativeLibrary.mapFocus(false)
        motion.stop()
        pads.releaseAll()
        super.onPause()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean = pads.onKey(event) || super.dispatchKeyEvent(event)
    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) build()   // (Android's USB dialog closed: allowed or not)
    }
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean = pads.onMotion(event) || super.dispatchGenericMotionEvent(event)

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun build() {
        list.removeAllViews()
        val kinds = NativeLibrary.mapKinds().map { it.split('\t') }
        fun title(kind: String) = kinds.firstOrNull { it[0] == kind }?.getOrNull(1) ?: kind

        header(getString(R.string.ctl_gamecube_ports))
        for (i in 0 until 4) portRow("GCPad", i, getString(R.string.port_n, title("GCPad"), i + 1))
        header(getString(R.string.ctl_wii_remotes))
        for (i in 0 until 4) portRow("Wiimote", i, getString(R.string.port_n, title("Wiimote"), i + 1))
        // GBA (Integrated)'s buttons, for the ports set to it (Settings > Controls)
        header(title("GBA"))
        for (i in 0 until 4) portRow("GBA", i, getString(R.string.port_n, title("GBA"), i + 1))
        header(getString(R.string.ctl_other))
        portRow("Hotkeys", 0, title("Hotkeys"))

        // USB: a DolphinBar's real Wii Remotes and the GameCube adapter (Android asks once per plugging in)
        header(getString(R.string.ctl_usb))
        val usb = UsbHid.attached()
        if (usb.isEmpty()) note(getString(R.string.usb_none))
        for (d in usb) {
            val what = when (d.productId) {
                UsbHid.WII_REMOTE -> getString(R.string.usb_dolphinbar)
                UsbHid.GC_ADAPTER -> getString(R.string.usb_gc_adapter)
                else -> d.productName ?: "USB"
            }
            if (UsbHid.allowed(d)) note(getString(R.string.usb_ready, what))
            else list.addView(com.google.android.material.button.MaterialButton(this).apply {
                text = getString(R.string.usb_allow, what)
                setOnClickListener { UsbHid.ask(d) }
            }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { setMargins(dp(16), 0, dp(16), 0) })
        }
        note(getString(R.string.usb_about))

        // Wii Remotes paired over Bluetooth (experimental): what's connected, and pairing one
        header(getString(R.string.ctl_bt_wii))
        val remotes = ArrayList<android.view.InputDevice>()
        for (id in android.view.InputDevice.getDeviceIds()) {
            val d: android.view.InputDevice = android.view.InputDevice.getDevice(id) ?: continue
            val n = d.name
            if (GamepadInput.isWiiRemote(d) && !n.contains("Nunchuk") && !n.contains("Accelerometer") && !n.contains(" IR") &&
                !n.contains("Motion Plus")) remotes.add(d)
        }
        if (remotes.isEmpty()) note(getString(R.string.bt_wii_none))
        for (r in remotes) {
            val b: android.hardware.BatteryState = r.batteryState
            val battery = if (b.isPresent && !b.capacity.isNaN()) " (${(b.capacity * 100).toInt()}%)" else ""
            note(getString(R.string.bt_wii_connected, r.name + battery))
        }
        list.addView(com.google.android.material.button.MaterialButton(this).apply {
            text = getString(R.string.wii_pair)
            setOnClickListener { pairDialog() }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { setMargins(dp(16), 0, dp(16), 0) })
        note(getString(R.string.bt_wii_about))

        // the phone's own motion sensors
        list.addView(MaterialSwitch(this).apply {
            text = getString(R.string.motion_controls)
            isChecked = AppSettings.motion(this@ControllersActivity)
            isEnabled = motion.available
            setPadding(dp(16), dp(8), dp(16), dp(8))
            setOnCheckedChangeListener { _, on ->
                AppSettings.setBoolean(this@ControllersActivity, AppSettings.MOTION, on)
                if (on) motion.start() else motion.stop()
            }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        note(getString(if (motion.available) R.string.motion_controls_about else R.string.motion_unavailable))
        note(getString(R.string.controllers_note))
    }

    // ---- pairing a Wii Remote over Bluetooth (WiiPairing)

    private var pairing: WiiPairing? = null
    private var pendingPair: (() -> Unit)? = null
    private val askBluetooth = registerForActivityResult(androidx.activity.result.contract.ActivityResultContracts.RequestMultiplePermissions()) { r ->
        if (r.values.all { it }) pendingPair?.invoke()
        pendingPair = null
    }

    /** How the remote is put in pairing mode decides its PIN: the red SYNC button (the phone's
     *  address, which the player copies from the phone's settings) or 1+2 (the remote's own). */
    private fun pairDialog() {
        val field = com.google.android.material.textfield.TextInputEditText(this).apply {
            setText(AppSettings.btAddress(this@ControllersActivity))
            isSingleLine = true
        }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), 0)
            addView(TextView(this@ControllersActivity).apply { text = getString(R.string.wii_pair_about) })
            addView(com.google.android.material.textfield.TextInputLayout(this@ControllersActivity).apply {
                hint = getString(R.string.wii_pair_address)
                addView(field)
            })
        }
        com.google.android.material.dialog.MaterialAlertDialogBuilder(this)
            .setTitle(R.string.wii_pair)
            .setView(box)
            .setPositiveButton(R.string.wii_pair_sync) { _, _ ->
                val a = field.text?.toString()?.trim()?.uppercase() ?: ""
                if (!Regex("([0-9A-F]{2}:){5}[0-9A-F]{2}").matches(a)) {
                    com.google.android.material.dialog.MaterialAlertDialogBuilder(this).setMessage(R.string.wii_pair_bad_address)
                        .setPositiveButton(android.R.string.ok, null).show()
                } else {
                    AppSettings.setBtAddress(this, a)
                    pair(a)
                }
            }
            .setNeutralButton(R.string.wii_pair_12) { _, _ -> pair(null) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun pair(phoneAddress: String?) {
        val perms = arrayOf(android.Manifest.permission.BLUETOOTH_SCAN, android.Manifest.permission.BLUETOOTH_CONNECT)
        if (perms.any { checkSelfPermission(it) != android.content.pm.PackageManager.PERMISSION_GRANTED }) {
            pendingPair = { pair(phoneAddress) }
            askBluetooth.launch(perms)
            return
        }
        val line = TextView(this).apply { setPadding(dp(24), dp(16), dp(24), 0) }
        val dialog = com.google.android.material.dialog.MaterialAlertDialogBuilder(this)
            .setTitle(R.string.wii_pair).setView(line)
            .setNegativeButton(R.string.close) { _, _ -> pairing?.cancel() }
            .setCancelable(false).show()
        pairing = WiiPairing(this, phoneAddress) { text, done ->
            line.text = text
            if (done) { pairing = null; build() }
        }.also { it.start() }
        dialog.setOnDismissListener { pairing?.cancel(); pairing = null; build() }
    }

    private fun header(text: String) {
        list.addView(MaterialDivider(this))
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_TitleSmall)
            setPadding(dp(16), dp(16), dp(16), dp(4))
        })
    }

    private fun note(text: String) {
        list.addView(TextView(this).apply {
            this.text = text
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
            setPadding(dp(16), dp(4), dp(16), dp(8))
        })
    }

    /** One port: tap for its mapping. */
    private fun portRow(kind: String, port: Int, title: String) {
        val rows = NativeLibrary.mapGet(kind, port)
        val head = rows.firstOrNull()?.split('\t') ?: return
        val used = head.getOrNull(1) == "1"
        val always = head.getOrNull(4) == "1"
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(10), dp(16), dp(10))
            isClickable = true
            isFocusable = true
            setBackgroundResource(android.R.drawable.list_selector_background)
            setOnClickListener { startActivity(MappingActivity.intent(this@ControllersActivity, kind, port, title)) }
        }
        box.addView(TextView(this).apply {
            text = title
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodyLarge)
        })
        box.addView(TextView(this).apply {
            text = when {
                always -> head.getOrNull(3) ?: ""
                used -> getString(R.string.own_mapping, head.getOrNull(3) ?: "")
                else -> getString(R.string.builtin_mapping)
            }
            setTextAppearance(com.google.android.material.R.style.TextAppearance_Material3_BodySmall)
        })
        list.addView(box, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
    }

    companion object {
        fun intent(context: Context) = Intent(context, ControllersActivity::class.java)
    }
}
