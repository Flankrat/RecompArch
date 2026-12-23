// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.net.Uri

/** What several of the app's screens share while the app runs; read again from the core when it's gone. */
object HubData {
    /** This version's consoles. They don't change while the app runs. */
    val consoles: List<ConsoleRow> by lazy { NativeLibrary.consoles().mapNotNull { ConsoleRow.parse(it) } }
    /** The program's table of settings. */
    val settings: List<SettingRow> by lazy { NativeLibrary.settingsRows().mapNotNull { SettingRow.parse(it) } }
    val consoleListFrom: Int by lazy { NativeLibrary.consoleListFrom() }

    fun console(id: String) = consoles.firstOrNull { it.id == id }
    fun consoleNamed(name: String) = consoles.firstOrNull { it.name == name }

    /** The installed games, as the main screen last read them. */
    var games: List<GameRow>? = null
        private set

    fun readGames(): List<GameRow> = NativeLibrary.listGames().mapNotNull { GameRow.parse(it) }.also { games = it }

    /** What was found in the folder just added, for FoundGamesActivity. */
    var found: List<FoundRow> = emptyList()

    val installs = InstallQueue<Uri>()

    /** "4 games, 2 ready to play" of a console. */
    fun gamesText(context: Context, console: ConsoleRow): String {
        val mine = (games ?: readGames()).filter { it.standing.console == console.name }
        val n = context.resources.getQuantityString(R.plurals.n_games, mine.size, mine.size)
        return context.getString(R.string.console_games, n, mine.count { it.hasCode })
    }
}
