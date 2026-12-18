// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.flankrat.recomparch

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Handler
import android.os.Looper

/**
 * Pairs a Wii Remote with the phone over Bluetooth (experimental), which Android's own
 * Bluetooth screen can't do: the remote wants a PIN made of raw bytes, a Bluetooth address
 * backwards, as Dolphin's Windows pairing and the "Pair Wiimote" app send it:
 *  - pressed the red SYNC button: the phone's own address (the remote remembers the phone, and
 *    later any of its buttons connects it again);
 *  - held 1+2: the remote's own address (for this time).
 * Once paired, Android connects it as a Bluetooth HID device and the Linux kernel's Wii Remote
 * driver (in Android's common kernel) makes its buttons and Nunchuk an input device, which the
 * app reads like a controller (GamepadInput). The remote's own motion sensor and camera reach no
 * app that way, so the pointer and tilt come from touch or the phone's motion controls.
 */
@SuppressLint("MissingPermission")   // (ControllersActivity asks for Bluetooth's permissions first)
class WiiPairing(private val context: Context, private val phoneAddress: String?, private val status: (String, Boolean) -> Unit) {
    private val adapter: BluetoothAdapter? = context.getSystemService(BluetoothManager::class.java)?.adapter
    private val ui = Handler(Looper.getMainLooper())
    private var registered = false
    private var target: BluetoothDevice? = null

    /** The PIN for this remote: an address's six bytes, last byte first. */
    private fun pin(remote: BluetoothDevice): ByteArray {
        val address = phoneAddress?.takeIf { it.isNotBlank() } ?: remote.address
        return address.split(':').map { it.toInt(16).toByte() }.reversed().toByteArray()
    }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, intent: Intent) {
            val device = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java) ?: return
            when (intent.action) {
                BluetoothDevice.ACTION_FOUND -> {
                    val name = device.name ?: return
                    if (target != null || !name.startsWith("Nintendo RVL-CNT-01")) return
                    target = device
                    adapter?.cancelDiscovery()
                    status(context.getString(R.string.wii_pair_found, name), false)
                    if (device.bondState == BluetoothDevice.BOND_BONDED) finish(true) else device.createBond()
                }
                BluetoothDevice.ACTION_PAIRING_REQUEST -> {
                    if (device.address != target?.address) return
                    // (the remote's PIN is bytes no one could type: given here, the system's dialog skipped)
                    device.setPin(pin(device))
                    abortBroadcast()
                }
                BluetoothDevice.ACTION_BOND_STATE_CHANGED -> {
                    if (device.address != target?.address) return
                    when (intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)) {
                        BluetoothDevice.BOND_BONDED -> finish(true)
                        BluetoothDevice.BOND_NONE -> finish(false)
                    }
                }
                BluetoothAdapter.ACTION_DISCOVERY_FINISHED -> if (target == null) finish(false)
            }
        }
    }

    /** Looks for a remote in pairing mode for about 12 seconds and pairs the first one found. */
    fun start() {
        val a = adapter
        if (a == null || !a.isEnabled) { status(context.getString(R.string.wii_pair_bt_off), true); return }
        context.registerReceiver(receiver, IntentFilter().apply {
            addAction(BluetoothDevice.ACTION_FOUND)
            addAction(BluetoothDevice.ACTION_PAIRING_REQUEST)
            addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
            addAction(BluetoothAdapter.ACTION_DISCOVERY_FINISHED)
            priority = IntentFilter.SYSTEM_HIGH_PRIORITY - 1   // (before the system's pairing dialog)
        }, Context.RECEIVER_EXPORTED)
        registered = true
        status(context.getString(R.string.wii_pair_searching), false)
        a.startDiscovery()
        ui.postDelayed({ if (target == null) { a.cancelDiscovery(); finish(false) } }, 20_000)
    }

    private fun finish(ok: Boolean) {
        if (!registered) return
        registered = false
        try { context.unregisterReceiver(receiver) } catch (_: Exception) {}
        status(context.getString(if (ok) R.string.wii_pair_done else if (target == null) R.string.wii_pair_none else R.string.wii_pair_failed), true)
    }

    fun cancel() {
        adapter?.cancelDiscovery()
        if (registered) {
            registered = false
            try { context.unregisterReceiver(receiver) } catch (_: Exception) {}
        }
    }
}
