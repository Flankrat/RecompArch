# Sega Saturn

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | A disc image: `.cue` with its `.bin` files, `.chd` or `.iso`. Or a homebrew program, `.elf` |
| **Key or system file** | None |
| **Building** | Usually under a minute, once |
| **New games** | Any game can be tried |

This console is new in RecompArch and still experimental. **We have tried one bought game so far**, NiGHTS into Dreams: it plays from
its menus into the first level at full speed, with music, and its save is there the next time. We don't know yet how other
games do. If one does something odd, please [send a report](../problems.md).

**Controls.** Up to two players.

| Saturn | Your controller |
|---|---|
| Direction pad | Cross or left stick |
| A, B, C | A, B, RB |
| X, Y, Z | X, Y, LB |
| L, R | LT, RT |
| Start | Start |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game. Choose the game, then **Game > Open save folder**: `backup.bkr` is the console's own memory, one for
each game. RecompArch keeps older copies in `save_backups` in the game's folder.

**Good to know**

* A `.cue` is only a list, so keep all its `.bin` files beside it.
* European games run at 50 pictures a second, as on the console.
* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under **Sega Saturn only**.
  **Region** and **Television** are chosen by the disc; **Cartridge** has the memory cartridges that a few games need.
* If something looks wrong, turn off **Use the compiled code** and try the same place again. Tell us in your report whether that helped.
* Changing discs while you play, the 3D controller's stick, light guns and the network aren't there yet.
* Mods and RetroAchievements aren't available for Saturn games.

[All guides](../README.md)
