# SNES

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.sfc` or `.smc` |
| **Key or system file** | None |
| **Building** | Under a minute for small games, longer for big ones. Once |
| **New games** | Any game can be tried, if its cartridge has no extra chip, or one of those named below |

This console is new in RecompArch and still experimental, tested mostly with free homebrew games. If a
game does something odd, please [send a report](../problems.md).

**Controls.** Up to two players, with PC controllers in ports 1 and 2. The four buttons lie where
they do on the console.

| SNES | Your controller |
|---|---|
| Cross | Cross or left stick |
| B, A | A, B |
| Y, X | X, Y |
| L, R | LB or LT, RB or RT |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Choose the game, then **Game > Open save folder**: the
save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch puts a copy
into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **SNES only**.
* Many SNES cartridges have an extra chip inside. RecompArch has the Super FX, SA-1, S-DD1,
  SPC7110 and OBC1 so far. A game with another one (most often a DSP) isn't installed, and the hub says why.
* The mouse, the Super Scope and adapters for more than two players don't work yet.
* **Show the picture's edges** shows all 239 lines the console can draw. Most games
  only fill 224, so you get black bars. It is off at first.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for SNES games.

[All guides](../README.md)
