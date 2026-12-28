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

/** What a game file is (NativeLibrary.discInfo). */
data class DiscInfo(val id: String, val title: String, val known: Boolean, val art: String,
                    /** The console ("Wii") whose key file has to be added before the file can be read, else "". Its ID can be "" then. */
                    val needsKey: String) {
    /** Whether a search may remember it. Not a file that couldn't be read: a key added later changes the answer, the file stays the same. */
    val lasting get() = id.isNotEmpty() && needsKey.isEmpty()

    companion object {
        fun parse(row: String): DiscInfo {
            val f = row.split('\t')
            return DiscInfo(f.at(0), f.at(1), f.at(2) == "1", f.at(3), f.at(4))
        }

        /** Whether what an earlier search remembered still counts: a game; a file that crashed the app only for the version it did. */
        fun trusted(id: String, crashed: Boolean, sameVersion: Boolean) = if (crashed) sameVersion else id.isNotEmpty()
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
