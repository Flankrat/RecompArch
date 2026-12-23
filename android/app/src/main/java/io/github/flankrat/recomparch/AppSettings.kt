// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import androidx.preference.PreferenceDataStore

/**
 * The app's own settings, which only the Android app has (the game's are in config.ini,
 * through the core): kept in the app's SharedPreferences.
 */
object AppSettings {
    private const val FILE = "app"
    const val TOUCH_CONTROLS = "touch_controls"   // auto (until a controller is used), always, off
    const val TOUCH_SCALE = "touch_scale"         // the on-screen controls' size, percent (50..150)
    const val TOUCH_OPACITY = "touch_opacity"     // how much they show, percent (20..100)
    const val MOTION = "motion_controls"          // the phone's motion sensors move player 1's Wii Remote
    const val HAPTICS = "touch_haptics"           // a short buzz when an on-screen control is pressed

    private const val CONSOLE = "console"         // the console whose games the main screen shows, by name ("" all)

    private fun prefs(context: Context) = context.getSharedPreferences(FILE, Context.MODE_PRIVATE)

    fun touchControls(context: Context): String = prefs(context).getString(TOUCH_CONTROLS, "auto") ?: "auto"
    fun touchScale(context: Context): Int = prefs(context).getInt(TOUCH_SCALE, 100)
    fun touchOpacity(context: Context): Int = prefs(context).getInt(TOUCH_OPACITY, 100)
    fun motion(context: Context): Boolean = prefs(context).getBoolean(MOTION, false)
    fun haptics(context: Context): Boolean = prefs(context).getBoolean(HAPTICS, true)
    /** Where the player moved a touch layout's controls: id -> (x, y) as fractions of the screen. */
    fun touchPositions(context: Context, layout: String): Map<String, Pair<Float, Float>> =
        (prefs(context).getString("touch_pos_$layout", "") ?: "").split(';').mapNotNull {
            val (id, xy) = it.split(':').takeIf { p -> p.size == 2 } ?: return@mapNotNull null
            val (x, y) = xy.split(',').mapNotNull { v -> v.toFloatOrNull() }.takeIf { v -> v.size == 2 } ?: return@mapNotNull null
            id to (x to y)
        }.toMap()

    fun setTouchPositions(context: Context, layout: String, pos: Map<String, Pair<Float, Float>>) =
        prefs(context).edit().putString("touch_pos_$layout", pos.entries.joinToString(";") { "${it.key}:${it.value.first},${it.value.second}" }).apply()

    /** A layout the player chose for a game instead of the one its controller has ("" none). */
    fun touchLayoutFor(context: Context, release: String): String = prefs(context).getString("touch_layout_$release", "") ?: ""
    fun setTouchLayoutFor(context: Context, release: String, layout: String) =
        prefs(context).edit().putString("touch_layout_$release", layout).apply()

    /** The phone's Bluetooth address as the player copied it (pairing a Wii Remote with its SYNC button). */
    fun btAddress(context: Context): String = prefs(context).getString("bt_address", "") ?: ""
    fun setBtAddress(context: Context, address: String) = prefs(context).edit().putString("bt_address", address).apply()

    fun console(context: Context): String = prefs(context).getString(CONSOLE, "") ?: ""
    fun setConsole(context: Context, name: String) = prefs(context).edit().putString(CONSOLE, name).apply()

    fun setInt(context: Context, key: String, value: Int) = prefs(context).edit().putInt(key, value).apply()
    fun setBoolean(context: Context, key: String, value: Boolean) = prefs(context).edit().putBoolean(key, value).apply()

    /** For a settings screen's preference that is one of these. */
    class Store(context: Context) : PreferenceDataStore() {
        private val p = prefs(context)
        override fun getString(key: String, defValue: String?) = p.getString(key, defValue)
        override fun putString(key: String, value: String?) { p.edit().putString(key, value).apply() }
        override fun getBoolean(key: String, defValue: Boolean) = p.getBoolean(key, defValue)
        override fun putBoolean(key: String, value: Boolean) { p.edit().putBoolean(key, value).apply() }
        override fun getInt(key: String, defValue: Int) = p.getInt(key, defValue)
        override fun putInt(key: String, value: Int) { p.edit().putInt(key, value).apply() }
    }
}
