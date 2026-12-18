// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.flankrat.recomparch

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager

/**
 * USB HID devices for the core (platform/android/hid.cpp), as Dolphin's Android app reaches them
 * (WiimoteAdapter.java): a Mayflash DolphinBar in mode 4 (each of its four interfaces is one real
 * Wii Remote) and the GameCube Controller Adapter for Wii U. A device is listed once the player
 * has allowed the app to use it; the first time one is seen, Android's own dialog asks.
 * Reports go through the interface's interrupt pipes, report ID first; a device without an
 * output pipe gets them as HID SET_REPORT requests on the control pipe.
 */
object UsbHid {
    private const val ACTION_PERMISSION = "io.github.flankrat.recomparch.USB_PERMISSION"
    private const val NINTENDO = 0x057E
    const val WII_REMOTE = 0x0306          // (a DolphinBar's interfaces say they are Wii Remotes)
    const val GC_ADAPTER = 0x0337

    @Volatile var context: Context? = null   // the app's (set by each process's first screen)

    private class Open(val device: String, val iface: UsbInterface, val input: UsbEndpoint?, val output: UsbEndpoint?)
    private val open = HashMap<Int, Open>()
    private val connections = HashMap<String, Pair<UsbDeviceConnection, Int>>()   // device -> connection, users
    private val asked = HashSet<String>()
    private var nextHandle = 1

    private fun manager(): UsbManager? = context?.getSystemService(UsbManager::class.java)

    /** The devices of this kind connected now (allowed or not): Nintendo's, as Dolphin looks for. */
    fun attached(product: Int = 0): List<UsbDevice> =
        manager()?.deviceList?.values?.filter { it.vendorId == NINTENDO && (product == 0 || it.productId == product) } ?: emptyList()

    fun allowed(device: UsbDevice) = manager()?.hasPermission(device) == true

    /** Android's dialog asking the player to let the app use the device (once per plugging in). */
    fun ask(device: UsbDevice) {
        val c = context ?: return
        val intent = PendingIntent.getBroadcast(c, 0, Intent(ACTION_PERMISSION).setPackage(c.packageName),
            PendingIntent.FLAG_MUTABLE)
        manager()?.requestPermission(device, intent)
    }

    private fun hid(i: UsbInterface) = i.interfaceClass == UsbConstants.USB_CLASS_HID

    @Synchronized
    fun list(vendor: Int, product: Int): Array<String> {
        val out = ArrayList<String>()
        for (d in manager()?.deviceList?.values ?: emptyList()) {
            if (vendor != 0 && d.vendorId != vendor) continue
            if (product != 0 && d.productId != product) continue
            if (!allowed(d)) {
                // (asked once per device while the app runs; Android answers through its dialog)
                if (asked.add(d.deviceName)) ask(d)
                continue
            }
            for (i in 0 until d.interfaceCount) {
                if (!hid(d.getInterface(i))) continue
                out.add("usb:${d.deviceName}#$i\t${d.vendorId}\t${d.productId}\t${d.productName ?: "USB device"} (${i + 1})")
            }
        }
        return out.toTypedArray()
    }

    @Synchronized
    fun open(path: String): Int {
        val m = manager() ?: return -1
        val name = path.removePrefix("usb:").substringBefore('#')
        val index = path.substringAfter('#').toIntOrNull() ?: return -1
        val device = m.deviceList[name] ?: return -1
        if (!m.hasPermission(device) || index >= device.interfaceCount) return -1
        val iface = device.getInterface(index)
        val conn = connections[name]?.first ?: (m.openDevice(device) ?: return -1)
        // (force: the system's own HID driver lets go of it)
        if (!conn.claimInterface(iface, true)) {
            if (connections[name] == null) conn.close()
            return -1
        }
        connections[name] = conn to ((connections[name]?.second ?: 0) + 1)
        var input: UsbEndpoint? = null
        var output: UsbEndpoint? = null
        for (e in 0 until iface.endpointCount) {
            val ep = iface.getEndpoint(e)
            if (ep.type != UsbConstants.USB_ENDPOINT_XFER_INT) continue
            if (ep.direction == UsbConstants.USB_DIR_IN) input = ep else output = ep
        }
        val h = nextHandle++
        open[h] = Open(name, iface, input, output)
        return h
    }

    private fun connection(o: Open): UsbDeviceConnection? = synchronized(this) { connections[o.device]?.first }

    @Synchronized
    fun close(handle: Int) {
        val o = open.remove(handle) ?: return
        val (conn, users) = connections[o.device] ?: return
        conn.releaseInterface(o.iface)
        if (users <= 1) {
            conn.close()
            connections.remove(o.device)
        } else connections[o.device] = conn to users - 1
    }

    /** An input report: its length, 0 when none came in time, -1 when the device is gone. */
    fun read(handle: Int, buf: ByteArray, timeoutMs: Int): Int {
        val o = synchronized(this) { open[handle] } ?: return -1
        val conn = connection(o) ?: return -1
        val ep = o.input ?: return -1
        val n = conn.bulkTransfer(ep, buf, buf.size, timeoutMs)
        if (n >= 0) return n
        // (Android says -1 for a timeout and for an error alike: unplugged is gone)
        return if (manager()?.deviceList?.containsKey(o.device) == true) 0 else -1
    }

    fun write(handle: Int, buf: ByteArray, len: Int): Boolean {
        val o = synchronized(this) { open[handle] } ?: return false
        val conn = connection(o) ?: return false
        val out = o.output
        return if (out != null) conn.bulkTransfer(out, buf, len, 1000) == len
        else {
            // HID SET_REPORT: class request to the interface, output report with its ID
            val id = if (len > 0) buf[0].toInt() and 0xFF else 0
            conn.controlTransfer(0x21, 0x09, 0x0200 or id, o.iface.id, buf, len, 1000) >= 0
        }
    }
}
