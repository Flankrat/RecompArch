# Game Boy Advance

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.gba` |
| **Key or system file** | None, no BIOS either |
| **Building** | Under a minute for small games, longer for big ones. Once |
| **New games** | Any game can be tried |

This console is new in RecompArch and still experimental, tested mostly with free homebrew games. If a
game does something odd, please [send a report](../problems.md).

**Controls.** One player, with the PC controller in port 1.

| Game Boy Advance | Your controller |
|---|---|
| Cross | Cross or left stick |
| A | A or B |
| B | X or Y |
| L, R | LB or LT, RB or RT |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Choose the game, then **Game > Open save folder**: the
save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch puts a copy
into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **Game Boy Advance only**.
* **Colours like the real screen** gives the softer, darker colours of the real
  console. It is off at first.
* The link cable, the e-Reader and games with a tilt or light sensor don't work yet.
* This page is about playing Game Boy Advance games by themselves. A Game Boy Advance linked to a
  GameCube game is in the [GameCube guide](gamecube.md), and that one does need a BIOS file.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for Game Boy Advance games.

[All guides](../README.md)
