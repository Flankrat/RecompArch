// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent

/**
 * A keyboard and mouse connected to the phone, as the core's keyboard (platform/keys.h: Windows
 * virtual-key codes, the names config.ini [Keyboard] and the mappings use): keys and mouse
 * buttons go to NativeLibrary.setKey, and the mouse aims the Wii Remote pointer, as on a PC.
 */
object Keyboard {
    private const val VK_LBUTTON = 0x01; private const val VK_RBUTTON = 0x02; private const val VK_MBUTTON = 0x04
    private const val VK_XBUTTON1 = 0x05; private const val VK_XBUTTON2 = 0x06

    /** Android's key code as a Windows virtual-key code (0: none the core names). */
    fun vk(code: Int): Int = when (code) {
        in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 0x41 + (code - KeyEvent.KEYCODE_A)
        in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> 0x30 + (code - KeyEvent.KEYCODE_0)
        in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> 0x70 + (code - KeyEvent.KEYCODE_F1)
        in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> 0x60 + (code - KeyEvent.KEYCODE_NUMPAD_0)
        KeyEvent.KEYCODE_SPACE -> 0x20
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0D
        KeyEvent.KEYCODE_DEL -> 0x08                 // (Android's DEL is Backspace)
        KeyEvent.KEYCODE_FORWARD_DEL -> 0x2E
        KeyEvent.KEYCODE_TAB -> 0x09
        KeyEvent.KEYCODE_ESCAPE -> 0x1B
        KeyEvent.KEYCODE_SHIFT_LEFT -> 0xA0
        KeyEvent.KEYCODE_SHIFT_RIGHT -> 0xA1
        KeyEvent.KEYCODE_CTRL_LEFT -> 0xA2
        KeyEvent.KEYCODE_CTRL_RIGHT -> 0xA3
        KeyEvent.KEYCODE_ALT_LEFT -> 0xA4
        KeyEvent.KEYCODE_ALT_RIGHT -> 0xA5
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
        KeyEvent.KEYCODE_DPAD_UP -> 0x26
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
        KeyEvent.KEYCODE_INSERT -> 0x2D
        KeyEvent.KEYCODE_MOVE_HOME -> 0x24
        KeyEvent.KEYCODE_MOVE_END -> 0x23
        KeyEvent.KEYCODE_PAGE_UP -> 0x21
        KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
        else -> 0
    }

    private fun isKeyboard(e: KeyEvent): Boolean {
        val d = e.device ?: return false
        return d.sources and InputDevice.SOURCE_KEYBOARD == InputDevice.SOURCE_KEYBOARD &&
            d.keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC && !d.isVirtual
    }

    /** A key of a real keyboard: true when it was one (and is taken; Escape is left to the screen as Back). */
    fun onKey(e: KeyEvent): Boolean {
        if (!isKeyboard(e) || e.keyCode == KeyEvent.KEYCODE_ESCAPE) return false
        val vk = vk(e.keyCode)
        if (vk == 0) return false
        when (e.action) {
            KeyEvent.ACTION_DOWN -> NativeLibrary.setKey(vk, true)
            KeyEvent.ACTION_UP -> NativeLibrary.setKey(vk, false)
        }
        return true
    }

    /** A mouse's movement and buttons: true when it was a mouse (width/height: the game's view). */
    fun onMouse(e: MotionEvent, width: Int, height: Int): Boolean {
        if (!e.isFromSource(InputDevice.SOURCE_MOUSE) || width <= 0 || height <= 0) return false
        when (e.actionMasked) {
            MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_MOVE, MotionEvent.ACTION_BUTTON_PRESS,
            MotionEvent.ACTION_BUTTON_RELEASE, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP ->
                NativeLibrary.setPointer(e.x / width, e.y / height, true)
            MotionEvent.ACTION_HOVER_EXIT -> NativeLibrary.setPointer(0.5f, 0.5f, false)
        }
        val b = e.buttonState
        NativeLibrary.setKey(VK_LBUTTON, b and MotionEvent.BUTTON_PRIMARY != 0)
        NativeLibrary.setKey(VK_RBUTTON, b and MotionEvent.BUTTON_SECONDARY != 0)
        NativeLibrary.setKey(VK_MBUTTON, b and MotionEvent.BUTTON_TERTIARY != 0)
        NativeLibrary.setKey(VK_XBUTTON1, b and MotionEvent.BUTTON_BACK != 0)
        NativeLibrary.setKey(VK_XBUTTON2, b and MotionEvent.BUTTON_FORWARD != 0)
        return true
    }
}
