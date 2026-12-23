// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/*
 * What the app's screens know about games and consoles, without any Android in it (unit tests:
 * src/test). What a console is called, what a game's status is and from how many consoles on the
 * choice is shown come from the core (NativeLibrary, runtime/consoles.h and ui/game_status.h), the
 * same as in the desktop hub; here are only the rows it hands over and how the screens use them.
 */

private fun List<String>.at(i: Int) = getOrElse(i) { "" }

/** One console this version plays (NativeLibrary.consoles). */
data class ConsoleRow(
    val id: String,          // "gc": also the name of its settings file, consoles/gc.ini
    val name: String,
    val color: Int,          // its name's colour (0xRRGGBB)
    val files: String,       // what it installs from, for the player
    val family: String,      // "" GameCube and Wii, else its family's id ("x360")
    val key: Int,            // which key file some of its games need, -1 none
    val keyName: String,
) {
    companion object {
        fun parse(row: String): ConsoleRow? {
            val f = row.split('\t')
            if (f.size < 5 || f[0].isEmpty()) return null
            return ConsoleRow(f[0], f[1], f[2].toIntOrNull(16) ?: 0x808080, f[3], f[4], f.at(5).toIntOrNull() ?: -1, f.at(6))
        }
    }
}

/** What a list says about a game: two things kept apart, what can be done with it now, and how well it runs. */
data class Standing(
    val consoleId: String,
    val console: String,     // its console's name, "" when it can't be told
    val status: String,      // "Ready", "Not built yet", "Not installed" ...
    val compat: String,      // "Functional", "Experimental" ..., "" when it can't be told
    val runsWell: Boolean,   // whether compat is one to be glad of
) {
    companion object {
        fun parse(f: List<String>, at: Int) = Standing(f.at(at), f.at(at + 1), f.at(at + 2), f.at(at + 3), f.at(at + 4) == "1")
    }
}

/** One installed release (NativeLibrary.listGames). */
data class GameRow(
    val data: String, val folder: String, val id: String, val title: String,
    val release: String, val codePath: String, val hasCode: Boolean, val experimental: Boolean,
    val modsUnbuilt: Boolean,
    /** An experimental game we have tried: plays / runs / problem, else "" (and that in words) */
    val tested: String, val testedText: String,
    /** "x360" / "xbox": another console's game, whose code is its family library (built here with
     *  the Xbox 360 build kit, or built on a PC and imported); "" GameCube/Wii */
    val family: String,
    /** another console's game: this app's kit builds it here */
    val kitBuilds: Boolean,
    /** another console's game: its library wasn't built by this app's kit */
    val outdated: Boolean,
    val standing: Standing,
) {
    companion object {
        fun parse(row: String): GameRow? {
            val f = row.split('\t')
            if (f.size < 7) return null
            return GameRow(f[0], f[1], f[2], f[3], f[4], f[5], f[6] == "1", f.at(7) == "1", f.at(8) == "1",
                f.at(9), f.at(10), f.at(11), f.at(12) == "1", f.at(13) == "1", Standing.parse(f, 14))
        }
    }
}

/** What the list says about a game file that isn't installed (NativeLibrary.fileStatus). */
data class FileStanding(val standing: Standing, val testedText: String, val unplayable: Boolean) {
    companion object {
        fun parse(row: String): FileStanding {
            val f = row.split('\t')
            return FileStanding(Standing.parse(f, 0), f.at(5), f.at(6) == "1")
        }
    }
}

/** One file of a folder the player added (NativeLibrary.foundGames). */
data class FoundRow(val state: String, val stateText: String, val why: String, val file: String, val title: String, val console: String) {
    val ready get() = state == "ready"

    companion object {
        fun parse(row: String): FoundRow? {
            val f = row.split('\t')
            return if (f.size < 4) null else FoundRow(f[0], f[1], f[2], f[3], f.at(4), f.at(5))
        }
    }
}

/** One entry of the credits (NativeLibrary.credits). */
data class CreditRow(val section: String, val name: String, val url: String, val text: String, val licence: String) {
    companion object {
        fun parse(row: String): CreditRow? {
            val f = row.split('\t')
            return if (f.size < 2) null else CreditRow(f[0], f[1], f.at(2), f.at(3), f.at(4))
        }
    }
}

/** One settings row of a console's own family (NativeLibrary.familyRows). */
data class FamilyRow(val key: String, val label: String, val help: String, val page: String, val kind: String,
                     val min: Double, val max: Double, val live: Boolean, val choices: List<Pair<String, String>>) {
    companion object {
        fun parse(row: String): FamilyRow? {
            val f = row.split('\t')
            if (f.size < 5 || '/' !in f[0]) return null
            val choices = f.at(8).split('\u001F').filter { it.isNotEmpty() }.map { it.substringBefore('=') to it.substringAfter('=') }
            return FamilyRow(f[0], f[1], f[2], f[3], f[4], f.at(5).toDoubleOrNull() ?: 0.0, f.at(6).toDoubleOrNull() ?: 0.0, f.at(7) == "1", choices)
        }
    }
}

/** Choosing one console's games, as the desktop's console list does. */
object ConsoleChoice {
    /** The consoles that have games, by name, with how many. */
    fun counts(consoles: List<String>): Map<String, Int> =
        consoles.filter { it.isNotEmpty() }.groupingBy { it }.eachCount().toSortedMap()

    fun shown(counts: Map<String, Int>, from: Int) = counts.size >= from

    /** The console to show: the chosen one, or "" (all) when it has no games any more or there is no choice. */
    fun valid(chosen: String, counts: Map<String, Int>, from: Int) = if (shown(counts, from) && chosen in counts) chosen else ""

    /** The next (step 1) or previous (-1) one: all games, then each console, then all games again. */
    fun next(chosen: String, counts: Map<String, Int>, step: Int): String {
        val all = listOf("") + counts.keys
        return all[(all.indexOf(chosen).coerceAtLeast(0) + step).mod(all.size)]
    }
}

/**
 * Which settings row is on which page: the global page has what every console shares, a console's page
 * and a game's settings also what is that console's own (the desktop's Options > Configuration and
 * Options > Consoles, ui/settings_ui.cpp). Keys are config.ini's, "section/key". The consoles' families
 * bring their own rows (FamilyRow), which aren't here.
 */
object SettingsRows {
    enum class Page { GLOBAL, CONSOLE, GAME }

    private const val GC = "gc"
    private const val WII = "wii"
    private val both = setOf(GC, WII)
    private val mics = listOf("wii_speak") + (1..4).map { "logitech_mic$it" }

    /** On every page. */
    val shared = setOf("video/vsync", "video/show_fps", "video/show_graphics_stats", "system/volume",
        "input/rumble", "input/rumble_strength")

    /** Only among the global settings: they are the program's, not a game's. */
    val globalOnly = setOf("system/check_updates")

    /** Motion servers: among the global settings (they belong to the controllers), and in a GameCube or
     *  Wii game's own, where earlier versions had them too. */
    val motionServers = setOf("input/dsu_enabled", "input/dsu_servers")

    /** Only in a game's settings. */
    val gameOnly = mapOf("input/body_input" to setOf("x360"), "input/camera_mirror" to setOf("x360"))

    /** On the pages of these consoles, and in their games' settings. */
    val consoles: Map<String, Set<String>> = buildMap {
        for (k in listOf("internal_scale", "frame_rate", "aspect_ratio", "widescreen", "widescreen_hack", "anisotropy", "texture_filtering",
            "disable_fog", "msaa", "ssaa", "per_pixel_lighting", "arbitrary_mipmap_detection", "scaled_efb_copies", "gpu_thread",
            "shader_mode", "efb_copies", "post_processing_shader", "stereo_mode", "stereo_depth", "stereo_convergence", "stereo_swap_eyes",
            "correct_color_space", "game_color_space", "correct_gamma", "game_gamma", "sdr_display_gamma_srgb", "sdr_display_custom_gamma",
            "texture_pack", "graphics_mods")) put("video/$k", both)
        put("video/xbox_scale", setOf("x360"))
        for (k in listOf("language", "emulation_speed", "fully_native", "dump_textures")) put("system/$k", both)
        for (k in listOf("gc_slot_a", "gc_slot_b")) put("system/$k", setOf(GC))
        put("system/emulate_skylander_portal", setOf(WII))
        put("system/emulate_infinity_base", setOf(WII))
        for (m in mics) for (k in listOf("emulate_$m", "${m}_muted", "${m}_volume")) put("system/$k", setOf(WII))
        put("input/remote_speaker", setOf(WII))
        for (i in 1..4) {
            // (some Wii games are played with a GameCube controller; GameCube games have no Wii Remotes)
            put("input/controller$i", both)
            put("input/gcpad_profile$i", both)
            put("input/wiimote$i", setOf(WII))
            put("input/wiimote_profile$i", setOf(WII))
            put("gba/rom$i", setOf(GC))
        }
        put("gba/bios", setOf(GC))
        // (the 12 button bindings: runtime/config.cpp kBindActions)
        for (k in listOf("jump", "slash", "wii_b", "shake_nunchuk", "guard", "nunchuk_c", "plus", "minus", "button_1", "button_2", "thrust",
            "pull_back")) put("input/$k", both)
    }

    /** Whether the row is on that page; console: the page's or the game's ("" when it isn't known: everything is shown). */
    fun on(key: String, page: Page, console: String): Boolean = when (key) {
        in shared -> true
        in globalOnly -> page == Page.GLOBAL
        in motionServers -> page == Page.GLOBAL || page == Page.GAME && (console.isEmpty() || console in both)
        in gameOnly -> page == Page.GAME && (console.isEmpty() || console in gameOnly.getValue(key))
        else -> page != Page.GLOBAL && (console.isEmpty() || console in (consoles[key] ?: both))
    }
}

/** The drawn label of a game without a picture, as the desktop's (ui/game_list.cpp DrawLabel). */
object GameLabel {
    private val inks = intArrayOf(0xB23A26, 0xB07A12, 0x2A7549, 0x1D6A7C, 0x4A4EA8, 0x8A2D63)

    /** The stripe's colour (0xRRGGBB), always the same one for a title (FNV-1a of its UTF-8). */
    fun ink(title: String): Int {
        var h = 2166136261L
        for (b in title.toByteArray()) h = ((h xor (b.toLong() and 0xFF)) * 16777619L) and 0xFFFFFFFFL
        return inks[(h % inks.size).toInt()]
    }
}
