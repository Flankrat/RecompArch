// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import java.io.File
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * The phone's controllers (Android's gamepads and joysticks) as the core reads them: up to four,
 * "Pad 1" being the first one used (each keeps its number: PadPorts.kt), each in input/gamepad.h's terms (PAD bits, sticks, triggers)
 * through NativeLibrary.setPad. The game's screen and the Controllers screen (press to bind)
 * both pass their key and motion events here.
 *
 * extra: the game's on-screen controls, added to Pad 1 (either can play; a stick moved on one
 * wins); onUsed: a controller was used on purpose (the on-screen controls make way).
 */
class GamepadInput(private val onUsed: () -> Unit = {}) {
    companion object {
        // input/gamepad.h's PAD bits
        const val DPAD_UP = 0x1; const val DPAD_DOWN = 0x2; const val DPAD_LEFT = 0x4; const val DPAD_RIGHT = 0x8
        const val START = 0x10; const val BACK = 0x20; const val LTHUMB = 0x40; const val RTHUMB = 0x80
        const val LB = 0x100; const val RB = 0x200; const val HOME = 0x400
        const val A = 0x1000; const val B = 0x2000; const val X = 0x4000; const val Y = 0x8000

        fun isPad(device: InputDevice?): Boolean {
            val s = device?.sources ?: return false
            return s and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD ||
                s and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK || isWiiRemote(device)
        }

        /** A Wii Remote paired with the phone over Bluetooth (experimental): Linux's Wii Remote
         *  driver makes it an input device, and its Nunchuk another one, both Nintendo 057e:0306/0330. */
        fun isWiiRemote(device: InputDevice?): Boolean =
            device != null && device.vendorId == 0x057E && (device.productId == 0x0306 || device.productId == 0x0330)

        private fun isNunchuk(device: InputDevice) = device.name.contains("Nunchuk", ignoreCase = true)

        /** The screen reading controllers now (the game's): the core's rumble goes to its controllers. */
        @Volatile var active: GamepadInput? = null

        private var portsFile: File? = null
        private var portsBegun = false
        private val ports = PadPorts({ d -> InputDevice.getDeviceIds().any { InputDevice.getDevice(it)?.descriptor == d } }) { text ->
            runCatching { portsFile?.writeText(text) }
        }

        /** A screen that reads controllers opens: their numbers as the app's other screens and the game (a process of
         *  its own) know them, from a file. begins: the app was opened, so they are given anew, from 1. */
        fun usePorts(dir: File, begins: Boolean = false) {
            val file = File(dir, "pad-ports.txt")
            portsFile = file
            if (begins && !portsBegun) file.delete()
            portsBegun = true
            ports.take(runCatching { file.readText() }.getOrDefault(""))
        }
    }

    /** A Bluetooth Wii Remote held sideways (the game's motion profile): its buttons as the core's
     *  built-in controls expect them then (input/motion.cpp SidewaysButtons). */
    var wiiSideways = false

    /** One controller's state as the game reads it. */
    private class Pad {
        var keys = 0; var hat = 0
        var lx = 0; var ly = 0; var rx = 0; var ry = 0; var lt = 0; var rt = 0
        var digitalLt = false; var digitalRt = false
    }

    /** What the on-screen controls hold (added to Pad 1). */
    class Extra {
        var buttons = 0
        var lx = 0; var ly = 0; var rx = 0; var ry = 0
        var lt = 0; var rt = 0
        var shown = false   // the controls are on screen: Pad 1 counts as connected
    }

    private val pads = arrayOfNulls<Pad>(4)        // by port
    var extra: Extra? = null

    private fun bitOf(keyCode: Int): Int = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A -> A
        KeyEvent.KEYCODE_BUTTON_B -> B
        KeyEvent.KEYCODE_BUTTON_X -> X
        KeyEvent.KEYCODE_BUTTON_Y -> Y
        KeyEvent.KEYCODE_BUTTON_L1 -> LB
        KeyEvent.KEYCODE_BUTTON_R1 -> RB
        KeyEvent.KEYCODE_BUTTON_START -> START
        KeyEvent.KEYCODE_BUTTON_SELECT -> BACK
        KeyEvent.KEYCODE_BUTTON_MODE -> HOME
        KeyEvent.KEYCODE_BUTTON_THUMBL -> LTHUMB
        KeyEvent.KEYCODE_BUTTON_THUMBR -> RTHUMB
        KeyEvent.KEYCODE_DPAD_UP -> DPAD_UP
        KeyEvent.KEYCODE_DPAD_DOWN -> DPAD_DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> DPAD_LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> DPAD_RIGHT
        else -> 0
    }

    // a Wii Remote's Nunchuk is an input device of its own: it plays with the remote it was
    // plugged into (the newest remote device made before it: the driver makes it after its remote)
    private fun ownerOf(device: InputDevice): Int {
        if (!isWiiRemote(device) || !isNunchuk(device)) return device.id
        return InputDevice.getDeviceIds().filter { it < device.id }.mapNotNull { InputDevice.getDevice(it) }
            .filter { isWiiRemote(it) && !isNunchuk(it) && !it.name.contains("Accelerometer") && !it.name.contains("IR") &&
                !it.name.contains("Motion Plus") }
            .maxByOrNull { it.id }?.id ?: device.id
    }

    /**
     * A Bluetooth Wii Remote's button (by its Linux code: Android's key layout names few of them)
     * as the gamepad input the core's built-in Wii Remote controls turn into that button
     * (input/motion.cpp: A, B, 1 = LS, 2 = RS, − = Back, + = Start, HOME, C = LB, Z = RB; held
     * sideways: 2 = A, 1 = X, A = Y and the D-pad as the screen's directions).
     */
    private fun wiiBit(scanCode: Int): Int = if (!wiiSideways) when (scanCode) {
        304 -> A; 305 -> B; 257 -> LTHUMB; 258 -> RTHUMB; 412 -> BACK; 407 -> START; 316 -> HOME
        306 -> LB; 309 -> RB
        103 -> DPAD_UP; 108 -> DPAD_DOWN; 105 -> DPAD_LEFT; 106 -> DPAD_RIGHT
        else -> 0
    } else when (scanCode) {
        304 -> Y; 305 -> B; 257 -> X; 258 -> A; 412 -> BACK; 407 -> START; 316 -> HOME
        // (sideways, D-pad on the left: the remote's right is the screen's up)
        106 -> DPAD_UP; 105 -> DPAD_DOWN; 103 -> DPAD_LEFT; 108 -> DPAD_RIGHT
        else -> 0
    }

    /** The controller's port, and its state there (begun anew when another device had the port). */
    private fun padFor(deviceId: Int): Pair<Int, Pad>? {
        val known = (0..3).firstOrNull { ports.device(it) == deviceId }
        val port = known ?: ports.portOf(deviceId, InputDevice.getDevice(deviceId)?.descriptor ?: "$deviceId") ?: return null
        if (known == null || pads[port] == null) pads[port] = Pad()
        return port to pads[port]!!
    }

    /** The on-screen controls changed: Pad 1 again. */
    fun sendExtra() = send(0)

    /** A controller's state (by its index) to the core. */
    private fun send(index: Int) {
        val pad = pads[index]
        var buttons = 0; var lx = 0; var ly = 0; var rx = 0; var ry = 0; var lt = 0; var rt = 0
        if (pad != null) {
            buttons = pad.keys or pad.hat
            lx = pad.lx; ly = pad.ly; rx = pad.rx; ry = pad.ry
            lt = if (pad.digitalLt) 255 else pad.lt
            rt = if (pad.digitalRt) 255 else pad.rt
        }
        val t = extra
        if (index == 0 && t != null) {
            buttons = buttons or t.buttons
            if (t.lx != 0 || t.ly != 0) { lx = t.lx; ly = t.ly }
            if (t.rx != 0 || t.ry != 0) { rx = t.rx; ry = t.ry }
            lt = maxOf(lt, t.lt); rt = maxOf(rt, t.rt)
        }
        NativeLibrary.setPad(index, pad != null || (index == 0 && t?.shown == true), buttons, lx, ly, rx, ry, lt, rt)
    }

    /** A key event: true when it was a controller's (and is taken). */
    fun onKey(event: KeyEvent): Boolean {
        if (!isPad(event.device)) return false
        val down = when (event.action) {
            KeyEvent.ACTION_DOWN -> true
            KeyEvent.ACTION_UP -> false
            else -> return true
        }
        if (isWiiRemote(event.device)) {
            val owner = ownerOf(event.device!!)
            val (port, pad) = padFor(owner) ?: return true
            val bit = wiiBit(event.scanCode)
            if (bit == 0) return true
            pad.keys = if (down) pad.keys or bit else pad.keys and bit.inv()
            onUsed()
            send(port)
            return true
        }
        val (port, pad) = padFor(event.deviceId) ?: return true
        when (event.keyCode) {
            KeyEvent.KEYCODE_BUTTON_L2 -> pad.digitalLt = down
            KeyEvent.KEYCODE_BUTTON_R2 -> pad.digitalRt = down
            else -> {
                val bit = bitOf(event.keyCode)
                if (bit == 0) return false
                pad.keys = if (down) pad.keys or bit else pad.keys and bit.inv()
            }
        }
        onUsed()
        send(port)
        return true
    }

    private fun stick(v: Float) = (v * 32767f).roundToInt().coerceIn(-32768, 32767)
    private fun trigger(v: Float) = (v * 255f).roundToInt().coerceIn(0, 255)

    /** A joystick event: true when it was a controller's. */
    fun onMotion(event: MotionEvent): Boolean {
        if (!isPad(event.device) || event.action != MotionEvent.ACTION_MOVE) return false
        if (isWiiRemote(event.device)) {
            // a Nunchuk's stick (the driver's HAT axes) is the left stick, as the built-in
            // controls take the Nunchuk's
            val owner = ownerOf(event.device!!)
            val (port, pad) = padFor(owner) ?: return true
            if (!isNunchuk(event.device!!)) return true
            pad.lx = stick(event.getAxisValue(MotionEvent.AXIS_HAT_X))
            pad.ly = -stick(event.getAxisValue(MotionEvent.AXIS_HAT_Y))
            if (maxOf(abs(pad.lx), abs(pad.ly)) > 12000) onUsed()
            send(port)
            return true
        }
        val (port, pad) = padFor(event.deviceId) ?: return true
        pad.lx = stick(event.getAxisValue(MotionEvent.AXIS_X))
        pad.ly = -stick(event.getAxisValue(MotionEvent.AXIS_Y))     // (Android: down is +; the game: up is +)
        pad.rx = stick(event.getAxisValue(MotionEvent.AXIS_Z))
        pad.ry = -stick(event.getAxisValue(MotionEvent.AXIS_RZ))
        pad.lt = trigger(maxOf(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE)))
        pad.rt = trigger(maxOf(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS)))
        // a d-pad that reports as a hat (most controllers) rather than as key presses
        val hx = event.getAxisValue(MotionEvent.AXIS_HAT_X)
        val hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
        pad.hat = (if (hx < -0.5f) DPAD_LEFT else 0) or (if (hx > 0.5f) DPAD_RIGHT else 0) or
            (if (hy < -0.5f) DPAD_UP else 0) or (if (hy > 0.5f) DPAD_DOWN else 0)
        if (pad.hat != 0 || maxOf(abs(pad.lx), abs(pad.ly), abs(pad.rx), abs(pad.ry)) > 12000 || pad.lt > 60 || pad.rt > 60)
            onUsed()   // (moved on purpose, not a stick resting off centre)
        send(port)
        return true
    }

    /**
     * The core's rumble for controller [index] (0: off): the controller's own vibrator, if it has
     * one. Player 1 without a controller plays on the touch controls, so its rumble goes to the
     * phone's own vibrator, as Dolphin's Android app can map rumble to the phone ("Device
     * Sensors" motor: ControllerInterface.getSystemVibratorManager). Like Dolphin's, it
     * vibrates as media (VibrationAttributes USAGE_MEDIA), so the phone's media vibration
     * setting applies rather than touch feedback's. (Settings > Rumble turns all of it off: the
     * core then sends none.)
     */
    fun rumble(index: Int, strength: Int) {
        val id = ports.device(index)
        val vib = when {
            id != null -> InputDevice.getDevice(id)?.vibratorManager?.defaultVibrator
            index == 0 -> NativeLibrary.gameContext?.getSystemService(android.os.VibratorManager::class.java)?.defaultVibrator
            else -> null
        } ?: return
        if (!vib.hasVibrator()) return
        if (strength <= 0) vib.cancel()
        else vib.vibrate(android.os.VibrationEffect.createOneShot(10_000,
            (strength * 255 / 65535).coerceIn(1, 255).takeIf { vib.hasAmplitudeControl() } ?: android.os.VibrationEffect.DEFAULT_AMPLITUDE),
            android.os.VibrationAttributes.createForUsage(android.os.VibrationAttributes.USAGE_MEDIA))
    }

    /** Every vibrator the game's rumble may be using stopped (the screen left). */
    fun stopRumble() {
        for (i in 0..3) if (i == 0 || pads[i] != null) rumble(i, 0)
    }

    /** Every controller let go (the screen left). */
    fun releaseAll() {
        for (p in pads.filterNotNull()) { p.keys = 0; p.hat = 0; p.lx = 0; p.ly = 0; p.rx = 0; p.ry = 0; p.lt = 0; p.rt = 0; p.digitalLt = false; p.digitalRt = false }
        for (i in 0..3) if (i == 0 || pads[i] != null) send(i)
    }
}
