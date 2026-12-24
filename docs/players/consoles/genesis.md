# Genesis / Mega Drive

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.md`, `.gen` or `.bin` |
| **Key or system file** | None |
| **Building** | Usually under a minute, once |
| **New games** | Any cartridge game can be tried |

This console is new in RecompArch and still experimental. If a game does something odd, please [send a report](../problems.md).

**Controls.** Up to two players, with PC controllers in ports 1 and 2.

| Genesis | Your controller |
|---|---|
| Cross | Cross or left stick |
| A, B, C | X, A, B |
| X, Y, Z | LB, Y, RB |
| Start, Mode | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Choose the game, then **Game > Open save folder**: the
save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch puts a copy
into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **Genesis only**.
* A few early games get confused by the six-button controller. If the buttons act strangely, set
  **Controllers** to **Three buttons**.
* **Console** chooses between Genesis, Japanese and European Mega Drive. European
  consoles are slower, and many games change their language or name with it.
* Sega CD, 32X and Pico games can't be played. Copies in the old `.smd` form aren't recognised.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for Genesis games.

[All guides](../README.md)
