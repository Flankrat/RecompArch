# Nintendo DS

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.nds`, up to 512 MB |
| **Key or system file** | None: RecompArch brings its own replacements |
| **Building** | Not needed: the game plays right after you install it |
| **New games** | Any DS game can be tried, if its file isn't encrypted. Games only for the DSi don't work |

This console is new in RecompArch and still experimental, tested mostly with free homebrew. If a game does
something odd, please [send a report](../problems.md).

**Controls.** One player, with the PC controller in port 1. The mouse is your finger: hold its left button
down on the lower screen to touch it.

| Nintendo DS | Your controller |
|---|---|
| Cross | Cross or left stick |
| A, B, X, Y | A, B, X, Y |
| L, R | LB or LT, RB or RT |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game. Choose the game, then **Game > Open save folder**: the save is a `.sav`
file. Beside it lies a file ending in `.sav.notes`, and sometimes older copies. The notes help RecompArch to tell
which kind of save memory the game's cartridge has. Leave them there, and take them along when you copy the
save. When you start a game whose save has changed, a copy goes into `save_backups` first: see
[Automatic backups](../saves.md#automatic-backups).

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **Nintendo DS only**.
* **Use the game's compiled code** is off. If you turn it on, the game has to be built first. That takes long for
  a big game, up to half an hour, and it isn't faster yet. Your saves are the same either way.
* Both screens are shown in one picture, the upper one above the lower one.
* If a game doesn't find its save, or RecompArch says that it can't tell the kind, choose it yourself:
  **Save memory**. The save is copied first.
* Games only for the DSi, encrypted copies and damaged files aren't installed. The hub says why.
* Wireless and online play don't work, and the microphone hears nothing. Cartridges with extra hardware
  inside, such as a motion sensor, don't work yet.
* Mods and RetroAchievements aren't available for Nintendo DS games.

[All guides](../README.md)
