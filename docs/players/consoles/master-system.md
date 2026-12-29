# Master System, Game Gear and SG-1000

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file: `.sms` (Master System), `.gg` (Game Gear) or `.sg` (SG-1000) |
| **Key or system file** | None |
| **Building** | Usually under a minute, once |
| **New games** | Any game can be tried |

These three consoles are new in RecompArch and still experimental, and we tested them mostly with homebrew. If a game does something
odd, please [send a report](../problems.md).

RecompArch tells the console by the file's ending, so don't rename a `.gg` file to `.sms`.

**Controls.** Two players on the Master System and the SG-1000, one on the Game Gear.

| Console | Your controller |
|---|---|
| Direction pad | Cross or left stick |
| 1 (SG-1000: left button) | A or X |
| 2 (SG-1000: right button) | B or Y |
| Pause (on the Master System and the SG-1000 itself), Start (Game Gear) | Start |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Many games give you a password instead, and the SG-1000's never save. Choose the
game, then **Game > Open save folder**: the save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch
puts a copy into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are each console's own: right-click the game, **Properties**, **Settings**, under **Master System only**,
  **Game Gear only** or **SG-1000 only**.
* **Games made for Europe** may run too fast, or show errors, at the 60 pictures a second of American and Japanese consoles. Set
  **Console** to Europe for them. The file doesn't say it, so RecompArch can't choose by itself.
* Things flicker when a game puts more of them in a line than the console can show. **No sprite limit** shows them all. A few games
  hide something that way on purpose, so it is off at first.
* Not there yet: the Light Phaser, paddles and other special controllers, the Game Gear's cable for two players, the extra FM sound of
  Japanese Master Systems (games play their usual sound instead), and the few Game Gear games that save on another kind of chip.
* Files with 512 extra bytes in front work.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for these games.

[All guides](../README.md)
