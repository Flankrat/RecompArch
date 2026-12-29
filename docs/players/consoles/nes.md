# NES

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.nes` |
| **Key or system file** | None |
| **Building** | Usually under a minute, once |
| **New games** | Any game can be tried, if RecompArch knows its cartridge board |

This console is new in RecompArch and still experimental, tested mostly with free homebrew games. If a
game does something odd, please [send a report](../problems.md).

**Controls.** Up to two players, with PC controllers in ports 1 and 2.

| NES | Your controller |
|---|---|
| Cross | Cross or left stick |
| A | A or B |
| B | X or Y |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Choose the game, then **Game > Open save folder**: the
save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch puts a copy
into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **NES only**.
* NES cartridges had many different boards inside. RecompArch knows the common ones and a good number of
  rare ones. A game on another board installs, but says so when you press **Play** and doesn't start.
* European games run at the European console's speed. Older `.nes` files don't say where a game comes from;
  RecompArch then looks it up in a built-in list. If one runs too fast all the same, it isn't in that list.
* **Show the picture's edges** shows the first and last lines, which televisions hid.
  Many games leave flicker there, so it is off.
* Famicom Disk System games, light gun games and arcade (VS. System) versions don't work yet.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for NES games.

[All guides](../README.md)
